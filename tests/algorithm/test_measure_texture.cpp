// Requirements: UR-SEG-19, UR-SEG-14, UR-ALG-6, UR-QA-2
#include <slideio/processor/algorithm/measure/measure_texture.hpp>
#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/parameter_descriptor.hpp>
#include <slideio/processor/pipeline/pipeline.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>

#include <algorithm/support/harness.hpp>
#include <pipeline/test_support/synthetic_scene.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace slideio::processor;
namespace ts = slideio::processor::testing_support;

namespace {

constexpr const char* kName = "measure.texture";
constexpr const char* kAllFeatures = "Haralick,LocalBinaryPatterns,Entropy,LocalStdDev";
constexpr const char* kTwoFeatures = "Entropy,LocalStdDev";
constexpr int64_t kWidth = 96;
constexpr int64_t kHeight = 80;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kInfinity = std::numeric_limits<double>::infinity();
const LayerId kLayer(5);

using Value = std::function<int64_t(int64_t x, int64_t y)>;
using Sample = std::function<double(int channel, int64_t x, int64_t y)>;
// (packed anchor, measurement name) to value.
using Assertions = std::map<std::pair<int64_t, std::string>, double>;

int64_t packed(int64_t x, int64_t y) { return (y << 31) | x; }

// Keeps every measurement asserted and the unit of each name; one asserted
// twice, on another layer or in two units fails the test.
class RecordingAnnotationSink : public AnnotationSink {
public:
    void assertLabel(ObjectId, LabelId) override { ADD_FAILURE() << "a label was asserted"; }
    void assertMeasurement(ObjectId object, const char* name, double value, MeasurementUnit unit) override {
        std::lock_guard<std::mutex> lock(mutex_);
        EXPECT_EQ(object.layer(), kLayer);
        EXPECT_EQ(units.emplace(name, unit).first->second, unit) << name;
        EXPECT_TRUE(values.emplace(std::make_pair(object.anchorPacked(), std::string(name)), value).second)
            << name << " asserted twice on " << object.anchorPacked();
    }
    void flush() override {}
    int64_t assertedCount() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return static_cast<int64_t>(values.size());
    }

    Assertions values;
    std::map<std::string, MeasurementUnit> units;

private:
    mutable std::mutex mutex_;
};

std::shared_ptr<slideio::Scene> sceneOf(const Sample& sample, int channels = 1,
                                        slideio::DataType type = slideio::DataType::DT_Float32) {
    return ts::makeSyntheticScene({{kWidth, kHeight, 0, 0}},
                                  std::vector<slideio::DataType>(static_cast<size_t>(channels), type), sample);
}

// One object, the width x height rectangle with its top-left pixel at (left, top).
Value rectangle(int64_t left, int64_t top, int64_t width, int64_t height) {
    return [=](int64_t x, int64_t y) {
        const bool inside = x >= left && x < left + width && y >= top && y < top + height;
        return inside ? packed(left, top) : int64_t{-1};
    };
}

MeasureTextureParameters selecting(const char* features) {
    return MeasureTextureParameters().objects("cells").features(features).maximumObjectSizePx(24);
}

struct Measured {
    Assertions values;
    std::map<std::string, MeasurementUnit> units;
    int64_t truncated = 0;
};

// One run with @p raster bound as "cells" with kLayer.
Measured measure(const std::shared_ptr<slideio::Scene>& scene, const MeasureTextureParameters& parameters,
                 const Value& raster, int32_t tileSize = 64) {
    PipelineSpec spec;
    spec.operation(kName, makeMeasureTexture(parameters)->parameters());
    const Configuration config =
        ConfigurationBuilder().tileSize(tileSize, tileSize).tileSizeFromSlide(false).workerCount(4).build();
    ts::AnchorSource objects(raster);
    RecordingAnnotationSink sink;
    Pipeline pipeline(scene, config, spec);
    pipeline.auxiliaryRaster("cells", &objects, kLayer).annotationSink(&sink);
    pipeline.run(nullptr, CancellationToken());
    return Measured{std::move(sink.values), std::move(sink.units), pipeline.truncatedObjectCount()};
}

constexpr const char* kHaralickStatistics[] = {
    "angularSecondMoment", "contrast",            "correlation",        "variance",   "inverseDifferenceMoment",
    "sumAverage",          "sumVariance",         "sumEntropy",         "entropy",    "differenceVariance",
    "differenceEntropy",   "informationMeasure1", "informationMeasure2"};

