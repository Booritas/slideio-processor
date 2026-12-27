// Requirements: UR-PIX-11, UR-ALG-6
//
// Rescale.AccumulatedStateIsDeclared is in test_working_set_pixel.cpp, whose
// executable meters operator new.
#include <slideio/processor/algorithm/pixel/colour.hpp>
#include <slideio/processor/core/data_type.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/raster_mask.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>

#include <algorithm/detail/sample_codec.hpp>
#include <algorithm/support/harness.hpp>
#include <pipeline/detail/parameters_json.hpp>
#include <pipeline/test_support/synthetic_scene.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

using namespace slideio::processor;
namespace ts = slideio::processor::testing_support;
constexpr auto DT_Byte = slideio::DataType::DT_Byte;
constexpr auto DT_Float32 = slideio::DataType::DT_Float32;
constexpr auto DT_Float64 = slideio::DataType::DT_Float64;
constexpr auto DT_Int16 = slideio::DataType::DT_Int16;
constexpr auto DT_UInt16 = slideio::DataType::DT_UInt16;

namespace {

constexpr const char* kName = "pixel.rescale";
constexpr int64_t kWidth = 150;
constexpr int64_t kHeight = 110;
constexpr double kInf = std::numeric_limits<double>::infinity();
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

OperationPtr create(const OperationParameters& p) { return OperationCatalog::instance().create(kName, p); }

// The error of creating the operation; "" when it is created.
std::string rejection(const OperationParameters& p) {
    try {
        create(p);
    } catch (const InvalidArgumentError& e) {
        return e.what();
    }
    return "";
}

void expectContains(const std::string& text, const std::string& part) {
    EXPECT_NE(text.find(part), std::string::npos) << "\"" << text << "\" lacks \"" << part << "\"";
}

OperationParameters modeBag(const char* mode) { return OperationParameters().setString("mode", mode); }

OperationParameters fixedBag(double low, double high) {
    return modeBag("Fixed").setDouble("inputLow", low).setDouble("inputHigh", high);
}

// Three planes of different ranges, in whole numbers a Byte holds.
double scenePixel(int channel, int64_t x, int64_t y) {
    return static_cast<double>(10 * (channel + 1) + (x * 7 + y * 13) % (50 + 60 * channel));
}

ts::Image run(const OperationParameters& p, const std::vector<slideio::DataType>& types,
              const ts::PixelFunction& pixel, int32_t tileSize, int32_t workers = 4) {
    PipelineSpec spec;
    spec.then(create(p));
    return ts::runEager(ts::makeSyntheticScene({{kWidth, kHeight, 0, 0}}, types, pixel), spec, tileSize, workers);
}

// The cause of the failure of a run; "" when it succeeds.
std::string runError(const OperationParameters& p, slideio::DataType type, const ts::PixelFunction& pixel) {
    try {
        run(p, {type}, pixel, 64);
    } catch (const TileError& e) {
        return e.cause();
    } catch (const ProcessorError& e) {
        return e.what();
    }
    return "";
}

// The map in double: [low, high] onto [outputLow, outputHigh], clipped.
double mapped(double x, double low, double high, double outputLow = 0.0, double outputHigh = 1.0) {
    const double y = outputLow + (x - low) / (high - low) * (outputHigh - outputLow);
    return std::min(std::max(y, outputLow), outputHigh);
}

// Expects @p actual within one Float32 unit in the last place of @p expected everywhere.
template <typename Expected>
void expectFloatPlane(const ts::Image& actual, int32_t plane, Expected expected) {
    ASSERT_EQ(actual.types[static_cast<size_t>(plane)], DataType::Float32);
    int64_t mismatches = 0;
    for (int64_t y = 0; y < kHeight; ++y) {
        for (int64_t x = 0; x < kWidth; ++x) {
            const auto e = static_cast<float>(expected(x, y));
            const auto a = static_cast<float>(actual.at(plane, x, y));
            if (!(a >= std::nextafter(e, -HUGE_VALF) && a <= std::nextafter(e, HUGE_VALF))) {
                ++mismatches;
            }
        }
    }
    EXPECT_EQ(mismatches, 0) << "plane " << plane;
}

// The lower edge of the percentile's bin of a 256-bin histogram of a plane of
// Byte values: the smallest value whose cumulative count reaches
// ceil(percentile * count / 100), at least 1. Whole percentiles only.
double percentileOf(int channel, int64_t percentile) {
    std::vector<int64_t> histogram(256, 0);
    for (int64_t y = 0; y < kHeight; ++y) {
        for (int64_t x = 0; x < kWidth; ++x) {
            ++histogram[static_cast<size_t>(scenePixel(channel, x, y))];
        }
    }
    const int64_t target = std::max<int64_t>(1, (percentile * kWidth * kHeight + 99) / 100);
    int64_t cumulative = 0;
    size_t bin = 0;
    while ((cumulative += histogram[bin]) < target) {
        ++bin;
    }
    return static_cast<double>(bin);
}

} // namespace

