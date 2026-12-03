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

constexpr const char* kName = "pixel.threshold_multi_otsu";
constexpr int64_t kWidth = 640;
constexpr int64_t kHeight = 480;

// The message of the InvalidArgumentError creating pixel.threshold_multi_otsu from @p p throws; "" when none.
std::string rejection(const OperationParameters& p) {
    try {
        OperationCatalog::instance().create(kName, p);
    } catch (const InvalidArgumentError& e) {
        return e.what();
    }
    return "";
}

OperationParameters classesBag(int64_t classes, int64_t cut) {
    return OperationParameters().setInt("classes", classes).setInt("cut", cut);
}

// The population (0, 1 or 2 for the modes 40, 120 and 200) of trimodal()'s pixel.
int64_t trimodalMode(int64_t x, int64_t y) {
    int64_t mode = ((x / 53) + (y / 41) + (x * y / 997)) % 3;
    if (x + y > 640 && mode == 1) {
        mode = 2;
    }
    return mode;
}

// A textured image of three populations around 40, 120 and 200 (each spread by
// -15 to 15), in equal shares towards the top left and without the middle one
// towards the bottom right, so a restriction to the top left moves the threshold.
double trimodal(int, int64_t x, int64_t y) {
    static const double centres[] = {40.0, 120.0, 200.0};
    const double base = centres[trimodalMode(x, y)];
    const int64_t noise = ((x * 7919 + y * 104729) ^ (x * y)) % 31 - 15;
    return std::min(255.0, std::max(0.0, base + static_cast<double>(noise)));
}

// The search units multiOtsuThresholdBin uses on @p hist: from the first
// non-empty bin to the last, groups of g = ceil(occupied / 1024) bins, so one
// bin each (g = 1) up to 1024 occupied bins. first is -1 when nothing was
// counted.
struct SearchUnits {
    int64_t first = -1;
    int64_t last = -1;
    int64_t g = 1;
    int64_t count = 0;
};

SearchUnits searchUnitsOf(const std::vector<int64_t>& hist) {
    SearchUnits units;
    for (int64_t i = 0; i < static_cast<int64_t>(hist.size()); ++i) {
        if (hist[static_cast<size_t>(i)] != 0) {
            if (units.first < 0) {
                units.first = i;
            }
            units.last = i;
        }
    }
    if (units.first < 0) {
        return units;
    }
    const int64_t span = units.last - units.first + 1;
    units.g = (span + 1023) / 1024;
    units.count = (span + units.g - 1) / units.g;
    return units;
}

// The multi-class Otsu threshold bins of every cut (index cut - 1) by brute
// force over every boundary set of search units (searchUnitsOf). Prefix sums
// are formed as the search forms them (each unit's bins in ascending order,
// counts exact, index-weighted counts in double, then the units in ascending
// order) and every class is scored by multiOtsuClassScore; a set's total is
// score(c0) + (score(c1) + (... + score(cK-1))), the order in which the
// search's suffix rows nest. Sets are visited in lexicographic order and the
// first maximum (by >) wins. A boundary whose unit before it is empty is
// skipped once that earlier boundary was itself a candidate: the set with the
// earlier boundary in its place has bitwise the same score and comes first,
// so the winner is the same and a wide sparse histogram stays affordable. With
// fewer non-empty units than classes it uses as many classes as there are
// non-empty units: two are otsuThresholdBin() over the bins, and a cut beyond
// the boundaries it has gets the highest non-empty bin. Empty when nothing
// was counted.
std::vector<int64_t> referenceThresholds(const std::vector<int64_t>& hist, int32_t classes) {
    const SearchUnits units = searchUnitsOf(hist);
    if (units.first < 0) {
        return {};
    }
    const int64_t n = units.count;
    std::vector<int64_t> p(static_cast<size_t>(n + 1), 0);
    std::vector<double> q(static_cast<size_t>(n + 1), 0.0);
    int64_t nonEmpty = 0;
    for (int64_t j = 0; j < n; ++j) {
        int64_t c = 0;
        double s = 0.0;
        const int64_t end = std::min(units.first + (j + 1) * units.g, units.last + 1);
        for (int64_t i = units.first + j * units.g; i < end; ++i) {
            const int64_t count = hist[static_cast<size_t>(i)];
            c += count;
            s += static_cast<double>(i) * static_cast<double>(count);
        }
        p[static_cast<size_t>(j + 1)] = p[static_cast<size_t>(j)] + c;
        q[static_cast<size_t>(j + 1)] = q[static_cast<size_t>(j)] + s;
        if (c != 0) {
            ++nonEmpty;
        }
    }
    std::vector<int64_t> thresholds(static_cast<size_t>(classes - 1), units.last);
    const auto k = static_cast<int32_t>(std::min<int64_t>(classes, nonEmpty));
    if (k < 2) {
        return thresholds;
    }
    if (k == 2) {
        thresholds[0] = detail::otsuThresholdBin(hist);
        return thresholds;
    }
    const auto score = [&](int64_t a, int64_t b) {
        return detail::multiOtsuClassScore(static_cast<double>(p[static_cast<size_t>(b)] - p[static_cast<size_t>(a)]),
                                           q[static_cast<size_t>(b)] - q[static_cast<size_t>(a)]);
    };
    // bounds[0] = 0, bounds[1..k-1] the boundaries, bounds[k] = n.
    std::vector<int64_t> bounds(static_cast<size_t>(k + 1), 0);
    bounds[static_cast<size_t>(k)] = n;
    std::vector<int64_t> best;
    double bestValue = -std::numeric_limits<double>::infinity();
    std::function<void(int32_t)> place = [&](int32_t j) {
        if (j == k) {
            if (p[static_cast<size_t>(n)] == p[static_cast<size_t>(bounds[static_cast<size_t>(k - 1)])]) {
                return;
            }
            double total = score(bounds[static_cast<size_t>(k - 1)], n);
            for (int32_t c = k - 2; c >= 0; --c) {
                total = score(bounds[static_cast<size_t>(c)], bounds[static_cast<size_t>(c + 1)]) + total;
            }
            if (total > bestValue) {
                bestValue = total;
                best = bounds;
            }
            return;
        }
        const int64_t previous = bounds[static_cast<size_t>(j - 1)];
        for (int64_t b = previous + 1; b < n; ++b) {
            if (p[static_cast<size_t>(b)] == p[static_cast<size_t>(previous)] ||
                (b > previous + 1 && p[static_cast<size_t>(b)] == p[static_cast<size_t>(b - 1)])) {
                continue;
            }
            bounds[static_cast<size_t>(j)] = b;
            place(j + 1);
        }
    };
    place(1);
    for (int32_t cut = 1; cut < k; ++cut) {
        thresholds[static_cast<size_t>(cut - 1)] = units.first + best[static_cast<size_t>(cut)] * units.g - 1;
    }
    return thresholds;
}