std::string haralickName(const std::string& statistic, int distance = 1, int plane = 0) {
    return "texture." + std::to_string(plane) + ".haralick." + std::to_string(distance) + "." + statistic;
}

// The figures asserted on the object @p anchor, by name.
std::map<std::string, double> figuresOf(const Measured& measured, int64_t anchor) {
    std::map<std::string, double> figures;
    for (const auto& entry : measured.values) {
        if (entry.first.first == anchor) {
            figures.emplace(entry.first.second, entry.second);
        }
    }
    return figures;
}

// The same names, and values within 1e-12.
void expectSameFigures(const std::map<std::string, double>& got, const std::map<std::string, double>& want) {
    EXPECT_EQ(got.size(), want.size());
    for (const auto& figure : want) {
        const auto found = got.find(figure.first);
        if (found == got.end()) {
            ADD_FAILURE() << figure.first << " is missing";
            continue;
        }
        EXPECT_NEAR(found->second, figure.second, 1e-12) << figure.first;
    }
}

double checkerboard(int, int64_t x, int64_t y) { return static_cast<double>((x + y) % 2); }

// The message of the InvalidArgumentError @p call throws; empty for none.
std::string refusal(const std::function<void()>& call) {
    try {
        call();
    } catch (const InvalidArgumentError& e) {
        return e.what();
    }
    return std::string();
}

} // namespace

TEST(MeasureTexture, RefusalsAtCreation) {
    const auto refused = [](const MeasureTextureParameters& parameters) {
        return refusal([&] { makeMeasureTexture(parameters); });
    };
    const auto valid = [] { return selecting(kAllFeatures); };
    const auto message = [](const char* key, const std::string& problem) {
        return std::string("measure.texture: parameter '") + key + "' " + problem;
    };
    ASSERT_EQ(refused(valid()), "");
    EXPECT_EQ(refused(MeasureTextureParameters()), message("objects", "must not be empty"));
    EXPECT_EQ(refused(valid().features("")), message("features", "must not be empty"));
    EXPECT_EQ(refused(valid().features("Haralick,Texture")), message("features", "names an unknown feature 'Texture'"));
    EXPECT_EQ(refused(valid().features("Entropy, LocalStdDev")),
              message("features", "names an unknown feature ' LocalStdDev'"));
    EXPECT_EQ(refused(valid().features("Entropy,")), message("features", "names an unknown feature ''"));
    EXPECT_EQ(refused(valid().features("Entropy,Entropy")), message("features", "repeats 'Entropy'"));
    for (const int32_t levels : {1, 65}) {
        EXPECT_EQ(refused(valid().levels(levels)), message("levels", "must be between 2 and 64")) << levels;
    }
    for (const int32_t side : {1, 4, 33}) {
        EXPECT_EQ(refused(valid().windowPx(side)), message("windowPx", "must be odd and between 3 and 31")) << side;
    }
    for (const char* list : {"", "a", "0", "65", "2,1", "1,1", "1,", "1, 2", "1.5", "1,2,3,4,5,6,7,8,9"}) {
        EXPECT_EQ(refused(valid().distancesPx(list)),
                  message("distancesPx", "must list one to eight increasing integers between 1 and 64"))
            << list;
    }
    EXPECT_EQ(refused(valid().distancesPx("1,2,3,4,5,6,7,64")), "");
    EXPECT_EQ(refused(valid().range(1.0, 1.0)), message("rangeMax", "must be above rangeMin"));
    EXPECT_EQ(refused(valid().range(kNaN, 1.0)), message("rangeMin", "must be finite"));
    EXPECT_EQ(refused(valid().range(0.0, kInfinity)), message("rangeMax", "must be finite"));
    for (const int32_t size : {0, 4097}) {
        EXPECT_EQ(refused(valid().maximumObjectSizePx(size)),
                  message("maximumObjectSizePx", "must be between 1 and 4096"))
            << size;
    }

    // Through the catalog: half a range, and values beyond 32 bits.
    const auto refusedBag = [](const std::function<void(OperationParameters&)>& set) {
        OperationParameters bag;
        bag.setString("objects", "cells");
        set(bag);
        return refusal([&] { OperationCatalog::instance().create(kName, bag); });
    };
    for (const char* key : {"rangeMin", "rangeMax"}) {
        EXPECT_EQ(refusedBag([&](OperationParameters& bag) { bag.setDouble(key, 1.0); }),
                  message(key, "is set alone; rangeMin and rangeMax are set together"));
    }
    EXPECT_EQ(refusedBag([](OperationParameters& bag) { bag.setInt("levels", (int64_t{1} << 32) + 8); }),
              message("levels", "must be between 2 and 64"));
    EXPECT_EQ(refusedBag([](OperationParameters& bag) { bag.setInt("windowPx", (int64_t{1} << 32) + 5); }),
              message("windowPx", "must be odd and between 3 and 31"));
    EXPECT_EQ(refusedBag([](OperationParameters& bag) { bag.setInt("maximumObjectSizePx", int64_t{1} << 32); }),
              message("maximumObjectSizePx", "must be between 1 and 4096"));
}

