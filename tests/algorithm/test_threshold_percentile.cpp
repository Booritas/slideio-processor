// Requirements: UR-PIX-5, UR-QA-3, UR-EXE-1, UR-ALG-6, UR-ALG-8
#include <slideio/processor/algorithm/pixel/colour.hpp>
#include <slideio/processor/algorithm/pixel/threshold.hpp>
#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/raster_mask.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>

#include <algorithm/support/harness.hpp>
#include <detail/histogram_threshold.hpp>
#include <pipeline/detail/operation_context_state.hpp>
#include <pipeline/detail/parameters_json.hpp>
#include <pipeline/test_support/synthetic_scene.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <random>
#include <string>
#include <vector>

using namespace slideio::processor;
namespace ts = slideio::processor::testing_support;

namespace {

constexpr const char* kName = "pixel.threshold_percentile";
constexpr int64_t kWidth = 640;
constexpr int64_t kHeight = 480;

// The message of the InvalidArgumentError creating pixel.threshold_percentile from @p p throws; "" when none.
std::string rejection(const OperationParameters& p) {
    try {
        OperationCatalog::instance().create(kName, p);
    } catch (const InvalidArgumentError& e) {
        return e.what();
    }
    return "";
}

OperationParameters percentileBag(double percentile) {
    return OperationParameters().setDouble("percentile", percentile);
}

// A textured image of three populations around 40, 120 and 200, in equal shares
// towards the top left and without the middle one towards the bottom right, so
// a restriction to the top left moves the threshold.
double trimodal(int, int64_t x, int64_t y) {
    static const double centres[] = {40.0, 120.0, 200.0};
    int64_t mode = ((x / 53) + (y / 41) + (x * y / 997)) % 3;
    if (x + y > 640 && mode == 1) {
        mode = 2;
    }
    const double base = centres[mode];
    const int64_t noise = ((x * 7919 + y * 104729) ^ (x * y)) % 31 - 15;
    return std::min(255.0, std::max(0.0, base + static_cast<double>(noise)));
}

// The smallest bin whose cumulative count reaches the target ceil(p * total / 100), at least 1,
// in exact integer arithmetic on the percentile in thousandths (the tests use only such
// percentiles). Written with a running sum. -2 when nothing was counted.
int64_t referencePercentile(const std::vector<int64_t>& hist, double percentile) {
    int64_t total = 0;
    for (int64_t c : hist) {
        total += c;
    }
    if (total == 0) {
        return -2;
    }
    const int64_t milli = std::llround(percentile * 1000.0);
    int64_t target = (milli * total + 99999) / 100000;
    target = std::max<int64_t>(target, 1);
    int64_t cumulative = 0;
    for (size_t i = 0; i < hist.size(); ++i) {
        cumulative += hist[i];
        if (cumulative >= target) {
            return static_cast<int64_t>(i);
        }
    }
    return static_cast<int64_t>(hist.size()) - 1;
}

// The bin of a sample over [lo, hi] in n bins, as Histogram64 bins it: -1 below
// the range, n above it.
int64_t binOf(double v, double lo, double hi, int64_t n) {
    if (v < lo) {
        return -1;
    }
    if (v > hi) {
        return n;
    }
    auto index = static_cast<int64_t>(std::floor((v - lo) / (hi - lo) * static_cast<double>(n)));
    return std::min(n - 1, std::max<int64_t>(0, index));
}

PipelineSpec specOf(const OperationPtr& op) {
    PipelineSpec spec;
    spec.then(op);
    return spec;
}

Polygon triangle(int64_t x0, int64_t y0, int64_t x1, int64_t y1) {
    const Point64 points[] = {{x0, y0}, {x1, y0}, {x0, y1}};
    Polygon p;
    p.addRing(points, 3, false);
    return p;
}

// Builds the in-memory histogram of a Byte image over the admitted pixels, takes
// the percentile bin and checks every run (workers x tile sizes) against
// thresholding at it, on the admitted pixels.
void expectStreamedEqualsInMemory(const std::shared_ptr<slideio::Scene>& scene, const PipelineSpec& spec,
                                  double percentile, const std::function<bool(int64_t, int64_t)>& admitted) {
    std::vector<int64_t> hist(256, 0);
    for (int64_t y = 0; y < kHeight; ++y) {
        for (int64_t x = 0; x < kWidth; ++x) {
            if (admitted(x, y)) {
                ++hist[static_cast<size_t>(trimodal(0, x, y))];
            }
        }
    }
    const int64_t k = referencePercentile(hist, percentile);
    ASSERT_GE(k, 0);
    for (int32_t workers : {1, 4, 8}) {
        for (int32_t tile : {64, 100, 257}) {
            SCOPED_TRACE("workers " + std::to_string(workers) + " tile " + std::to_string(tile));
            const ts::Image out = ts::runEager(scene, spec, tile, workers);
            ASSERT_EQ(out.types, std::vector<DataType>{DataType::Byte});
            int64_t mismatches = 0;
            for (int64_t y = 0; y < kHeight; ++y) {
                for (int64_t x = 0; x < kWidth; ++x) {
                    if (!admitted(x, y)) {
                        continue;
                    }
                    const double expected = static_cast<int64_t>(trimodal(0, x, y)) > k ? 255.0 : 0.0;
                    if (out.at(0, x, y) != expected) {
                        ++mismatches;
                    }
                }
            }
            EXPECT_EQ(mismatches, 0);
        }
    }
}

// Runs a one-row Byte image of the values 0..9 through the operation and returns the ten outputs.
std::vector<double> runDigits(double percentile, ThresholdDirection direction) {
    auto scene = ts::makeSyntheticScene({{10, 1, 0, 0}}, {slideio::DataType::DT_Byte},
                                        [](int, int64_t x, int64_t) { return static_cast<double>(x); });
    const ts::Image out = ts::runEager(scene, specOf(makePercentileThreshold(percentile, direction)), 64, 1);
    std::vector<double> row;
    for (int64_t x = 0; x < 10; ++x) {
        row.push_back(out.at(0, x, 0));
    }
    return row;
}

// 255 for the values in [first, last], 0 elsewhere.
std::vector<double> foregroundFrom(int64_t first, int64_t last) {
    std::vector<double> row;
    for (int64_t x = 0; x < 10; ++x) {
        row.push_back(x >= first && x <= last ? 255.0 : 0.0);
    }
    return row;
}

} // namespace