TEST(Rescale, MinMaxMapsAPlaneOntoTheOutputRange) {
    // The types the backend runs a scene of, wide enough for these samples.
    for (const slideio::DataType type :
         {DT_Byte, DT_UInt16, DT_Int16, slideio::DataType::DT_Int32, DT_Float32, DT_Float64}) {
        const ts::Image whole = run(OperationParameters(), {type, type, type}, scenePixel, 256, 1);
        for (int32_t c = 0; c < 3; ++c) {
            SCOPED_TRACE("channel " + std::to_string(c));
            // The range of (x * 7 + y * 13) % n is all of [0, n) on this scene.
            const double low = 10.0 * (c + 1);
            const double high = low + 49.0 + 60.0 * c;
            expectFloatPlane(whole, c, [&](int64_t x, int64_t y) { return mapped(scenePixel(c, x, y), low, high); });
        }
        for (const int32_t tile : {64, 37}) {
            EXPECT_TRUE(run(OperationParameters(), {type, type, type}, scenePixel, tile).planes == whole.planes)
                << "tile " << tile;
        }
    }

    // An integral output, rounded half away from zero, at two tile sizes; the
    // planes keep their own types.
    OperationParameters same;
    same.setString("outputType", "Same").setDouble("outputLow", 0.0).setDouble("outputHigh", 255.0);
    const ts::Image out = run(same, {DT_Byte, DT_UInt16}, scenePixel, 64);
    ASSERT_EQ(out.types, (std::vector<DataType>{DataType::Byte, DataType::UInt16}));
    int64_t mismatches = 0;
    for (int64_t y = 0; y < kHeight; ++y) {
        for (int64_t x = 0; x < kWidth; ++x) {
            mismatches += out.at(0, x, y) != std::round(mapped(scenePixel(0, x, y), 10.0, 59.0, 0.0, 255.0));
            mismatches += out.at(1, x, y) != std::round(mapped(scenePixel(1, x, y), 20.0, 129.0, 0.0, 255.0));
        }
    }
    EXPECT_EQ(mismatches, 0);
    EXPECT_TRUE(run(same, {DT_Byte, DT_UInt16}, scenePixel, 41).planes == out.planes);
}

TEST(Rescale, MinMaxSkipsNonFiniteSamples) {
    const auto withNaN = [](int c, int64_t x, int64_t y) { return x == 3 ? kNaN : scenePixel(c, x, y); };
    const ts::Image out = run(OperationParameters(), {DT_Float32}, withNaN, 64);
    EXPECT_TRUE(std::isnan(out.at(0, 3, 5)));
    EXPECT_EQ(out.at(0, 4, 5), static_cast<float>(mapped(scenePixel(0, 4, 5), 10.0, 59.0)));

    // A stray infinity leaves the range finite; it maps to an infinity, clipped
    // to the end of the output range when clip is on.
    const auto withInfinity = [](int c, int64_t x, int64_t y) {
        return x == 3 ? -kInf : x == 5 ? kInf : scenePixel(c, x, y);
    };
    const ts::Image clipped = run(OperationParameters(), {DT_Float32}, withInfinity, 64);
    const ts::Image open = run(OperationParameters().setBool("clip", false), {DT_Float32}, withInfinity, 64);
    EXPECT_EQ(clipped.at(0, 3, 5), 0.0);
    EXPECT_EQ(clipped.at(0, 5, 5), 1.0);
    EXPECT_EQ(open.at(0, 3, 5), -kInf);
    EXPECT_EQ(open.at(0, 5, 5), kInf);
    for (const ts::Image* image : {&clipped, &open}) {
        EXPECT_EQ(image->at(0, 4, 5), static_cast<float>(mapped(scenePixel(0, 4, 5), 10.0, 59.0)));
    }

    // A range wider than a double's still maps onto [0, 1].
    const auto wide = [](int, int64_t x, int64_t) { return x % 3 == 0 ? -1.7e308 : x % 3 == 1 ? 0.0 : 1.7e308; };
    const ts::Image spread = run(OperationParameters(), {DT_Float64}, wide, 64);
    EXPECT_EQ(spread.at(0, 0, 0), 0.0);
    EXPECT_EQ(spread.at(0, 1, 0), 0.5);
    EXPECT_EQ(spread.at(0, 2, 0), 1.0);
}