TEST(MeasureTexture, TheCatalogDescribesTheOperation) {
    const OperationCatalog& catalog = OperationCatalog::instance();
    // Name and declared default, null for none.
    const std::vector<std::pair<std::string, std::string>> want = {
        {"objects", "null"},
        {"features", std::string("\"") + kAllFeatures + "\""},
        {"levels", "8"},
        {"rangeMin", "null"},
        {"rangeMax", "null"},
        {"distancesPx", "\"1\""},
        {"windowPx", "5"},
        {"maximumObjectSizePx", "256"},
        {"prefix", "\"\""}};
    std::vector<std::pair<std::string, std::string>> got;
    for (int32_t i = 0; i < catalog.parameterCount(kName); ++i) {
        const ParameterDescriptor& parameter = catalog.parameterAt(kName, i);
        got.emplace_back(parameter.name(), parameter.hasDefault() ? parameter.defaultJson() : "null");
        EXPECT_EQ(parameter.isRequired(), i == 0) << parameter.name();
    }
    EXPECT_EQ(got, want);
    EXPECT_GT(catalog.describe(kName, nullptr, 0), 0);

    const Halo halo = catalog.halo(kName);
    EXPECT_EQ(halo.left, 257);
    EXPECT_EQ(halo.top, 257);
    EXPECT_EQ(halo.right, 257);
    EXPECT_EQ(halo.bottom, 257);

    const OperationPtr created = catalog.create(kName, OperationParameters()
                                                           .setString("objects", "o")
                                                           .setString("features", kAllFeatures)
                                                           .setInt("levels", 8)
                                                           .setString("distancesPx", "1")
                                                           .setInt("windowPx", 5)
                                                           .setInt("maximumObjectSizePx", 256)
                                                           .setString("prefix", ""));
    ASSERT_NE(created, nullptr);
    EXPECT_FALSE(created->producesObjects());
}

TEST(MeasureTexture, AUniformObjectHasZeroEntropyAndZeroLocalStdDev) {
    const int64_t anchor = packed(10, 12);
    // 3.5 is exact in binary, 0.1 is rounded.
    for (const double value : {3.5, 0.1}) {
        const Measured got = measure(sceneOf([value](int, int64_t, int64_t) { return value; }),
                                     selecting(kTwoFeatures), rectangle(10, 12, 9, 9));
        EXPECT_EQ(got.values,
                  (Assertions{{{anchor, "texture.0.entropy"}, 0.0}, {{anchor, "texture.0.localStdDev"}, 0.0}}))
            << value;
        EXPECT_EQ(got.units, (std::map<std::string, MeasurementUnit>{
                                 {"texture.0.entropy", MeasurementUnit::Dimensionless},
                                 {"texture.0.localStdDev", MeasurementUnit::Intensity}}));
        EXPECT_EQ(got.truncated, 0);
    }
}

TEST(MeasureTexture, ACheckerboardHasOneBitOfEntropy) {
    const Measured got = measure(sceneOf([](int, int64_t x, int64_t y) { return static_cast<double>((x + y) % 2); }),
                                 selecting("Entropy").levels(8), rectangle(20, 30, 16, 15));
    ASSERT_EQ(got.values.size(), 1u);
    EXPECT_NEAR(got.values.at({packed(20, 30), "texture.0.entropy"}), 1.0, 1e-12);
}