TEST(ThresholdPercentile, FactoryEqualsNamePath) {
    const OperationPtr typed = makePercentileThreshold(75.0, ThresholdDirection::Above);
    const OperationPtr named = OperationCatalog::instance().create(
        kName, OperationParameters().setDouble("percentile", 75.0).setString("direction", "Above"));
    EXPECT_TRUE(detail::parametersEqual(typed->parameters(), named->parameters()));
    EXPECT_EQ(typed->parameters().count(), 2);

    const OperationPtr below = makePercentileThreshold(10.0, ThresholdDirection::Below);
    const OperationPtr namedBelow = OperationCatalog::instance().create(
        kName, OperationParameters().setDouble("percentile", 10.0).setString("direction", "Below"));
    EXPECT_TRUE(detail::parametersEqual(below->parameters(), namedBelow->parameters()));

    // With a range the bag is completed with binCount and round-trips.
    const OperationPtr ranged = OperationCatalog::instance().create(
        kName, percentileBag(30.0).setDouble("histogramMinimum", 0.0).setDouble("histogramMaximum", 1.0));
    EXPECT_EQ(ranged->parameters().count(), 5);
    const OperationPtr replayed = OperationCatalog::instance().create(kName, ranged->parameters());
    EXPECT_TRUE(detail::parametersEqual(replayed->parameters(), ranged->parameters()));
}