TEST(Rescale, RestrictionLimitsTheRange) {
    // The range is taken over the admitted pixels: x below 40 holds 0..39 only.
    const auto ramp = [](int, int64_t x, int64_t) { return static_cast<double>(x); };
    const Point64 ring[] = {{0, 0}, {40, 0}, {40, kHeight}, {0, kHeight}};
    Polygon polygon;
    polygon.addRing(ring, 4, false);
    RasterMask mask(Rect64{0, 0, kWidth, kHeight}, 0, 1.0);
    rasteriseInto(mask, polygon);
    double high = 0.0;
    for (int64_t x = 0; x < kWidth; ++x) {
        if (mask.test(Point64{x, 50})) {
            high = static_cast<double>(x);
        }
    }
    ASSERT_LT(high, 45.0);
    PipelineSpec spec;
    spec.then(create(OperationParameters())).restrictToPolygon(polygon);
    const ts::Image out =
        ts::runEager(ts::makeSyntheticScene({{kWidth, kHeight, 0, 0}}, {DT_Byte}, ramp), spec, 32, 4);
    EXPECT_EQ(out.at(0, 20, 50), static_cast<float>(20.0 / high));
}

TEST(Rescale, PercentileUsesTheBinLowerEdge) {
    for (const int32_t tile : {64, 37}) {
        const ts::Image out = run(modeBag("Percentile").setDouble("lowPercentile", 5.0).setDouble("highPercentile", 90.0),
                                  {DT_Byte, DT_Byte}, scenePixel, tile);
        for (int32_t c = 0; c < 2; ++c) {
            const double low = percentileOf(c, 5);
            const double high = percentileOf(c, 90);
            ASSERT_GT(low, 10.0 * (c + 1));
            ASSERT_LT(low, high);
            expectFloatPlane(out, c, [&](int64_t x, int64_t y) { return mapped(scenePixel(c, x, y), low, high); });
        }
    }

    // A signed type's bins start at its minimum.
    const auto negative = [](int, int64_t x, int64_t) { return static_cast<double>(x % 101 - 50); };
    const ts::Image whole =
        run(modeBag("Percentile").setDouble("lowPercentile", 0.0).setDouble("highPercentile", 100.0), {DT_Int16},
            negative, 64);
    expectFloatPlane(whole, 0, [&](int64_t x, int64_t y) { return mapped(negative(0, x, y), -50.0, 50.0); });

    // Over a given range the edge is the bin's, not the sample's: 0.3 and 2.7 of
    // [0, 4] in 4 bins fall in the bins starting at 0 and 2.
    const auto two = [](int, int64_t x, int64_t) { return x % 2 == 0 ? 0.3 : 2.7; };
    const ts::Image ranged = run(modeBag("Percentile")
                                     .setDouble("histogramMinimum", 0.0)
                                     .setDouble("histogramMaximum", 4.0)
                                     .setInt("binCount", 4)
                                     .setBool("clip", false),
                                 {DT_Float64}, two, 64);
    EXPECT_EQ(ranged.at(0, 0, 0), static_cast<float>(0.3 / 2.0));
    EXPECT_EQ(ranged.at(0, 1, 0), static_cast<float>(2.7 / 2.0));
}

// The input type is known only on the first tile of the pass, which refuses it.
TEST(Rescale, FloatInputNeedsTheHistogramRangeForPercentile) {
    const std::string error = runError(modeBag("Percentile"), DT_Float32, scenePixel);
    expectContains(error, "pixel.rescale: ");
    expectContains(error, "histogramMinimum");
    expectContains(error, "Float32");
    EXPECT_EQ(runError(modeBag("Percentile").setDouble("histogramMinimum", 0.0).setDouble("histogramMaximum", 255.0),
                       DT_Float32, scenePixel),
              "");
    EXPECT_EQ(runError(OperationParameters(), DT_Float32, scenePixel), ""); // MinMax takes any type
}