TEST(MeasureTexture, LocalStdDevOfAColumnGradient) {
    const auto scene = sceneOf([](int, int64_t x, int64_t) { return static_cast<double>(x); });
    const Value object = rectangle(20, 30, 7, 7);
    const Measured got = measure(scene, selecting("LocalStdDev").windowPx(5), object);
    ASSERT_EQ(got.values.size(), 1u);
    EXPECT_NEAR(got.values.at({packed(20, 30), "texture.0.localStdDev"}), std::sqrt(2.0), 1e-12);
    // No window of nine fits.
    EXPECT_TRUE(measure(scene, selecting("LocalStdDev").windowPx(9), object).values.empty());
}

// The bright rows leave the running sums again before the flat windows are
// reached. Every sum here is exact in a double, so this checks the sliding, not
// its rounding: LocalStdDevOfASmallGradientOnALargeOffset does that.
TEST(MeasureTexture, LocalStdDevOfAFlatWindowAfterBrightRows) {
    constexpr double kBright = 1e7;
    const auto valueOfRow = [](int64_t row) { return row < 3 ? kBright : 1.0; };
    const auto scene = sceneOf([&](int, int64_t, int64_t y) { return valueOfRow(y - 30); });
    // Each window by two passes; those of one centre row are alike.
    double sumOfDeviations = 0.0;
    for (int64_t centre = 1; centre <= 7; ++centre) {
        double mean = 0.0;
        for (int64_t row = centre - 1; row <= centre + 1; ++row) {
            mean += valueOfRow(row) / 3.0;
        }
        double variance = 0.0;
        for (int64_t row = centre - 1; row <= centre + 1; ++row) {
            variance += (valueOfRow(row) - mean) * (valueOfRow(row) - mean) / 3.0;
        }
        sumOfDeviations += std::sqrt(variance);
    }
    const Measured got = measure(scene, selecting("LocalStdDev").windowPx(3), rectangle(20, 30, 9, 9));
    ASSERT_EQ(got.values.size(), 1u);
    // The bound of the reference tests: 1e-7 * (object max - min) absolute,
    // beside 1e-9 relative.
    EXPECT_NEAR(got.values.at({packed(20, 30), "texture.0.localStdDev"}), sumOfDeviations / 7.0, 1e-7 * kBright);
}

// The squares of the samples as they are, near 1e18, would round away the
// deviation; those of their distances from the object's mean do not.
TEST(MeasureTexture, LocalStdDevOfASmallGradientOnALargeOffset) {
    const auto scene = sceneOf([](int, int64_t x, int64_t) { return 1e9 + 0.1 * static_cast<double>(x - 20); }, 1,
                               slideio::DataType::DT_Float64);
    const Measured got = measure(scene, selecting("LocalStdDev").windowPx(3), rectangle(20, 30, 9, 9));
    ASSERT_EQ(got.values.size(), 1u);
    EXPECT_NEAR(got.values.at({packed(20, 30), "texture.0.localStdDev"}), 0.1 * std::sqrt(2.0 / 3.0), 1e-7 * 0.8);
}

// Three samples, each of a finite square, whose squares overflow the sum of the
// first column, which no window that fits holds. Sliding that column out leaves
// NaN for the windows right of it, which is no deviation of 0: the figure is
// left out.
TEST(MeasureTexture, AnOverflownColumnSumLeavesTheFigureOut) {
    const Value tabbed = [](int64_t x, int64_t y) {
        const bool tab = x == 20 && y >= 30 && y < 33;
        return tab || rectangle(21, 33, 8, 9)(x, y) != -1 ? packed(20, 30) : int64_t{-1};
    };
    const auto scene = sceneOf([](int, int64_t x, int64_t y) { return y < 33 ? 1e154 : static_cast<double>(x); }, 1,
                               slideio::DataType::DT_Float64);
    const Measured got = measure(scene, selecting(kTwoFeatures).windowPx(3), tabbed);
    EXPECT_EQ(got.values.size(), 1u);
    EXPECT_EQ(got.values.count({packed(20, 30), "texture.0.entropy"}), 1u);
}