TEST(ThresholdPercentile, DefaultsFillTheBag) {
    const OperationPtr op = OperationCatalog::instance().create(kName, OperationParameters());
    EXPECT_EQ(op->parameters().count(), 2);
    double percentile = -1.0;
    ASSERT_TRUE(op->parameters().getDouble("percentile", percentile));
    EXPECT_EQ(percentile, 50.0);
    EXPECT_STREQ(op->parameters().getString("direction", nullptr), "Above");
}

TEST(ThresholdPercentile, DeclaresItsContract) {
    const OperationPtr op = makePercentileThreshold(50.0, ThresholdDirection::Above);
    EXPECT_STREQ(op->name(), kName);
    EXPECT_EQ(op->arity(), ChannelArity::PerChannel);
    EXPECT_TRUE(op->needsGlobalContext());
    EXPECT_TRUE(op->supportedTypes() == DataTypeSet::all());
    EXPECT_TRUE(op->halo().isEmpty());
    for (int32_t i = 0; i < 11; ++i) {
        EXPECT_EQ(op->outputType(static_cast<DataType>(i)), DataType::Byte);
    }
    EXPECT_NE(std::string(OperationCatalog::instance().correctnessReference(kName)).find("quantile"),
              std::string::npos);
    EXPECT_NE(std::string(OperationCatalog::instance().complexityNote(kName)).find("two passes"), std::string::npos);
}

TEST(ThresholdPercentile, RejectsBadParameters) {
    for (double bad : {-1.0, 101.0}) {
        const std::string message = rejection(percentileBag(bad));
        EXPECT_NE(message.find("'percentile'"), std::string::npos) << message;
        EXPECT_NE(message.find(kName), std::string::npos) << message;
        EXPECT_EQ(message.find(std::to_string(static_cast<int64_t>(bad))), std::string::npos) << message;
    }
    // A bag cannot hold a non-finite double; the typed factory refuses them the same way.
    for (double bad : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
        try {
            makePercentileThreshold(bad, ThresholdDirection::Above);
            FAIL() << "makePercentileThreshold accepted a non-finite percentile";
        } catch (const InvalidArgumentError& e) {
            const std::string message = e.what();
            EXPECT_NE(message.find("'percentile'"), std::string::npos) << message;
            EXPECT_EQ(message.find("nan"), std::string::npos) << message;
            EXPECT_EQ(message.find("inf"), std::string::npos) << message;
        }
    }
    EXPECT_TRUE(rejection(percentileBag(0.0)).empty());
    EXPECT_TRUE(rejection(percentileBag(100.0)).empty());
    EXPECT_FALSE(rejection(OperationParameters().setString("percentile", "50")).empty());

    const std::string unknown = rejection(OperationParameters().setString("directoin", "Above"));
    EXPECT_NE(unknown.find("directoin"), std::string::npos) << unknown;
    EXPECT_NE(unknown.find(kName), std::string::npos) << unknown;
    EXPECT_FALSE(rejection(OperationParameters().setDouble("histogramMinimum", 0.0)).empty());
    EXPECT_FALSE(rejection(OperationParameters().setDouble("histogramMaximum", 1.0)).empty());
    EXPECT_FALSE(rejection(OperationParameters().setInt("binCount", 16)).empty());
    EXPECT_FALSE(rejection(OperationParameters().setDouble("histogramMinimum", 1.0).setDouble("histogramMaximum", 1.0))
                     .empty());
    EXPECT_THROW(makePercentileThreshold(50.0, static_cast<ThresholdDirection>(7)), InvalidArgumentError);
}