TEST(Rescale, FixedNeedsNoPass) {
    EXPECT_TRUE(create(OperationParameters())->needsGlobalContext());
    EXPECT_TRUE(create(modeBag("Percentile"))->needsGlobalContext());
    const OperationPtr fixed = create(fixedBag(20.0, 40.0));
    EXPECT_FALSE(fixed->needsGlobalContext());
    EXPECT_EQ(fixed->arity(), ChannelArity::PerChannel);
    EXPECT_TRUE(fixed->halo().isEmpty());

    const ts::Image out = run(fixedBag(20.0, 40.0), {DT_Byte, DT_Byte}, scenePixel, 64);
    for (int32_t c = 0; c < 2; ++c) {
        expectFloatPlane(out, c, [&](int64_t x, int64_t y) { return mapped(scenePixel(c, x, y), 20.0, 40.0); });
    }
}

TEST(Rescale, ConstantPlaneMapsToOutputLow) {
    const auto constant = [](int, int64_t, int64_t) { return 7.0; };
    for (OperationParameters p : {OperationParameters(), modeBag("Percentile"), fixedBag(7.0, 7.0)}) {
        for (const char* clip : {"on", "off"}) {
            p.setDouble("outputLow", 0.25).setDouble("outputHigh", 0.75).setBool("clip", std::string(clip) == "on");
            const ts::Image out = run(p, {DT_Byte}, constant, 64);
            expectFloatPlane(out, 0, [](int64_t, int64_t) { return 0.25; });
        }
    }
    // Neither is a plane with nothing to take a range from divided by zero.
    const auto nothing = [](int, int64_t, int64_t) { return kNaN; };
    const ts::Image out = run(OperationParameters().setDouble("outputLow", 0.5), {DT_Float32}, nothing, 64);
    expectFloatPlane(out, 0, [](int64_t, int64_t) { return 0.5; });
}

TEST(Rescale, ClipOffLetsValuesExceedTheRange) {
    const auto ramp = [](int, int64_t x, int64_t) { return static_cast<double>(x); };
    const OperationParameters p = fixedBag(50.0, 100.0);
    const ts::Image clipped = run(p, {DT_Byte}, ramp, 64);
    const ts::Image open = run(OperationParameters(p).setBool("clip", false), {DT_Byte}, ramp, 64);
    EXPECT_EQ(clipped.at(0, 0, 0), 0.0);
    EXPECT_EQ(clipped.at(0, 75, 0), 0.5);
    EXPECT_EQ(clipped.at(0, 149, 0), 1.0);
    EXPECT_EQ(open.at(0, 0, 0), -1.0);
    EXPECT_EQ(open.at(0, 75, 0), 0.5);
    EXPECT_EQ(open.at(0, 125, 0), 1.5);

    // An integral output saturates, and rounds half away from zero.
    OperationParameters same(p);
    same.setBool("clip", false).setString("outputType", "Same").setDouble("outputHigh", 200.0);
    const ts::Image bytes = run(same, {DT_Byte}, ramp, 64);
    EXPECT_EQ(bytes.at(0, 0, 0), 0.0);     // -200
    EXPECT_EQ(bytes.at(0, 149, 0), 255.0); // 396
    same.setDouble("outputLow", 0.5).setDouble("outputHigh", 50.5);
    EXPECT_EQ(run(same, {DT_Byte}, ramp, 64).at(0, 52, 0), 3.0); // 2.5

    // An output range given downwards inverts the plane, clipped to the same ends.
    const ts::Image inverted =
        run(OperationParameters(p).setDouble("outputLow", 1.0).setDouble("outputHigh", 0.0), {DT_Byte}, ramp, 64);
    EXPECT_EQ(inverted.at(0, 0, 0), 1.0);
    EXPECT_EQ(inverted.at(0, 75, 0), 0.5);
    EXPECT_EQ(inverted.at(0, 149, 0), 0.0);
}