TEST(MeasureTexture, PrefixAndPlaneIndexNameTheFigures) {
    const auto scene =
        sceneOf([](int channel, int64_t x, int64_t y) { return static_cast<double>((x * 3 + y + channel) % 7); }, 2);
    const auto namesOf = [&](const char* prefix) {
        std::vector<std::string> names;
        for (const auto& entry :
             measure(scene, selecting(kTwoFeatures).prefix(prefix), rectangle(8, 8, 9, 9)).values) {
            names.push_back(entry.first.second);
        }
        return names;
    };
    const std::vector<std::string> prefixed{"chromatin.texture.0.entropy", "chromatin.texture.0.localStdDev",
                                            "chromatin.texture.1.entropy", "chromatin.texture.1.localStdDev"};
    EXPECT_EQ(namesOf("chromatin."), prefixed);
    EXPECT_EQ(namesOf("chromatin"), prefixed);
    EXPECT_EQ(namesOf(""), (std::vector<std::string>{"texture.0.entropy", "texture.0.localStdDev",
                                                     "texture.1.entropy", "texture.1.localStdDev"}));
}

TEST(MeasureTexture, TheRangeOverrideChangesTheLevels) {
    const auto scene = sceneOf([](int, int64_t x, int64_t) { return 10.0 * static_cast<double>(x - 20); });
    const Value object = rectangle(20, 30, 9, 9);
    const std::pair<int64_t, std::string> entropy{packed(20, 30), "texture.0.entropy"};
    // Seven levels of one column and the top one of two.
    EXPECT_NEAR(measure(scene, selecting("Entropy"), object).values.at(entropy),
                7.0 / 9.0 * std::log2(9.0) + 2.0 / 9.0 * std::log2(9.0 / 2.0), 1e-12);
    EXPECT_EQ(measure(scene, selecting("Entropy").range(0.0, 800.0), object).values.at(entropy), 0.0);
    // Samples outside the range fall into its end levels: four columns up to 30, five from 40.
    EXPECT_NEAR(measure(scene, selecting("Entropy").range(30.0, 40.0), object).values.at(entropy),
                4.0 / 9.0 * std::log2(9.0 / 4.0) + 5.0 / 9.0 * std::log2(9.0 / 5.0), 1e-12);
}

// A right triangle whose anchor row is one pixel wide, each later row reaching
// one pixel further left: its box is wider than what its first rows show.
TEST(MeasureTexture, TheBoxWidensBelowTheAnchorRow) {
    constexpr int64_t kLeft = 27;
    constexpr int64_t kTop = 28;
    const Value triangle = [](int64_t x, int64_t y) {
        const int64_t r = y - kTop;
        const bool inside = r >= 0 && r <= 8 && x - kLeft >= 8 - r && x - kLeft <= 8;
        return inside ? packed(kLeft + 8, kTop) : int64_t{-1};
    };
    const auto scene = sceneOf([](int, int64_t x, int64_t) { return static_cast<double>(x - kLeft); });
    // Column x holds x + 1 pixels; the top level takes the last two columns.
    double entropy = 0.0;
    for (const double pixels : {1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0 + 9.0}) {
        entropy -= pixels / 45.0 * std::log2(pixels / 45.0);
    }
    for (const int32_t tileSize : {16, 64}) {
        const Measured got = measure(scene, selecting(kTwoFeatures).windowPx(3), triangle, tileSize);
        ASSERT_EQ(got.values.size(), 2u) << "tile " << tileSize;
        EXPECT_NEAR(got.values.at({packed(kLeft + 8, kTop), "texture.0.entropy"}), entropy, 1e-12);
        // Every window that fits holds three columns.
        EXPECT_NEAR(got.values.at({packed(kLeft + 8, kTop), "texture.0.localStdDev"}), std::sqrt(2.0 / 3.0), 1e-12);
    }
}

// An infinite sample is in the end level, and only a window that holds it has
// no deviation: one in a pixel no window reaches leaves the figure as it is.
TEST(MeasureTexture, AnInfiniteSampleSpoilsOnlyItsWindows) {
    const auto sceneWithInfinityAt = [](int64_t atX, int64_t atY) {
        return sceneOf([=](int, int64_t x, int64_t y) {
            return x == atX && y == atY ? kInfinity : static_cast<double>(x - 20);
        });
    };
    // A 9 x 9 square with one more pixel at the right end of its first row.
    const Value tabbed = [](int64_t x, int64_t y) {
        return y == 30 && x == 29 ? packed(20, 30) : rectangle(20, 30, 9, 9)(x, y);
    };
    const std::pair<int64_t, std::string> deviation{packed(20, 30), "texture.0.localStdDev"};
    const Measured tab = measure(sceneWithInfinityAt(29, 30), selecting(kTwoFeatures).windowPx(3), tabbed);
    ASSERT_EQ(tab.values.size(), 2u);
    EXPECT_NEAR(tab.values.at(deviation), std::sqrt(2.0 / 3.0), 1e-12);

    const Measured inside = measure(sceneWithInfinityAt(24, 34), selecting(kTwoFeatures).windowPx(3), tabbed);
    EXPECT_EQ(inside.values.size(), 1u);
    EXPECT_EQ(inside.values.count(deviation), 0u);
}