TEST(ThresholdPercentile, HandComputedBins) {
    // Ten values, one each: the cumulative count through value v is v + 1.
    EXPECT_EQ(runDigits(0.0, ThresholdDirection::Above), foregroundFrom(1, 9));    // target 1, k* = 0
    EXPECT_EQ(runDigits(25.0, ThresholdDirection::Above), foregroundFrom(3, 9));   // target 3, k* = 2
    EXPECT_EQ(runDigits(50.0, ThresholdDirection::Above), foregroundFrom(5, 9));   // target 5, k* = 4
    EXPECT_EQ(runDigits(99.9, ThresholdDirection::Above), foregroundFrom(10, 9));  // target 10, k* = 9
    EXPECT_EQ(runDigits(100.0, ThresholdDirection::Above), foregroundFrom(10, 9)); // target 10, k* = 9
    // Below: the bins up to and including k* are foreground.
    EXPECT_EQ(runDigits(0.0, ThresholdDirection::Below), foregroundFrom(0, 0));    // k* = 0
    EXPECT_EQ(runDigits(25.0, ThresholdDirection::Below), foregroundFrom(0, 2));   // k* = 2
    EXPECT_EQ(runDigits(50.0, ThresholdDirection::Below), foregroundFrom(0, 4));   // k* = 4
    EXPECT_EQ(runDigits(99.9, ThresholdDirection::Below), foregroundFrom(0, 9));   // k* = 9
    EXPECT_EQ(runDigits(100.0, ThresholdDirection::Below), foregroundFrom(0, 9));  // k* = 9
}

TEST(ThresholdPercentile, RefusesRepeatedSourceChannels) {
    // One call holding two planes of channel 0.
    const OperationPtr direct = makePercentileThreshold(50.0, ThresholdDirection::Above);
    std::vector<uint8_t> samples(16, uint8_t{50});
    BlockPlane planes[] = {BlockPlane{samples.data(), DataType::Byte, 4, 0},
                           BlockPlane{samples.data(), DataType::Byte, 4, 0}};
    const BlockView input(4, 4, Rect64{0, 0, 4, 4}, 0, planes, 2);
    detail::OperationContextState state;
    state.input = &input;
    state.tileRectAtLevel = state.haloRectAtLevel = state.tileRect = state.haloRect = Rect64{0, 0, 4, 4};
    state.tileIndex = 0;
    try {
        direct->accumulate(*detail::OperationContextAccess::make(std::move(state)));
        FAIL() << "accumulate accepted two planes of one source channel";
    } catch (const InvalidArgumentError& e) {
        const std::string message = e.what();
        EXPECT_NE(message.find(kName), std::string::npos) << message;
        EXPECT_NE(message.find("distinct"), std::string::npos) << message;
    }

    // Grey -> HSV gives its three planes the grey plane's one source channel.
    auto scene = ts::makeSyntheticScene({{90, 70, 0, 0}}, {slideio::DataType::DT_Byte},
                                        [](int, int64_t x, int64_t y) { return static_cast<double>((x + y) % 256); });
    PipelineSpec spec;
    spec.then(makeColourConvert(ColourSpace::Grey, ColourSpace::Hsv));
    spec.operation(kName, percentileBag(50.0).setDouble("histogramMinimum", 0.0).setDouble("histogramMaximum", 360.0));
    try {
        ts::runEager(scene, spec, 64, 2);
        FAIL() << "a run repeating a source channel into the percentile threshold succeeded";
    } catch (const TileError& e) {
        const std::string cause = e.cause();
        EXPECT_NE(cause.find(kName), std::string::npos) << cause;
        EXPECT_NE(cause.find("distinct"), std::string::npos) << cause;
    }
}

TEST(ThresholdPercentile, CombineRefusesAnotherKindOrShape) {
    const OperationPtr percentile = makePercentileThreshold(50.0, ThresholdDirection::Above);
    const OperationPtr otsu = makeOtsuThreshold(ThresholdDirection::Above);
    try {
        percentile->combine(*otsu);
        FAIL() << "combine accepted another kind of operation";
    } catch (const InvalidArgumentError& e) {
        EXPECT_NE(std::string(e.what()).find(kName), std::string::npos) << e.what();
    }
    EXPECT_THROW(otsu->combine(*percentile), InvalidArgumentError);
}