TEST(Rescale, RefusesBadParametersAndKeepsGivenOnes) {
    const std::string alone = rejection(modeBag("Fixed"));
    expectContains(alone, "pixel.rescale: ");
    expectContains(alone, "'inputLow'");
    expectContains(rejection(modeBag("Fixed").setDouble("inputLow", 0.0)), "'inputHigh'");
    expectContains(rejection(modeBag("Fixed").setDouble("inputHigh", 0.0)), "'inputLow'");
    expectContains(rejection(fixedBag(2.0, 1.0)), "'inputLow'");
    expectContains(rejection(fixedBag(-1.7e308, 1.7e308)), "span");
    expectContains(rejection(OperationParameters().setDouble("outputLow", -1.7e308).setDouble("outputHigh", 1.7e308)),
                   "span");
    expectContains(rejection(OperationParameters().setDouble("lowPercentile", -1.0)), "'lowPercentile'");
    expectContains(rejection(OperationParameters().setDouble("highPercentile", 101.0)), "'highPercentile'");
    expectContains(rejection(OperationParameters().setDouble("lowPercentile", 99.0)), "'lowPercentile'");
    expectContains(rejection(modeBag("Percentile").setDouble("histogramMinimum", 0.0)), "'histogramMaximum'");
    expectContains(
        rejection(modeBag("Percentile").setDouble("histogramMinimum", 1.0).setDouble("histogramMaximum", 1.0)),
        "'histogramMinimum'");

    // The parameters replay as the same operation, optional ones only when given.
    EXPECT_EQ(create(OperationParameters())->parameters().count(), 7);
    const OperationPtr given =
        create(fixedBag(1.0, 2.0).setDouble("histogramMinimum", 0.0).setDouble("histogramMaximum", 1.0));
    EXPECT_EQ(given->parameters().count(), 12);
    EXPECT_TRUE(detail::parametersEqual(create(given->parameters())->parameters(), given->parameters()));
}

TEST(Rescale, CombineRefusesAnotherKind) {
    const OperationPtr rescale = create(OperationParameters());
    const OperationPtr otsu = OperationCatalog::instance().create("pixel.threshold_otsu", OperationParameters());
    EXPECT_THROW(rescale->combine(*otsu), InvalidArgumentError);
}

// Every sample type, Float16 included, to every output type: the double
// reference, stored as pixel.convert_type's codec stores a rounded double.
TEST(Rescale, EveryTypeMatchesTheDoubleReference) {
    const std::vector<double> values = {0.0, 1.0, 13.0, 50.0, 77.0, 100.0, 127.0};
    const auto count = static_cast<int64_t>(values.size());
    const auto encode = [count](DataType type, const std::vector<double>& samples) {
        std::vector<uint8_t> bytes(samples.size() * static_cast<size_t>(dataTypeSizeBytes(type)));
        for (int64_t i = 0; i < count; ++i) {
            const double v = samples[static_cast<size_t>(i)];
            bool overflowed = false;
            detail::writeSample(bytes.data(), i, type,
                                detail::Sample{detail::Sample::Kind::Float, 0, 0, dataTypeIsFloat(type) ? v : std::round(v)},
                                RoundingMode::Nearest, OverflowMode::Saturate, overflowed);
        }
        return bytes;
    };
    std::vector<double> expected;
    for (const double v : values) {
        expected.push_back(mapped(v, 10.0, 110.0, -3.0, 90.0));
    }
    for (int32_t t = 0; t < 11; ++t) {
        const auto type = static_cast<DataType>(t);
        for (const char* outputType : {"Same", "Float32", "Float64"}) {
            SCOPED_TRACE(std::string(dataTypeName(type)) + " to " + outputType);
            const OperationPtr op = create(
                fixedBag(10.0, 110.0).setDouble("outputLow", -3.0).setDouble("outputHigh", 90.0).setString("outputType", outputType));
            const ts::Image out = ts::applyDirectRaw(*op, {type}, {0}, count, 1, {encode(type, values)});
            EXPECT_EQ(out.types[0], op->outputType(type));
            EXPECT_EQ(out.planes[0], encode(op->outputType(type), expected));
        }
    }
}

// The planes of a tile are told apart by source channel, so a pass over two of
// one channel is refused; Fixed has no pass and takes them.
TEST(Rescale, PassRefusesRepeatedSourceChannels) {
    // Grey to HSV gives its three planes the grey plane's channel.
    const auto runHsv = [](const OperationParameters& p) {
        PipelineSpec spec;
        spec.then(makeColourConvert(ColourSpace::Grey, ColourSpace::Hsv)).then(create(p));
        ts::runEager(ts::makeSyntheticScene({{kWidth, kHeight, 0, 0}}, {DT_Byte}, scenePixel), spec, 64, 2);
    };
    try {
        runHsv(OperationParameters());
        FAIL() << "a pass over a repeated source channel succeeded";
    } catch (const TileError& e) {
        expectContains(e.cause(), "pixel.rescale: ");
        expectContains(e.cause(), "distinct");
    }
    EXPECT_NO_THROW(runHsv(fixedBag(0.0, 255.0)));
}