TEST(MeasureTexture, ACheckerboardAveragesTheFourDirections) {
    const Measured got = measure(sceneOf(checkerboard), selecting("Haralick").levels(8).distancesPx("1"),
                                 rectangle(20, 30, 16, 15));
    std::map<std::string, MeasurementUnit> units;
    for (const char* statistic : kHaralickStatistics) {
        units.emplace(haralickName(statistic), MeasurementUnit::Dimensionless);
    }
    EXPECT_EQ(got.units, units);
    const std::map<std::string, double> figures = figuresOf(got, packed(20, 30));
    ASSERT_EQ(figures.size(), 13u);
    // Every axial pair is of the levels 0 and 7, every diagonal pair of one level.
    EXPECT_NEAR(figures.at(haralickName("contrast")), 24.5, 1e-12);
    EXPECT_NEAR(figures.at(haralickName("correlation")), 0.0, 1e-12);
    EXPECT_NEAR(figures.at(haralickName("angularSecondMoment")), 0.5, 1e-12);
    EXPECT_NEAR(figures.at(haralickName("entropy")), 1.0, 1e-12);
    EXPECT_NEAR(figures.at(haralickName("inverseDifferenceMoment")), (1.0 / 50.0 + 1.0 / 50.0 + 1.0 + 1.0) / 4.0,
                1e-12);
    EXPECT_NEAR(figures.at(haralickName("sumAverage")), 7.0, 1e-12);
}

TEST(MeasureTexture, AUniformObjectLeavesTheUndefinedStatisticsOut) {
    const Measured got =
        measure(sceneOf([](int, int64_t, int64_t) { return 2.0; }), selecting("Haralick"), rectangle(10, 12, 9, 9));
    const std::map<std::string, double> figures = figuresOf(got, packed(10, 12));
    ASSERT_EQ(figures.size(), 11u);
    EXPECT_EQ(figures.count(haralickName("correlation")), 0u);
    EXPECT_EQ(figures.count(haralickName("informationMeasure1")), 0u);
    EXPECT_EQ(figures.at(haralickName("angularSecondMoment")), 1.0);
    EXPECT_EQ(figures.at(haralickName("contrast")), 0.0);
    EXPECT_EQ(figures.at(haralickName("inverseDifferenceMoment")), 1.0);
    EXPECT_EQ(figures.at(haralickName("entropy")), 0.0);
    EXPECT_EQ(figures.at(haralickName("informationMeasure2")), 0.0);
}

// A T: a bar of level 0 over a stem of level 7. The horizontal pairs are all of
// level 0, where the correlation is undefined; the vertical ones are one (0, 7)
// and five (7, 7); each diagonal has one pair, (0, 7).
TEST(MeasureTexture, EachStatisticAveragesTheDirectionsWhereItIsFinite) {
    const Value tee = [](int64_t x, int64_t y) {
        const bool bar = y == 20 && x >= 20 && x <= 28;
        const bool stem = x == 24 && y >= 21 && y <= 26;
        return bar || stem ? packed(20, 20) : int64_t{-1};
    };
    const auto scene = sceneOf([](int, int64_t, int64_t y) { return y == 20 ? 0.0 : 1.0; });
    const std::map<std::string, double> figures =
        figuresOf(measure(scene, selecting("Haralick").levels(8), tee), packed(20, 20));
    ASSERT_EQ(figures.size(), 13u);
    EXPECT_NEAR(figures.at(haralickName("contrast")), 637.0 / 24.0, 1e-12);
    EXPECT_NEAR(figures.at(haralickName("correlation")), -23.0 / 33.0, 1e-12);
}