TEST(ThresholdPercentile, StreamedEqualsInMemory) {
    auto scene = ts::makeSyntheticScene({{kWidth, kHeight, 0, 0}}, {slideio::DataType::DT_Byte}, trimodal);
    for (double percentile : {5.0, 37.5, 70.0, 95.0}) {
        SCOPED_TRACE("percentile " + std::to_string(percentile));
        expectStreamedEqualsInMemory(scene, specOf(makePercentileThreshold(percentile, ThresholdDirection::Above)),
                                     percentile, [](int64_t, int64_t) { return true; });
    }
}

TEST(ThresholdPercentile, TiledEqualsSingleTile) {
    auto scene = ts::makeSyntheticScene({{kWidth, kHeight, 0, 0}}, {slideio::DataType::DT_Byte}, trimodal);
    const PipelineSpec spec = specOf(makePercentileThreshold(60.0, ThresholdDirection::Below));
    const ts::Image single = ts::runEager(scene, spec, 1024, 1);
    for (int32_t tile : {64, 100, 257}) {
        const ts::Image tiled = ts::runEager(scene, spec, tile, 4);
        EXPECT_TRUE(tiled.planes[0] == single.planes[0]) << "tile " << tile;
    }
}

TEST(ThresholdPercentile, RestrictedCountsOnlyAdmittedPixels) {
    auto scene = ts::makeSyntheticScene({{kWidth, kHeight, 0, 0}}, {slideio::DataType::DT_Byte}, trimodal);
    const Polygon polygon = triangle(30, 20, 600, 450);
    RasterMask mask(Rect64{0, 0, kWidth, kHeight}, 0, 1.0);
    rasteriseInto(mask, polygon);
    constexpr double kPercentile = 50.0;
    PipelineSpec spec = specOf(makePercentileThreshold(kPercentile, ThresholdDirection::Above));
    spec.restrictToPolygon(polygon);

    // The restriction must change the threshold, or the test proves nothing.
    std::vector<int64_t> all(256, 0);
    std::vector<int64_t> inside(256, 0);
    for (int64_t y = 0; y < kHeight; ++y) {
        for (int64_t x = 0; x < kWidth; ++x) {
            const auto v = static_cast<size_t>(trimodal(0, x, y));
            ++all[v];
            if (mask.test(Point64{x, y})) {
                ++inside[v];
            }
        }
    }
    ASSERT_NE(referencePercentile(all, kPercentile), referencePercentile(inside, kPercentile));

    expectStreamedEqualsInMemory(scene, spec, kPercentile,
                                 [&mask](int64_t x, int64_t y) { return mask.test(Point64{x, y}); });
}

TEST(ThresholdPercentile, FloatNeedsARange) {
    const auto pixel = [](int, int64_t x, int64_t y) {
        if (x == 3 && y % 17 == 0) {
            return std::numeric_limits<double>::quiet_NaN();
        }
        return trimodal(0, x, y) / 255.0;
    };
    auto scene = ts::makeSyntheticScene({{kWidth, kHeight, 0, 0}}, {slideio::DataType::DT_Float32}, pixel);

    try {
        ts::runEager(scene, specOf(makePercentileThreshold(50.0, ThresholdDirection::Above)), 128, 2);
        FAIL() << "a Float32 run without a range succeeded";
    } catch (const TileError& e) {
        const std::string cause = e.cause();
        EXPECT_NE(cause.find(kName), std::string::npos) << cause;
        EXPECT_NE(cause.find("histogramMinimum"), std::string::npos) << cause;
        EXPECT_NE(cause.find("Float32"), std::string::npos) << cause;
    }

    constexpr double kPercentile = 40.0;
    const OperationPtr ranged = OperationCatalog::instance().create(
        kName, percentileBag(kPercentile)
                   .setDouble("histogramMinimum", 0.0)
                   .setDouble("histogramMaximum", 1.0)
                   .setInt("binCount", 256));
    std::vector<int64_t> hist(256, 0);
    for (int64_t y = 0; y < kHeight; ++y) {
        for (int64_t x = 0; x < kWidth; ++x) {
            const double v = static_cast<double>(static_cast<float>(pixel(0, x, y)));
            if (!std::isnan(v)) {
                ++hist[static_cast<size_t>(binOf(v, 0.0, 1.0, 256))];
            }
        }
    }
    const int64_t k = referencePercentile(hist, kPercentile);
    ASSERT_GE(k, 0);
    for (int32_t workers : {1, 4}) {
        const ts::Image out = ts::runEager(scene, specOf(ranged), 100, workers);
        int64_t mismatches = 0;
        for (int64_t y = 0; y < kHeight; ++y) {
            for (int64_t x = 0; x < kWidth; ++x) {
                const double v = static_cast<double>(static_cast<float>(pixel(0, x, y)));
                const double expected = !std::isnan(v) && binOf(v, 0.0, 1.0, 256) > k ? 255.0 : 0.0;
                if (out.at(0, x, y) != expected) {
                    ++mismatches;
                }
            }
        }
        EXPECT_EQ(mismatches, 0) << "workers " << workers;
    }
}