// The multi-class Otsu threshold bin of @p cut by brute force (referenceThresholds);
// -2 when nothing was counted.
int64_t referenceMultiOtsu(const std::vector<int64_t>& hist, int32_t classes, int32_t cut) {
    const std::vector<int64_t> thresholds = referenceThresholds(hist, classes);
    return thresholds.empty() ? -2 : thresholds[static_cast<size_t>(cut - 1)];
}

// A random histogram of @p bins bins: counts 0 to 1000, each bin empty with
// probability @p zeros.
std::vector<int64_t> randomHistogram(std::mt19937_64& rng, int64_t bins, double zeros) {
    std::uniform_int_distribution<int64_t> count(0, 1000);
    std::uniform_real_distribution<double> unit(0.0, 1.0);
    std::vector<int64_t> hist(static_cast<size_t>(bins), 0);
    for (auto& c : hist) {
        c = unit(rng) < zeros ? 0 : count(rng);
    }
    if (std::all_of(hist.begin(), hist.end(), [](int64_t c) { return c == 0; })) {
        hist[static_cast<size_t>(rng() % static_cast<uint64_t>(bins))] = 1;
    }
    return hist;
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

// Accumulates one width x height tile at the origin, its planes given as raw
// samples, as the framework's first pass would.
void accumulateTile(Operation& op, const std::vector<DataType>& types, const std::vector<int32_t>& channels,
                    int64_t width, int64_t height, std::vector<std::vector<uint8_t>> planes) {
    std::vector<BlockPlane> described;
    for (size_t p = 0; p < planes.size(); ++p) {
        described.push_back(BlockPlane{planes[p].data(), types[p], width * dataTypeSizeBytes(types[p]), channels[p]});
    }
    const BlockView input(width, height, Rect64{0, 0, width, height}, 0, described.data(),
                          static_cast<int32_t>(described.size()));
    detail::OperationContextState state;
    state.input = &input;
    state.tileRectAtLevel = state.haloRectAtLevel = state.tileRect = state.haloRect = Rect64{0, 0, width, height};
    state.tileIndex = 0;
    op.accumulate(*detail::OperationContextAccess::make(std::move(state)));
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

// The trimodal image's histogram over the pixels @p admitted accepts.
std::vector<int64_t> trimodalHistogram(const std::function<bool(int64_t, int64_t)>& admitted) {
    std::vector<int64_t> hist(256, 0);
    for (int64_t y = 0; y < kHeight; ++y) {
        for (int64_t x = 0; x < kWidth; ++x) {
            if (admitted(x, y)) {
                ++hist[static_cast<size_t>(trimodal(0, x, y))];
            }
        }
    }
    return hist;
}

// Builds the in-memory histogram of the trimodal Byte image over the admitted
// pixels, takes the brute-force bin and checks every run (workers x tile sizes)
// against thresholding at it, on the admitted pixels.
void expectStreamedEqualsInMemory(const std::shared_ptr<slideio::Scene>& scene, const PipelineSpec& spec,
                                  int32_t classes, int32_t cut,
                                  const std::function<bool(int64_t, int64_t)>& admitted) {
    const int64_t k = referenceMultiOtsu(trimodalHistogram(admitted), classes, cut);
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

} // namespace

TEST(ThresholdMultiOtsu, FactoryEqualsNamePath) {
    const OperationPtr typed = makeMultiOtsuThreshold(3, 2, ThresholdDirection::Above);
    const OperationPtr named = OperationCatalog::instance().create(
        kName, classesBag(3, 2).setString("direction", "Above"));
    EXPECT_TRUE(detail::parametersEqual(typed->parameters(), named->parameters()));
    EXPECT_EQ(typed->parameters().count(), 3);

    const OperationPtr below = makeMultiOtsuThreshold(4, 1, ThresholdDirection::Below);
    const OperationPtr namedBelow =
        OperationCatalog::instance().create(kName, classesBag(4, 1).setString("direction", "Below"));
    EXPECT_TRUE(detail::parametersEqual(below->parameters(), namedBelow->parameters()));
    EXPECT_FALSE(detail::parametersEqual(below->parameters(), typed->parameters()));

    // With a range the bag is completed with binCount and round-trips.
    const OperationPtr ranged = OperationCatalog::instance().create(
        kName, classesBag(5, 2).setDouble("histogramMinimum", 0.0).setDouble("histogramMaximum", 1.0));
    EXPECT_EQ(ranged->parameters().count(), 6);
    const OperationPtr replayed = OperationCatalog::instance().create(kName, ranged->parameters());
    EXPECT_TRUE(detail::parametersEqual(replayed->parameters(), ranged->parameters()));
}

TEST(ThresholdMultiOtsu, DefaultsFillTheBag) {
    const OperationPtr op = OperationCatalog::instance().create(kName, OperationParameters());
    EXPECT_EQ(op->parameters().count(), 3);
    int64_t classes = 0;
    int64_t cut = 0;
    ASSERT_TRUE(op->parameters().getInt("classes", classes));
    ASSERT_TRUE(op->parameters().getInt("cut", cut));
    EXPECT_EQ(classes, 3);
    EXPECT_EQ(cut, 2);
    EXPECT_STREQ(op->parameters().getString("direction", nullptr), "Above");

    // A missing cut follows classes.
    const OperationPtr four = OperationCatalog::instance().create(kName, OperationParameters().setInt("classes", 4));
    ASSERT_TRUE(four->parameters().getInt("cut", cut));
    EXPECT_EQ(cut, 3);
    const OperationPtr two = OperationCatalog::instance().create(kName, OperationParameters().setInt("classes", 2));
    ASSERT_TRUE(two->parameters().getInt("cut", cut));
    EXPECT_EQ(cut, 1);
}

TEST(ThresholdMultiOtsu, DeclaresItsContract) {
    const OperationPtr op = makeMultiOtsuThreshold(3, 2, ThresholdDirection::Above);
    EXPECT_STREQ(op->name(), kName);
    EXPECT_EQ(op->arity(), ChannelArity::PerChannel);
    EXPECT_TRUE(op->needsGlobalContext());
    EXPECT_TRUE(op->supportedTypes() == DataTypeSet::all());
    EXPECT_TRUE(op->halo().isEmpty());
    for (int32_t i = 0; i < 11; ++i) {
        EXPECT_EQ(op->outputType(static_cast<DataType>(i)), DataType::Byte);
    }
    EXPECT_NE(std::string(OperationCatalog::instance().correctnessReference(kName))
                  .find("Liao P-S, Chen T-S, Chung P-C. A fast algorithm for multilevel thresholding. J Inf Sci Eng "
                        "2001;17:713-727"),
              std::string::npos);
    EXPECT_NE(std::string(OperationCatalog::instance().complexityNote(kName)).find("two passes"), std::string::npos);
}

TEST(ThresholdMultiOtsu, RejectsBadParameters) {
    for (int64_t bad : {int64_t{1}, int64_t{6}, int64_t{0}, int64_t{-3}, (int64_t{1} << 32) + 3}) {
        const std::string message = rejection(OperationParameters().setInt("classes", bad));
        EXPECT_NE(message.find("'classes'"), std::string::npos) << bad << ": " << message;
        EXPECT_NE(message.find(kName), std::string::npos) << message;
        EXPECT_EQ(message.find(std::to_string(bad)), std::string::npos) << message;
    }
    const auto expectCutRefused = [](int64_t classes, int64_t cut) {
        const std::string message = rejection(classesBag(classes, cut));
        EXPECT_NE(message.find("'cut'"), std::string::npos) << classes << "/" << cut << ": " << message;
        EXPECT_NE(message.find(kName), std::string::npos) << message;
        EXPECT_EQ(message.find(std::to_string(cut)), std::string::npos) << message;
    };
    expectCutRefused(3, 0);
    expectCutRefused(3, 3);
    expectCutRefused(2, 2);
    expectCutRefused(5, 5);
    expectCutRefused(4, (int64_t{1} << 32) + 1);
    for (int32_t classes = 2; classes <= 5; ++classes) {
        for (int32_t cut = 1; cut < classes; ++cut) {
            EXPECT_TRUE(rejection(classesBag(classes, cut)).empty()) << classes << "/" << cut;
        }
    }
    EXPECT_FALSE(rejection(OperationParameters().setString("classes", "3")).empty());
    EXPECT_FALSE(rejection(OperationParameters().setDouble("cut", 1.0)).empty());
    // classes = INT64_MIN from a pipeline file, with and without a cut: refused
    // by name, with no overflow computing the default cut.
    const std::string lowest = rejection(OperationParameters().setInt("classes", std::numeric_limits<int64_t>::min()));
    EXPECT_NE(lowest.find("'classes'"), std::string::npos) << lowest;
    EXPECT_NE(lowest.find(kName), std::string::npos) << lowest;
    EXPECT_THROW(OperationCatalog::instance().create(kName, OperationParameters().setInt(
                                                                "classes", std::numeric_limits<int64_t>::min())),
                 InvalidArgumentError);
    EXPECT_THROW(makeMultiOtsuThreshold(1, 1, ThresholdDirection::Above), InvalidArgumentError);
    EXPECT_THROW(makeMultiOtsuThreshold(3, 0, ThresholdDirection::Above), InvalidArgumentError);
    EXPECT_THROW(makeMultiOtsuThreshold(3, 2, static_cast<ThresholdDirection>(7)), InvalidArgumentError);

    const std::string unknown = rejection(OperationParameters().setString("directoin", "Above"));
    EXPECT_NE(unknown.find("directoin"), std::string::npos) << unknown;
    EXPECT_NE(unknown.find(kName), std::string::npos) << unknown;
    EXPECT_FALSE(rejection(OperationParameters().setDouble("histogramMinimum", 0.0)).empty());
    EXPECT_FALSE(rejection(OperationParameters().setDouble("histogramMaximum", 1.0)).empty());
    EXPECT_FALSE(rejection(OperationParameters().setInt("binCount", 16)).empty());
    EXPECT_FALSE(rejection(OperationParameters().setDouble("histogramMinimum", 1.0).setDouble("histogramMaximum", 1.0))
                     .empty());
}

TEST(ThresholdMultiOtsu, TwoClassesEqualOtsuBitForBit) {
    std::mt19937_64 rng(1);
    const int64_t sizes[] = {2, 7, 256, 1024, 1025, 4096, 65536};
    for (int32_t trial = 0; trial < 200; ++trial) {
        const int64_t bins = sizes[static_cast<size_t>(trial) % 7];
        const std::vector<int64_t> hist = randomHistogram(rng, bins, 0.3);
        EXPECT_EQ(detail::multiOtsuThresholdBin(hist, 2, 1), detail::otsuThresholdBin(hist))
            << "trial " << trial << " bins " << bins;
    }
}

namespace {

// Runs @p a and @p b on @p scene and expects the same masks, pixel for pixel.
void expectSameMasks(const std::shared_ptr<slideio::Scene>& scene, const OperationPtr& a, const OperationPtr& b) {
    for (int32_t workers : {1, 4}) {
        SCOPED_TRACE("workers " + std::to_string(workers));
        const ts::Image outA = ts::runEager(scene, specOf(a), 100, workers);
        const ts::Image outB = ts::runEager(scene, specOf(b), 100, workers);
        ASSERT_EQ(outA.types, outB.types);
        int64_t differences = 0;
        int64_t foreground = 0;
        for (int64_t y = 0; y < kHeight; ++y) {
            for (int64_t x = 0; x < kWidth; ++x) {
                if (outA.at(0, x, y) != outB.at(0, x, y)) {
                    ++differences;
                }
                if (outA.at(0, x, y) != 0.0) {
                    ++foreground;
                }
            }
        }
        EXPECT_EQ(differences, 0);
        EXPECT_GT(foreground, 0);
        EXPECT_LT(foreground, kWidth * kHeight);
    }
}

} // namespace

// The operations themselves, not the search function: two classes is pixel.threshold_otsu.
TEST(ThresholdMultiOtsu, TwoClassesEqualOtsuOperation) {
    auto byteScene = ts::makeSyntheticScene({{kWidth, kHeight, 0, 0}}, {slideio::DataType::DT_Byte}, trimodal);
    expectSameMasks(byteScene, makeMultiOtsuThreshold(2, 1, ThresholdDirection::Above),
                    makeOtsuThreshold(ThresholdDirection::Above));

    auto floatScene = ts::makeSyntheticScene({{kWidth, kHeight, 0, 0}}, {slideio::DataType::DT_Float32},
                                             [](int c, int64_t x, int64_t y) { return trimodal(c, x, y) / 255.0; });
    const auto range = [](OperationParameters p) {
        return p.setDouble("histogramMinimum", 0.0).setDouble("histogramMaximum", 1.0).setInt("binCount", 256);
    };
    expectSameMasks(floatScene,
                    OperationCatalog::instance().create(kName, range(classesBag(2, 1))),
                    OperationCatalog::instance().create("pixel.threshold_otsu", range(OperationParameters())));
}

TEST(ThresholdMultiOtsu, RefusesRepeatedSourceChannels) {
    // One call holding two planes of channel 0.
    const OperationPtr direct = makeMultiOtsuThreshold(3, 2, ThresholdDirection::Above);
    std::vector<uint8_t> samples(16, uint8_t{50});
    try {
        accumulateTile(*direct, {DataType::Byte, DataType::Byte}, {0, 0}, 4, 4, {samples, samples});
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
    spec.operation(kName, classesBag(3, 2)
                              .setDouble("histogramMinimum", 0.0)
                              .setDouble("histogramMaximum", 360.0));
    try {
        ts::runEager(scene, spec, 64, 2);
        FAIL() << "a run repeating a source channel into multi-class Otsu succeeded";
    } catch (const TileError& e) {
        const std::string cause = e.cause();
        EXPECT_NE(cause.find(kName), std::string::npos) << cause;
        EXPECT_NE(cause.find("distinct"), std::string::npos) << cause;
    }
}

TEST(ThresholdMultiOtsu, BruteForceAgreesIncludingTies) {
    // Hand-made ties: a symmetric histogram, and four equal bins.
    const std::vector<int64_t> symmetric = {5, 0, 5, 0, 5};
    const std::vector<int64_t> flat = {1, 1, 1, 1};
    for (int32_t classes = 2; classes <= 5; ++classes) {
        for (int32_t cut = 1; cut < classes; ++cut) {
            EXPECT_EQ(detail::multiOtsuThresholdBin(symmetric, classes, cut),
                      referenceMultiOtsu(symmetric, classes, cut))
                << classes << "/" << cut;
            EXPECT_EQ(detail::multiOtsuThresholdBin(flat, classes, cut), referenceMultiOtsu(flat, classes, cut))
                << classes << "/" << cut;
        }
    }
    // {5,0,5,0,5}: three classes are the three populations, boundaries at the
    // smallest group ends, so k* is 0 and 2.
    EXPECT_EQ(detail::multiOtsuThresholdBin(symmetric, 3, 1), 0);
    EXPECT_EQ(detail::multiOtsuThresholdBin(symmetric, 3, 2), 2);

    std::mt19937_64 rng(2);
    std::uniform_int_distribution<int64_t> binCount(2, 64);
    const double zeroShares[] = {0.0, 0.3, 0.9};
    for (int32_t trial = 0; trial < 500; ++trial) {
        const int64_t bins = binCount(rng);
        const std::vector<int64_t> hist = randomHistogram(rng, bins, zeroShares[static_cast<size_t>(trial) % 3]);
        for (int32_t classes = 2; classes <= 5; ++classes) {
            for (int32_t cut = 1; cut < classes; ++cut) {
                ASSERT_EQ(detail::multiOtsuThresholdBin(hist, classes, cut), referenceMultiOtsu(hist, classes, cut))
                    << "trial " << trial << " bins " << bins << " classes " << classes << " cut " << cut;
            }
        }
    }
}

TEST(ThresholdMultiOtsu, TrimodalAnalytic) {
    auto scene = ts::makeSyntheticScene({{kWidth, kHeight, 0, 0}}, {slideio::DataType::DT_Byte}, trimodal);
    const std::vector<int64_t> hist = trimodalHistogram([](int64_t, int64_t) { return true; });
    // The populations span 25..55, 105..135 and 185..215 with empty bins between
    // them; the smallest boundary wins the tie across a gap, so k* is the top of
    // the population below the boundary.
    const int64_t lower = detail::multiOtsuThresholdBin(hist, 3, 1);
    const int64_t upper = detail::multiOtsuThresholdBin(hist, 3, 2);
    EXPECT_GE(lower, 55);
    EXPECT_LE(lower, 104);
    EXPECT_GE(upper, 135);
    EXPECT_LE(upper, 184);

    for (int32_t cut : {1, 2}) {
        SCOPED_TRACE("cut " + std::to_string(cut));
        const ts::Image out =
            ts::runEager(scene, specOf(makeMultiOtsuThreshold(3, cut, ThresholdDirection::Above)), 100, 4);
        int64_t mismatches = 0;
        for (int64_t y = 0; y < kHeight; ++y) {
            for (int64_t x = 0; x < kWidth; ++x) {
                const double expected = trimodalMode(x, y) >= cut ? 255.0 : 0.0;
                if (out.at(0, x, y) != expected) {
                    ++mismatches;
                }
            }
        }
        EXPECT_EQ(mismatches, 0);
    }
}

namespace {

// Expects the search to equal the brute force on @p hist for every cut of
// @p classes.
void expectEqualsReference(const std::vector<int64_t>& hist, int32_t classes, const std::string& label) {
    const std::vector<int64_t> expected = referenceThresholds(hist, classes);
    ASSERT_EQ(expected.size(), static_cast<size_t>(classes - 1)) << label;
    for (int32_t cut = 1; cut < classes; ++cut) {
        EXPECT_EQ(detail::multiOtsuThresholdBin(hist, classes, cut), expected[static_cast<size_t>(cut - 1)])
            << label << " classes " << classes << " cut " << cut;
    }
}

// A histogram of @p bins bins with @p occupied random non-empty bins, counts 1 to 1000.
std::vector<int64_t> sparseHistogram(std::mt19937_64& rng, int64_t bins, int32_t occupied) {
    std::uniform_int_distribution<int64_t> at(0, bins - 1);
    std::uniform_int_distribution<int64_t> count(1, 1000);
    std::vector<int64_t> hist(static_cast<size_t>(bins), 0);
    for (int32_t i = 0; i < occupied; ++i) {
        hist[static_cast<size_t>(at(rng))] = count(rng);
    }
    return hist;
}

} // namespace

TEST(ThresholdMultiOtsu, GroupsBinsAbove1024) {
    // A UInt16 per-value histogram occupying bins 6250 to 53756: 47507 occupied
    // bins in groups of 47 from the first, so a boundary ends such a group, and
    // the search equals the grouped brute force.
    const auto pixel = [](int, int64_t x, int64_t y) { return trimodal(0, x, y) * 250.0 + static_cast<double>(x % 7); };
    auto scene = ts::makeSyntheticScene({{kWidth, kHeight, 0, 0}}, {slideio::DataType::DT_UInt16}, pixel);
    std::vector<int64_t> hist(65536, 0);
    for (int64_t y = 0; y < kHeight; ++y) {
        for (int64_t x = 0; x < kWidth; ++x) {
            ++hist[static_cast<size_t>(pixel(0, x, y))];
        }
    }
    const SearchUnits units = searchUnitsOf(hist);
    ASSERT_EQ(units.first, 6250);
    ASSERT_EQ(units.last, 53756);
    ASSERT_EQ(units.g, 47);
    for (int32_t cut : {1, 2}) {
        SCOPED_TRACE("cut " + std::to_string(cut));
        const int64_t k = detail::multiOtsuThresholdBin(hist, 3, cut);
        EXPECT_EQ((k - units.first + 1) % units.g, 0) << k;
        EXPECT_EQ(k, referenceMultiOtsu(hist, 3, cut));
        const ts::Image out =
            ts::runEager(scene, specOf(makeMultiOtsuThreshold(3, cut, ThresholdDirection::Above)), 128, 4);
        int64_t mismatches = 0;
        for (int64_t y = 0; y < kHeight; ++y) {
            for (int64_t x = 0; x < kWidth; ++x) {
                const double expected = static_cast<int64_t>(pixel(0, x, y)) > k ? 255.0 : 0.0;
                if (out.at(0, x, y) != expected) {
                    ++mismatches;
                }
            }
        }
        EXPECT_EQ(mismatches, 0);
    }

    // Random dense 65536-bin histograms occupied end to end, groups of 64: three
    // classes equal the grouped brute force, and every boundary ends a group.
    std::mt19937_64 rng(3);
    for (int32_t trial = 0; trial < 4; ++trial) {
        std::vector<int64_t> wide = randomHistogram(rng, 65536, 0.3);
        wide.front() = std::max<int64_t>(wide.front(), 1);
        wide.back() = std::max<int64_t>(wide.back(), 1);
        ASSERT_EQ(searchUnitsOf(wide).g, 64);
        expectEqualsReference(wide, 3, "dense trial " + std::to_string(trial));
        for (int32_t classes = 3; classes <= 5; ++classes) {
            for (int32_t cut = 1; cut < classes; ++cut) {
                EXPECT_EQ(detail::multiOtsuThresholdBin(wide, classes, cut) % 64, 63) << classes << "/" << cut;
            }
        }
    }
    // Sparse wide histograms, 24 non-empty bins: the brute force over 4 and 5
    // classes is affordable, and the occupied span decides the grouping.
    for (int64_t bins : {int64_t{65536}, int64_t{1025}, int64_t{200000}}) {
        for (int32_t trial = 0; trial < 3; ++trial) {
            const std::vector<int64_t> sparse = sparseHistogram(rng, bins, 24);
            for (int32_t classes = 3; classes <= 5; ++classes) {
                expectEqualsReference(sparse, classes,
                                      "sparse bins " + std::to_string(bins) + " trial " + std::to_string(trial));
            }
        }
    }
    // 1025 bins occupied end to end: groups of 2.
    std::vector<int64_t> justOver = randomHistogram(rng, 1025, 0.3);
    justOver.front() = std::max<int64_t>(justOver.front(), 1);
    justOver.back() = std::max<int64_t>(justOver.back(), 1);
    ASSERT_EQ(searchUnitsOf(justOver).g, 2);
    for (int32_t cut : {1, 2}) {
        EXPECT_EQ(detail::multiOtsuThresholdBin(justOver, 3, cut) % 2, 1) << cut;
    }
    expectEqualsReference(justOver, 3, "1025 bins");

    // 1024 bins are not grouped: the search equals the ungrouped brute force.
    for (double zeros : {0.3, 0.95}) {
        const std::vector<int64_t> atLimit = randomHistogram(rng, 1024, zeros);
        ASSERT_EQ(searchUnitsOf(atLimit).g, 1);
        expectEqualsReference(atLimit, 3, "1024 bins, zeros " + std::to_string(zeros));
    }
}

TEST(ThresholdMultiOtsu, GroupsOverTheOccupiedBins) {
    // A 16-bit slide holding 8-bit content: the occupied bins are 25 to 215, so
    // nothing is grouped and five classes are found at full resolution, with the
    // same mask as on the Byte slide of the same content. (Grouping the whole
    // 65536-bin range in groups of 64 would see four non-empty groups, drop a
    // class and make everything background at the top cut.)
    auto byteScene = ts::makeSyntheticScene({{kWidth, kHeight, 0, 0}}, {slideio::DataType::DT_Byte}, trimodal);
    auto wideScene = ts::makeSyntheticScene({{kWidth, kHeight, 0, 0}}, {slideio::DataType::DT_UInt16}, trimodal);
    const std::vector<int64_t> narrow = trimodalHistogram([](int64_t, int64_t) { return true; });
    std::vector<int64_t> hist(65536, 0);
    std::copy(narrow.begin(), narrow.end(), hist.begin());
    const SearchUnits units = searchUnitsOf(hist);
    ASSERT_EQ(units.first, 25);
    ASSERT_EQ(units.last, 215);
    ASSERT_EQ(units.g, 1);
    for (int32_t classes = 3; classes <= 5; ++classes) {
        const std::vector<int64_t> expected = referenceThresholds(hist, classes);
        for (int32_t cut = 1; cut < classes; ++cut) {
            SCOPED_TRACE("classes " + std::to_string(classes) + " cut " + std::to_string(cut));
            const int64_t k = detail::multiOtsuThresholdBin(hist, classes, cut);
            EXPECT_EQ(k, expected[static_cast<size_t>(cut - 1)]);
            EXPECT_EQ(k, detail::multiOtsuThresholdBin(narrow, classes, cut));
            EXPECT_GE(k, 25);
            EXPECT_LT(k, 215);
            const PipelineSpec spec = specOf(makeMultiOtsuThreshold(classes, cut, ThresholdDirection::Above));
            const ts::Image wide = ts::runEager(wideScene, spec, 128, 4);
            const ts::Image byte = ts::runEager(byteScene, spec, 128, 4);
            EXPECT_TRUE(wide.planes[0] == byte.planes[0]);
            const auto foreground = std::count(wide.planes[0].begin(), wide.planes[0].end(), uint8_t{255});
            EXPECT_GT(foreground, 0);
            EXPECT_LT(foreground, kWidth * kHeight);
        }
    }

    // Content from 1000 to 1030 of a 16-bit type: 31 occupied bins, ungrouped,
    // and every threshold lies among them.
    std::vector<int64_t> offset(65536, 0);
    for (int64_t i = 0; i <= 30; ++i) {
        offset[static_cast<size_t>(1000 + i)] = 1 + (i * 37) % 11;
    }
    ASSERT_EQ(searchUnitsOf(offset).g, 1);
    for (int32_t classes = 3; classes <= 5; ++classes) {
        expectEqualsReference(offset, classes, "offset content");
        for (int32_t cut = 1; cut < classes; ++cut) {
            const int64_t k = detail::multiOtsuThresholdBin(offset, classes, cut);
            EXPECT_GE(k, 1000) << classes << "/" << cut;
            EXPECT_LT(k, 1030) << classes << "/" << cut;
        }
    }

    // Content spanning 1025 bins from bin 5000: groups of 2 counted from there,
    // so a boundary ends a group counted from bin 5000, not from bin 0.
    std::mt19937_64 rng(5);
    std::vector<int64_t> shifted(65536, 0);
    const std::vector<int64_t> content = randomHistogram(rng, 1025, 0.3);
    std::copy(content.begin(), content.end(), shifted.begin() + 5000);
    shifted[5000] = std::max<int64_t>(shifted[5000], 1);
    shifted[6024] = std::max<int64_t>(shifted[6024], 1);
    ASSERT_EQ(searchUnitsOf(shifted).g, 2);
    for (int32_t cut : {1, 2}) {
        const int64_t k = detail::multiOtsuThresholdBin(shifted, 3, cut);
        EXPECT_EQ((k - 5000 + 1) % 2, 0) << cut;
    }
    expectEqualsReference(shifted, 3, "shifted content");
}

TEST(ThresholdMultiOtsu, FewerNonEmptyBinsThanClasses) {
    std::vector<int64_t> hist(256, 0);
    hist[30] = 17;
    hist[200] = 5;
    EXPECT_EQ(detail::multiOtsuThresholdBin(hist, 3, 2), 200);
    EXPECT_EQ(detail::multiOtsuThresholdBin(hist, 5, 4), 200);
    EXPECT_EQ(detail::multiOtsuThresholdBin(hist, 3, 1), detail::otsuThresholdBin(hist));
    EXPECT_EQ(detail::multiOtsuThresholdBin(hist, 5, 1), detail::otsuThresholdBin(hist));
    EXPECT_EQ(detail::otsuThresholdBin(hist), 30);
    // One non-empty bin: k* is that bin whatever the cut.
    std::vector<int64_t> single(256, 0);
    single[77] = 3;
    EXPECT_EQ(detail::multiOtsuThresholdBin(single, 3, 1), 77);
    EXPECT_EQ(detail::multiOtsuThresholdBin(single, 4, 3), 77);
    // Two non-empty groups of a grouped histogram, several bins each: the
    // two-class search is Otsu's over the bins, not over the groups (whose
    // first ends at bin 63).
    std::vector<int64_t> twoGroups(65536, 0);
    twoGroups[0] = twoGroups[1] = twoGroups[2] = 4;
    twoGroups[65533] = twoGroups[65534] = twoGroups[65535] = 4;
    ASSERT_EQ(searchUnitsOf(twoGroups).g, 64);
    EXPECT_EQ(detail::otsuThresholdBin(twoGroups), 2);
    EXPECT_EQ(detail::multiOtsuThresholdBin(twoGroups, 3, 1), 2);
    EXPECT_EQ(detail::multiOtsuThresholdBin(twoGroups, 5, 1), 2);
    EXPECT_EQ(detail::multiOtsuThresholdBin(twoGroups, 3, 2), 65535);
    EXPECT_EQ(detail::multiOtsuThresholdBin(twoGroups, 5, 4), 65535);

    // Through a run: two values, the default top cut makes all background for Above.
    auto scene = ts::makeSyntheticScene({{90, 70, 0, 0}}, {slideio::DataType::DT_Byte},
                                        [](int, int64_t x, int64_t) { return x % 2 == 0 ? 30.0 : 200.0; });
    const ts::Image top = ts::runEager(scene, specOf(makeMultiOtsuThreshold(3, 2, ThresholdDirection::Above)), 64, 4);
    EXPECT_TRUE(std::all_of(top.planes[0].begin(), top.planes[0].end(), [](uint8_t v) { return v == 0; }));
    const ts::Image low = ts::runEager(scene, specOf(makeMultiOtsuThreshold(3, 1, ThresholdDirection::Above)), 64, 4);
    for (int64_t x = 0; x < 6; ++x) {
        EXPECT_EQ(low.at(0, x, 3), x % 2 == 0 ? 0.0 : 255.0) << x;
    }
}

TEST(ThresholdMultiOtsu, CombineRefusesAnotherKindOrShape) {
    const OperationPtr multi = makeMultiOtsuThreshold(3, 2, ThresholdDirection::Above);
    const OperationPtr otsu = makeOtsuThreshold(ThresholdDirection::Above);
    const OperationPtr percentile = makePercentileThreshold(50.0, ThresholdDirection::Above);
    try {
        multi->combine(*otsu);
        FAIL() << "combine accepted another kind of operation";
    } catch (const InvalidArgumentError& e) {
        EXPECT_NE(std::string(e.what()).find(kName), std::string::npos) << e.what();
    }
    EXPECT_THROW(multi->combine(*percentile), InvalidArgumentError);
    EXPECT_THROW(otsu->combine(*multi), InvalidArgumentError);

    // Two accumulators of channel 0 whose histograms span different ranges.
    const auto ranged = [](double maximum) {
        return OperationCatalog::instance().create(
            kName, OperationParameters().setDouble("histogramMinimum", 0.0).setDouble("histogramMaximum", maximum));
    };
    const OperationPtr narrow = ranged(100.0);
    const OperationPtr wide = ranged(200.0);
    std::vector<uint8_t> samples(16, uint8_t{50});
    accumulateTile(*narrow, {DataType::Byte}, {0}, 4, 4, {samples});
    accumulateTile(*wide, {DataType::Byte}, {0}, 4, 4, {samples});
    try {
        narrow->combine(*wide);
        FAIL() << "combine accepted a histogram of another shape";
    } catch (const InvalidArgumentError& e) {
        EXPECT_NE(std::string(e.what()).find(kName), std::string::npos) << e.what();
    }
}

TEST(ThresholdMultiOtsu, StreamedEqualsInMemory) {
    auto scene = ts::makeSyntheticScene({{kWidth, kHeight, 0, 0}}, {slideio::DataType::DT_Byte}, trimodal);
    for (int32_t cut : {1, 2}) {
        SCOPED_TRACE("cut " + std::to_string(cut));
        expectStreamedEqualsInMemory(scene, specOf(makeMultiOtsuThreshold(3, cut, ThresholdDirection::Above)), 3, cut,
                                     [](int64_t, int64_t) { return true; });
    }
}

TEST(ThresholdMultiOtsu, TiledEqualsSingleTile) {
    auto scene = ts::makeSyntheticScene({{kWidth, kHeight, 0, 0}}, {slideio::DataType::DT_Byte}, trimodal);
    const PipelineSpec spec = specOf(makeMultiOtsuThreshold(4, 2, ThresholdDirection::Below));
    const ts::Image single = ts::runEager(scene, spec, 1024, 1);
    for (int32_t tile : {64, 100, 257}) {
        const ts::Image tiled = ts::runEager(scene, spec, tile, 4);
        EXPECT_TRUE(tiled.planes[0] == single.planes[0]) << "tile " << tile;
    }
}

TEST(ThresholdMultiOtsu, RestrictedCountsOnlyAdmittedPixels) {
    auto scene = ts::makeSyntheticScene({{kWidth, kHeight, 0, 0}}, {slideio::DataType::DT_Byte}, trimodal);
    const Polygon polygon = triangle(30, 20, 600, 450);
    RasterMask mask(Rect64{0, 0, kWidth, kHeight}, 0, 1.0);
    rasteriseInto(mask, polygon);
    // Three populations in four classes: one population is split, and where
    // depends on which pixels are counted.
    constexpr int32_t kClasses = 4;
    constexpr int32_t kCut = 2;
    PipelineSpec spec = specOf(makeMultiOtsuThreshold(kClasses, kCut, ThresholdDirection::Above));
    spec.restrictToPolygon(polygon);

    // The restriction must change the threshold, or the test proves nothing.
    const std::vector<int64_t> all = trimodalHistogram([](int64_t, int64_t) { return true; });
    const std::vector<int64_t> inside =
        trimodalHistogram([&mask](int64_t x, int64_t y) { return mask.test(Point64{x, y}); });
    ASSERT_NE(referenceMultiOtsu(all, kClasses, kCut), referenceMultiOtsu(inside, kClasses, kCut));

    expectStreamedEqualsInMemory(scene, spec, kClasses, kCut,
                                 [&mask](int64_t x, int64_t y) { return mask.test(Point64{x, y}); });
}

TEST(ThresholdMultiOtsu, FloatNeedsARange) {
    const auto pixel = [](int, int64_t x, int64_t y) {
        if (x == 3 && y % 17 == 0) {
            return std::numeric_limits<double>::quiet_NaN();
        }
        return trimodal(0, x, y) / 255.0;
    };
    auto scene = ts::makeSyntheticScene({{kWidth, kHeight, 0, 0}}, {slideio::DataType::DT_Float32}, pixel);

    try {
        ts::runEager(scene, specOf(makeMultiOtsuThreshold(3, 2, ThresholdDirection::Above)), 128, 2);
        FAIL() << "a Float32 run without a range succeeded";
    } catch (const TileError& e) {
        const std::string cause = e.cause();
        EXPECT_NE(cause.find(kName), std::string::npos) << cause;
        EXPECT_NE(cause.find("histogramMinimum"), std::string::npos) << cause;
        EXPECT_NE(cause.find("Float32"), std::string::npos) << cause;
    }

    const OperationPtr ranged = OperationCatalog::instance().create(
        kName, classesBag(3, 2)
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
    const int64_t k = referenceMultiOtsu(hist, 3, 2);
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

TEST(ThresholdMultiOtsu, OutOfRangeSamplesAreEndBins) {
    // Equal populations at 0 (below the range), 60, 100, 140 and 250 (above it);
    // over [50, 150] in 10 bins only 60 (bin 1), 100 (bin 5) and 140 (bin 9) are
    // counted, while thresholding treats the others as bin -1 and bin 10. Three
    // classes are the three counted populations, with the boundaries at the
    // smallest group ends: k* is 1 for cut 1 and 5 for cut 2.
    const double values[] = {0.0, 60.0, 100.0, 140.0, 250.0};
    const auto pixel = [&values](int, int64_t x, int64_t) { return values[x % 5]; };
    auto scene = ts::makeSyntheticScene({{120, 90, 0, 0}}, {slideio::DataType::DT_Byte}, pixel);
    const auto run = [&](int64_t cut, const char* direction) {
        return ts::runEager(scene,
                            specOf(OperationCatalog::instance().create(kName, classesBag(3, cut)
                                                                                  .setString("direction", direction)
                                                                                  .setDouble("histogramMinimum", 50.0)
                                                                                  .setDouble("histogramMaximum", 150.0)
                                                                                  .setInt("binCount", 10))),
                            64, 4);
    };
    const ts::Image lowAbove = run(1, "Above");
    const ts::Image lowBelow = run(1, "Below");
    const ts::Image highAbove = run(2, "Above");
    const ts::Image highBelow = run(2, "Below");
    for (int64_t x = 0; x < 5; ++x) {
        EXPECT_EQ(lowAbove.at(0, x, 7), x >= 2 ? 255.0 : 0.0) << x;
        EXPECT_EQ(lowBelow.at(0, x, 7), x <= 1 ? 255.0 : 0.0) << x;
        EXPECT_EQ(highAbove.at(0, x, 7), x >= 3 ? 255.0 : 0.0) << x;
        EXPECT_EQ(highBelow.at(0, x, 7), x <= 2 ? 255.0 : 0.0) << x;
    }
}

TEST(ThresholdMultiOtsu, NothingCountedIsBackground) {
    auto scene = ts::makeSyntheticScene({{90, 70, 0, 0}}, {slideio::DataType::DT_Float32},
                                        [](int, int64_t, int64_t) { return std::numeric_limits<double>::quiet_NaN(); });
    const OperationPtr op = OperationCatalog::instance().create(
        kName, classesBag(3, 2).setDouble("histogramMinimum", 0.0).setDouble("histogramMaximum", 1.0));
    const ts::Image out = ts::runEager(scene, specOf(op), 64, 2);
    EXPECT_TRUE(std::all_of(out.planes[0].begin(), out.planes[0].end(), [](uint8_t v) { return v == 0; }));
}

TEST(ThresholdMultiOtsu, ConstantImage) {
    auto scene = ts::makeSyntheticScene({{150, 110, 0, 0}}, {slideio::DataType::DT_Byte},
                                        [](int, int64_t, int64_t) { return 100.0; });
    for (int32_t classes = 2; classes <= 5; ++classes) {
        for (int32_t cut = 1; cut < classes; ++cut) {
            const ts::Image above =
                ts::runEager(scene, specOf(makeMultiOtsuThreshold(classes, cut, ThresholdDirection::Above)), 64, 4);
            const ts::Image below =
                ts::runEager(scene, specOf(makeMultiOtsuThreshold(classes, cut, ThresholdDirection::Below)), 64, 4);
            EXPECT_TRUE(std::all_of(above.planes[0].begin(), above.planes[0].end(), [](uint8_t v) { return v == 0; }))
                << classes << "/" << cut;
            EXPECT_TRUE(
                std::all_of(below.planes[0].begin(), below.planes[0].end(), [](uint8_t v) { return v == 255; }))
                << classes << "/" << cut;
        }
    }
}