TEST(MeasureTexture, TwoDistancesRecordTwoNameSets) {
    // Discs of radius 6 on a grid of 20; the anchor is the one pixel of the top row.
    const Value discs = [](int64_t x, int64_t y) {
        const int64_t centreX = x / 20 * 20 + 10;
        const int64_t centreY = y / 20 * 20 + 10;
        const int64_t dx = x - centreX;
        const int64_t dy = y - centreY;
        const bool inside = centreX < 80 && dx * dx + dy * dy <= 36;
        return inside ? packed(centreX, centreY - 6) : int64_t{-1};
    };
    const auto scene = sceneOf(
        [](int channel, int64_t x, int64_t y) { return static_cast<double>((x * 37 + y * 101 + channel * 13) % 251); },
        2);
    std::set<std::string> want;
    for (const int plane : {0, 1}) {
        for (const int distance : {1, 3}) {
            for (const char* statistic : kHaralickStatistics) {
                want.insert(haralickName(statistic, distance, plane));
            }
        }
    }
    const Measured got = measure(scene, selecting("Haralick").distancesPx("1,3"), discs);
    std::map<int64_t, std::set<std::string>> names;
    for (const auto& entry : got.values) {
        names[entry.first.first].insert(entry.first.second);
    }
    EXPECT_EQ(names.size(), 16u);
    for (const auto& object : names) {
        EXPECT_EQ(object.second, want) << object.first;
    }
}

// Two pixels wide, so at distance 2 only the vertical direction has pairs.
TEST(MeasureTexture, APairThatLeavesTheObjectIsNotCounted) {
    const auto scene = sceneOf([](int, int64_t, int64_t y) { return static_cast<double>(y); });
    const Value object = rectangle(20, 30, 2, 10);
    const auto levelOfRow = [](int64_t row) { return std::min<int64_t>(row * 8 / 9, 7); };
    double contrast = 0.0;
    double inverseDifferenceMoment = 0.0;
    int pairs = 0;
    for (int64_t x = 0; x < 2; ++x) {
        for (int64_t row = 0; row + 2 < 10; ++row) {
            const auto difference = static_cast<double>(levelOfRow(row + 2) - levelOfRow(row));
            contrast += difference * difference;
            inverseDifferenceMoment += 1.0 / (1.0 + difference * difference);
            ++pairs;
        }
    }
    ASSERT_EQ(pairs, 16);
    const std::map<std::string, double> figures =
        figuresOf(measure(scene, selecting("Haralick").levels(8).distancesPx("2"), object), packed(20, 30));
    ASSERT_EQ(figures.size(), 13u);
    EXPECT_NEAR(figures.at(haralickName("contrast", 2)), contrast / pairs, 1e-12);
    EXPECT_NEAR(figures.at(haralickName("inverseDifferenceMoment", 2)), inverseDifferenceMoment / pairs, 1e-12);

    // Farther than the object is tall.
    EXPECT_TRUE(measure(scene, selecting("Haralick").distancesPx("12"), object).values.empty());
}

TEST(MeasureTexture, PerObjectQuantisationIsContrastInvariant) {
    // B, right of A, holds half of A's samples.
    const Value objects = [](int64_t x, int64_t y) {
        return std::max(rectangle(10, 30, 9, 9)(x, y), rectangle(40, 30, 9, 9)(x, y));
    };
    const auto scene = sceneOf([](int, int64_t x, int64_t y) {
        const bool inB = x >= 40;
        const int64_t column = x - (inB ? 40 : 10);
        const auto sample = static_cast<double>((column * 37 + (y - 30) * 101) % 251);
        return inB ? sample / 2.0 : sample;
    });
    const Measured own = measure(scene, selecting("Haralick"), objects);
    const std::map<std::string, double> ofA = figuresOf(own, packed(10, 30));
    ASSERT_EQ(ofA.size(), 13u);
    expectSameFigures(figuresOf(own, packed(40, 30)), ofA);

    const Measured fixed = measure(scene, selecting("Haralick").range(0.0, 255.0), objects);
    const std::string contrast = haralickName("contrast");
    ASSERT_EQ(fixed.values.size(), 26u);
    EXPECT_GT(std::abs(fixed.values.at({packed(10, 30), contrast}) - fixed.values.at({packed(40, 30), contrast})), 0.1);
}

TEST(MeasureTexture, TheRangeClipsSamplesOutsideIt) {
    const auto scene = sceneOf(checkerboard);
    const Value object = rectangle(20, 30, 16, 15);
    const std::map<std::string, double> own =
        figuresOf(measure(scene, selecting("Haralick"), object), packed(20, 30));
    ASSERT_EQ(own.size(), 13u);
    expectSameFigures(figuresOf(measure(scene, selecting("Haralick").range(0.25, 0.75), object), packed(20, 30)), own);
}