TEST(ThresholdPercentile, OutOfRangeSamplesAreEndBins) {
    // Equal populations at 0 (below the range), 60, 140 and 250 (above it); over
    // [50, 150] in 10 bins only 60 (bin 1) and 140 (bin 9) are counted, while
    // thresholding treats the others as bin -1 and bin 10.
    const double values[] = {0.0, 60.0, 140.0, 250.0};
    const auto pixel = [&values](int, int64_t x, int64_t) { return values[x % 4]; };
    auto scene = ts::makeSyntheticScene({{120, 90, 0, 0}}, {slideio::DataType::DT_Byte}, pixel);
    const auto run = [&](double percentile, const char* direction) {
        return ts::runEager(scene,
                            specOf(OperationCatalog::instance().create(kName, percentileBag(percentile)
                                                                                  .setString("direction", direction)
                                                                                  .setDouble("histogramMinimum", 50.0)
                                                                                  .setDouble("histogramMaximum", 150.0)
                                                                                  .setInt("binCount", 10))),
                            64, 4);
    };
    // Median: target 1 of 2 counted samples, k* = 1.
    const ts::Image above = run(50.0, "Above");
    const ts::Image below = run(50.0, "Below");
    for (int64_t x = 0; x < 4; ++x) {
        EXPECT_EQ(above.at(0, x, 7), x >= 2 ? 255.0 : 0.0) << x;
        EXPECT_EQ(below.at(0, x, 7), x <= 1 ? 255.0 : 0.0) << x;
    }
    // The 100th: target 2, k* = 9; only the sample above the range is past it.
    const ts::Image top = run(100.0, "Above");
    const ts::Image topBelow = run(100.0, "Below");
    for (int64_t x = 0; x < 4; ++x) {
        EXPECT_EQ(top.at(0, x, 7), x == 3 ? 255.0 : 0.0) << x;
        EXPECT_EQ(topBelow.at(0, x, 7), x == 3 ? 0.0 : 255.0) << x;
    }
}

TEST(ThresholdPercentile, NothingCountedIsBackground) {
    auto scene = ts::makeSyntheticScene({{90, 70, 0, 0}}, {slideio::DataType::DT_Float32},
                                        [](int, int64_t, int64_t) { return std::numeric_limits<double>::quiet_NaN(); });
    const OperationPtr op = OperationCatalog::instance().create(
        kName, percentileBag(50.0).setDouble("histogramMinimum", 0.0).setDouble("histogramMaximum", 1.0));
    const ts::Image out = ts::runEager(scene, specOf(op), 64, 2);
    EXPECT_TRUE(std::all_of(out.planes[0].begin(), out.planes[0].end(), [](uint8_t v) { return v == 0; }));
}

TEST(ThresholdPercentile, ConstantImage) {
    auto scene = ts::makeSyntheticScene({{150, 110, 0, 0}}, {slideio::DataType::DT_Byte},
                                        [](int, int64_t, int64_t) { return 100.0; });
    for (double percentile : {0.0, 50.0, 100.0}) {
        const ts::Image above =
            ts::runEager(scene, specOf(makePercentileThreshold(percentile, ThresholdDirection::Above)), 64, 4);
        const ts::Image below =
            ts::runEager(scene, specOf(makePercentileThreshold(percentile, ThresholdDirection::Below)), 64, 4);
        EXPECT_TRUE(std::all_of(above.planes[0].begin(), above.planes[0].end(), [](uint8_t v) { return v == 0; }));
        EXPECT_TRUE(std::all_of(below.planes[0].begin(), below.planes[0].end(), [](uint8_t v) { return v == 255; }));
    }
}

TEST(ThresholdPercentile, ExactDecimalTarget) {
    // 7 / 100.0 * 100 is 7.000000000000001 in doubles; the target is exactly 7, so k* = 6.
    auto scene = ts::makeSyntheticScene({{100, 1, 0, 0}}, {slideio::DataType::DT_Byte},
                                        [](int, int64_t x, int64_t) { return static_cast<double>(x); });
    const ts::Image out = ts::runEager(scene, specOf(makePercentileThreshold(7.0, ThresholdDirection::Above)), 64, 1);
    for (int64_t x = 0; x < 100; ++x) {
        EXPECT_EQ(out.at(0, x, 0), x > 6 ? 255.0 : 0.0) << x;
    }
    // Ten values, percentile 10: target exactly 1, k* = 0.
    EXPECT_EQ(runDigits(10.0, ThresholdDirection::Above), foregroundFrom(1, 9));
}

TEST(ThresholdPercentile, FractionalPercentileExactTarget) {
    // 32.2 * 500 / 100 is 161.00000000000003 in doubles; the exact target is 161, the last zero.
    auto scene = ts::makeSyntheticScene({{500, 1, 0, 0}}, {slideio::DataType::DT_Byte},
                                        [](int, int64_t x, int64_t) { return x < 161 ? 0.0 : 255.0; });
    const ts::Image above = ts::runEager(scene, specOf(makePercentileThreshold(32.2, ThresholdDirection::Above)), 64, 1);
    const ts::Image below = ts::runEager(scene, specOf(makePercentileThreshold(32.2, ThresholdDirection::Below)), 64, 1);
    int64_t aboveCount = 0;
    int64_t belowCount = 0;
    for (int64_t x = 0; x < 500; ++x) {
        aboveCount += above.at(0, x, 0) == 255.0 ? 1 : 0;
        belowCount += below.at(0, x, 0) == 255.0 ? 1 : 0;
        EXPECT_EQ(above.at(0, x, 0), x < 161 ? 0.0 : 255.0) << x;
        EXPECT_EQ(below.at(0, x, 0), x < 161 ? 255.0 : 0.0) << x;
    }
    EXPECT_EQ(aboveCount, 339);
    EXPECT_EQ(belowCount, 161);
}

TEST(ThresholdPercentile, PercentileTargetMatchesExactDecimal) {
    // Every percentile in tenths and in hundredths against the exact integer target
    // clamp(ceil(pK * total / (100 * K)), 1, total).
    const auto sweep = [](int64_t k, int64_t maxTotal) {
        int64_t wrong = 0;
        for (int64_t pk = 0; pk <= 100 * k; ++pk) {
            const double percentile = static_cast<double>(pk) / static_cast<double>(k);
            for (int64_t total = 1; total <= maxTotal; ++total) {
                const int64_t exact = std::clamp<int64_t>((pk * total + 100 * k - 1) / (100 * k), 1, total);
                if (detail::percentileTarget(percentile, total) != exact) {
                    if (++wrong <= 5) {
                        ADD_FAILURE() << "percentile " << pk << "/" << k << " total " << total << ": got "
                                      << detail::percentileTarget(percentile, total) << ", exact " << exact;
                    }
                }
            }
        }
        return wrong;
    };
    EXPECT_EQ(sweep(10, 2000), 0);
    EXPECT_EQ(sweep(100, 2000), 0);
}

TEST(ThresholdPercentile, PercentileTargetExactAtLargeTotals) {
    constexpr int64_t kMax = 9223372036854775807LL;
    // Exact values of ceil(p * total / 100), computed with rational arithmetic.
    EXPECT_EQ(detail::percentileTarget(99.999, 17179899999LL), 17179728201LL);
    EXPECT_EQ(detail::percentileTarget(99.99, 137438959999LL), 137425216104LL);
    EXPECT_EQ(detail::percentileTarget(33.33, 274877909997LL), 91616807403LL);
    EXPECT_EQ(detail::percentileTarget(99.9, 2199023255999LL), 2196824232744LL);
    EXPECT_EQ(detail::percentileTarget(32.2, 500), 161);
    EXPECT_EQ(detail::percentileTarget(0.0, 5), 1);
    EXPECT_EQ(detail::percentileTarget(100.0, kMax), kMax);
    EXPECT_EQ(detail::percentileTarget(50.0, kMax), 4611686018427387904LL);
}

namespace {

// ceil(m * total / 100000000) for 0 <= m < 2^27 and 0 <= total < 2^62, by long
// division of the 128-bit product, held as four 32-bit limbs, by 1e8; no
// compiler-specific 128-bit type.
uint64_t wideCeilTarget(uint64_t m, uint64_t total) {
    const uint64_t lo = total & 0xFFFFFFFFu;
    const uint64_t hi = total >> 32;
    const uint64_t a = m * lo; // < 2^59
    const uint64_t b = m * hi; // < 2^57
    uint64_t limbs[4];
    uint64_t carry = 0;
    uint64_t part = (a & 0xFFFFFFFFu);
    limbs[0] = part;
    part = (a >> 32) + (b & 0xFFFFFFFFu);
    limbs[1] = part & 0xFFFFFFFFu;
    carry = part >> 32;
    part = (b >> 32) + carry;
    limbs[2] = part & 0xFFFFFFFFu;
    limbs[3] = part >> 32;
    constexpr uint64_t kDivisor = 100000000u;
    uint64_t remainder = 0;
    uint64_t quotient[4];
    for (int i = 3; i >= 0; --i) {
        const uint64_t current = (remainder << 32) | limbs[i];
        quotient[i] = current / kDivisor;
        remainder = current % kDivisor;
    }
    uint64_t result = (quotient[1] << 32) | quotient[0]; // the quotient fits 64 bits here
    if (remainder != 0) {
        ++result;
    }
    return result;
}

} // namespace

TEST(ThresholdPercentile, PercentileTargetRandomisedAgainstWideOracle) {
    std::mt19937_64 rng(20261203);
    std::uniform_int_distribution<int64_t> milliDist(0, 100000000);
    std::uniform_int_distribution<int64_t> totalDist(1, int64_t{1} << 62);
    int64_t checked = 0;
    while (checked < 10000) {
        const int64_t m = milliDist(rng);
        const double percentile = static_cast<double>(m) / 1e6;
        if (std::llround(percentile * 1e6) != m) {
            continue;
        }
        const int64_t total = totalDist(rng);
        uint64_t expected = wideCeilTarget(static_cast<uint64_t>(m), static_cast<uint64_t>(total));
        expected = std::min<uint64_t>(std::max<uint64_t>(expected, 1), static_cast<uint64_t>(total));
        ASSERT_EQ(static_cast<uint64_t>(detail::percentileTarget(percentile, total)), expected)
            << "m " << m << " total " << total;
        ++checked;
    }
}
