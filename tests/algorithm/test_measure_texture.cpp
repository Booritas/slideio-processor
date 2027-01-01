// Requirements: UR-SEG-19, UR-SEG-14, UR-ALG-6, UR-QA-2
#include <slideio/processor/algorithm/measure/measure_texture.hpp>
#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/parameter_descriptor.hpp>
#include <slideio/processor/pipeline/pipeline.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>

#include <algorithm/support/harness.hpp>
#include <core/fake_object_source.hpp>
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
constexpr int64_t kWidth = 200;
constexpr int64_t kHeight = 160;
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

PipelineSpec measuring(const MeasureTextureParameters& parameters) {
    PipelineSpec spec;
    spec.operation(kName, makeMeasureTexture(parameters)->parameters());
    return spec;
}

// One run with @p objects bound as "cells" with kLayer.
Measured measure(const std::shared_ptr<slideio::Scene>& scene, const PipelineSpec& spec, int32_t tileSize,
                 TileRasterSource& objects, int32_t workers = 4) {
    const Configuration config =
        ConfigurationBuilder().tileSize(tileSize, tileSize).tileSizeFromSlide(false).workerCount(workers).build();
    RecordingAnnotationSink sink;
    Pipeline pipeline(scene, config, spec);
    pipeline.auxiliaryRaster("cells", &objects, kLayer).annotationSink(&sink);
    pipeline.run(nullptr, CancellationToken());
    return Measured{std::move(sink.values), std::move(sink.units), pipeline.truncatedObjectCount()};
}

Measured measure(const std::shared_ptr<slideio::Scene>& scene, const MeasureTextureParameters& parameters,
                 const Value& raster, int32_t tileSize = 64) {
    ts::AnchorSource objects(raster);
    return measure(scene, measuring(parameters), tileSize, objects);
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

// The sample of column x is x, so its level is floor(x * levels / span), which
// integers give exactly. At span 22 each column but the last two has a level of
// its own, and dividing before multiplying puts column 15 into level 14.
TEST(MeasureTexture, ABoundarySampleFallsInItsLevel) {
    constexpr int kLevels = 22;
    const auto scene = sceneOf([](int, int64_t x, int64_t) { return static_cast<double>(x - 20); });
    for (const int span : {8, 22}) {
        SCOPED_TRACE("span " + std::to_string(span));
        const int columns = span + 1;
        std::vector<int> columnsOfLevel(static_cast<size_t>(kLevels), 0);
        for (int x = 0; x < columns; ++x) {
            ++columnsOfLevel[static_cast<size_t>(std::min(x * kLevels / span, kLevels - 1))];
        }
        double want = 0.0;
        for (const int count : columnsOfLevel) {
            const double share = static_cast<double>(count) / columns;
            want -= count > 0 ? share * std::log2(share) : 0.0;
        }
        const Measured got =
            measure(scene, selecting("Entropy").levels(kLevels), rectangle(20, 30, columns, 9));
        EXPECT_NEAR(got.values.at({packed(20, 30), "texture.0.entropy"}), want, 1e-12);
    }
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
    EXPECT_NEAR(figures.at(haralickName("variance")), 12.25, 1e-9);
    // The sum of the levels is 7 axially, and 0 or 14 diagonally.
    EXPECT_NEAR(figures.at(haralickName("sumVariance")), (0.0 + 0.0 + 49.0 + 49.0) / 4.0, 1e-9);
    EXPECT_NEAR(figures.at(haralickName("sumEntropy")), 0.5, 1e-9);
    EXPECT_NEAR(figures.at(haralickName("differenceVariance")), 0.0, 1e-9);
    EXPECT_NEAR(figures.at(haralickName("differenceEntropy")), 0.0, 1e-9);
    // One level of a pair tells the other: HX = 1, HXY1 = HXY2 = 2 bits.
    EXPECT_NEAR(figures.at(haralickName("informationMeasure1")), -1.0, 1e-9);
    EXPECT_NEAR(figures.at(haralickName("informationMeasure2")), std::sqrt(1.0 - std::exp(-2.0)), 1e-9);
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
        const bool inside = centreX < 80 && centreY < 80 && dx * dx + dy * dy <= 36;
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

namespace {

std::string lbpName(int bin, int plane = 0) {
    return "texture." + std::to_string(plane) + ".lbp." + std::to_string(bin);
}

// The ten fractions, those of @p nonZero by bin and the others 0.
std::map<std::string, double> lbpFigures(const std::map<int, double>& nonZero) {
    std::map<std::string, double> figures;
    for (int bin = 0; bin < 10; ++bin) {
        const auto found = nonZero.find(bin);
        figures.emplace(lbpName(bin), found == nonZero.end() ? 0.0 : found->second);
    }
    return figures;
}

double texture(int channel, int64_t x, int64_t y) {
    return static_cast<double>((x * 37 + y * 101 + channel * 53) % 251) * 0.37 - 20.0;
}

struct Disc {
    int64_t cx;
    int64_t cy;
    int64_t r;
    // The disc's first pixel, the anchor a segmenter stores it by.
    int64_t anchor() const { return packed(cx, cy - r); }
    bool holds(int64_t x, int64_t y) const { return (x - cx) * (x - cx) + (y - cy) * (y - cy) <= r * r; }
};

// Discs across the seams of small tiles, one cut by the level's left side, one
// by its lower right corner.
const std::vector<Disc>& discs() {
    static const std::vector<Disc> all{{30, 30, 12}, {64, 64, 15}, {100, 37, 9},
                                       {5, 100, 14}, {150, 90, 15}, {194, 150, 13}};
    return all;
}

Value discRaster() {
    return [](int64_t x, int64_t y) {
        for (const Disc& disc : discs()) {
            if (disc.holds(x, y)) {
                return disc.anchor();
            }
        }
        return int64_t{-1};
    };
}

// A diagonal stripe in a 30 x 30 square. Unlike a disc it is not symmetric
// under x -> -x, so its pairs along the two diagonals differ in number too.
constexpr int64_t kStripeLeft = 70;
constexpr int64_t kStripeTop = 105;
constexpr int64_t kStripeAnchor = (kStripeTop << 31) | kStripeLeft;

Value discsAndStripe() {
    return [inDiscs = discRaster()](int64_t x, int64_t y) {
        const int64_t column = x - kStripeLeft;
        const int64_t row = y - kStripeTop;
        const bool inSquare = column >= 0 && column < 30 && row >= 0 && row < 30;
        return inSquare && column - row >= 0 && column - row < 8 ? kStripeAnchor : inDiscs(x, y);
    };
}

// Disc 1 has NaN in every third column, disc 2 in all its pixels of plane 1.
double textureWithNaN(int channel, int64_t x, int64_t y) {
    if ((discs()[1].holds(x, y) && x % 3 == 0) || (channel == 1 && discs()[2].holds(x, y))) {
        return kNaN;
    }
    return texture(channel, x, y);
}

// The reference: every figure by its definition, over the set of the object's
// pixels, sharing no code with the operation.

using Pixels = std::map<std::pair<int64_t, int64_t>, double>; // (x, y) to sample, without NaN
using Matrix = std::vector<std::vector<double>>;

struct Expected {
    double value;
    double tolerance;
};
using ExpectedFigures = std::map<std::pair<int64_t, std::string>, Expected>;

Expected within1e9(double value) { return {value, std::max(1e-9 * std::abs(value), 1e-12)}; }

double bitsOf(const std::vector<double>& distribution) {
    double bits = 0.0;
    for (const double p : distribution) {
        bits -= p > 0.0 ? p * std::log2(p) : 0.0;
    }
    return bits;
}

// The level of each pixel, between the smallest and the largest sample.
std::map<std::pair<int64_t, int64_t>, size_t> referenceLevels(const Pixels& pixels, int levels) {
    double lo = kInfinity;
    double hi = -kInfinity;
    for (const auto& pixel : pixels) {
        lo = std::min(lo, pixel.second);
        hi = std::max(hi, pixel.second);
    }
    std::map<std::pair<int64_t, int64_t>, size_t> out;
    for (const auto& pixel : pixels) {
        const double level = hi == lo ? 0.0 : std::floor((pixel.second - lo) * levels / (hi - lo));
        out[pixel.first] = static_cast<size_t>(std::min(level, levels - 1.0));
    }
    return out;
}

// The thirteen statistics of a normalised matrix; NaN where undefined.
std::map<std::string, double> referenceStatistics(const Matrix& p) {
    const size_t n = p.size();
    std::vector<double> cells;
    std::vector<double> margin(n, 0.0);
    std::vector<double> sum(2 * n - 1, 0.0);
    std::vector<double> difference(n, 0.0);
    std::map<std::string, double> f;
    double mean = 0.0;
    double product = 0.0;
    for (size_t i = 0; i < n; ++i) {
        for (size_t j = 0; j < n; ++j) {
            const auto a = static_cast<double>(i);
            const auto b = static_cast<double>(j);
            cells.push_back(p[i][j]);
            margin[i] += p[i][j];
            sum[i + j] += p[i][j];
            difference[std::max(i, j) - std::min(i, j)] += p[i][j];
            mean += a * p[i][j];
            product += a * b * p[i][j];
            f["angularSecondMoment"] += p[i][j] * p[i][j];
            f["contrast"] += (a - b) * (a - b) * p[i][j];
            f["inverseDifferenceMoment"] += p[i][j] / (1.0 + (a - b) * (a - b));
            f["sumAverage"] += (a + b) * p[i][j];
        }
    }
    double meanDifference = 0.0;
    for (size_t k = 0; k < n; ++k) {
        meanDifference += static_cast<double>(k) * difference[k];
    }
    double hxy1 = 0.0;
    double hxy2 = 0.0;
    for (size_t i = 0; i < n; ++i) {
        for (size_t j = 0; j < n; ++j) {
            const auto a = static_cast<double>(i);
            const auto b = static_cast<double>(j);
            f["variance"] += std::pow(a - mean, 2) * p[i][j];
            f["sumVariance"] += std::pow(a + b - f["sumAverage"], 2) * p[i][j];
            f["differenceVariance"] += std::pow(std::abs(a - b) - meanDifference, 2) * p[i][j];
            if (margin[i] > 0.0 && margin[j] > 0.0) {
                hxy1 -= p[i][j] * std::log2(margin[i] * margin[j]);
                hxy2 -= margin[i] * margin[j] * std::log2(margin[i] * margin[j]);
            }
        }
    }
    f["sumEntropy"] = bitsOf(sum);
    f["entropy"] = bitsOf(cells);
    f["differenceEntropy"] = bitsOf(difference);
    const double hx = bitsOf(margin);
    f["correlation"] = f["variance"] > 0.0 ? (product - mean * mean) / f["variance"] : kNaN;
    f["informationMeasure1"] = hx > 0.0 ? (f["entropy"] - hxy1) / hx : kNaN;
    f["informationMeasure2"] = std::sqrt(1.0 - std::exp(-2.0 * std::max(0.0, hxy2 - f["entropy"])));
    return f;
}

// Each statistic's mean over the four directions where it is finite.
std::map<std::string, double> referenceHaralick(const Pixels& pixels, int levels, int64_t distance) {
    const auto levelOf = referenceLevels(pixels, levels);
    const std::pair<int64_t, int64_t> offsets[] = {
        {distance, 0}, {distance, distance}, {0, distance}, {-distance, distance}};
    std::map<std::string, std::vector<double>> finite;
    for (const auto& offset : offsets) {
        const auto n = static_cast<size_t>(levels);
        Matrix counts(n, std::vector<double>(n, 0.0));
        double entries = 0.0;
        for (const auto& pixel : levelOf) {
            const auto other = levelOf.find({pixel.first.first + offset.first, pixel.first.second + offset.second});
            if (other != levelOf.end()) {
                counts[pixel.second][other->second] += 1.0;
                counts[other->second][pixel.second] += 1.0;
                entries += 2.0;
            }
        }
        if (entries == 0.0) {
            continue;
        }
        for (std::vector<double>& row : counts) {
            for (double& cell : row) {
                cell /= entries;
            }
        }
        for (const auto& statistic : referenceStatistics(counts)) {
            if (std::isfinite(statistic.second)) {
                finite[statistic.first].push_back(statistic.second);
            }
        }
    }
    std::map<std::string, double> means;
    for (const auto& statistic : finite) {
        double total = 0.0;
        for (const double value : statistic.second) {
            total += value;
        }
        means[statistic.first] = total / static_cast<double>(statistic.second.size());
    }
    return means;
}

// The ten fractions; empty when no pixel has its eight neighbours.
std::vector<double> referenceLbp(const Pixels& pixels) {
    // Once around the centre, clockwise from the upper left.
    const std::pair<int64_t, int64_t> circle[] = {{-1, -1}, {0, -1}, {1, -1}, {1, 0},
                                                  {1, 1},   {0, 1},  {-1, 1}, {-1, 0}};
    std::vector<double> bins(10, 0.0);
    double counted = 0.0;
    for (const auto& pixel : pixels) {
        std::vector<bool> atLeast;
        for (const auto& step : circle) {
            const auto other = pixels.find({pixel.first.first + step.first, pixel.first.second + step.second});
            if (other != pixels.end()) {
                atLeast.push_back(other->second >= pixel.second);
            }
        }
        if (atLeast.size() != 8) {
            continue;
        }
        size_t ones = 0;
        int changes = 0;
        for (size_t i = 0; i < 8; ++i) {
            ones += atLeast[i] ? 1 : 0;
            changes += atLeast[i] != atLeast[(i + 1) % 8] ? 1 : 0;
        }
        bins[changes <= 2 ? ones : 9] += 1.0;
        counted += 1.0;
    }
    if (counted == 0.0) {
        return {};
    }
    for (double& bin : bins) {
        bin /= counted;
    }
    return bins;
}

// The deviation of each window that fits, by two passes.
std::vector<double> referenceDeviations(const Pixels& pixels, int64_t side) {
    std::vector<double> deviations;
    for (const auto& pixel : pixels) {
        std::vector<double> window;
        for (int64_t dy = -(side / 2); dy <= side / 2; ++dy) {
            for (int64_t dx = -(side / 2); dx <= side / 2; ++dx) {
                const auto other = pixels.find({pixel.first.first + dx, pixel.first.second + dy});
                if (other != pixels.end()) {
                    window.push_back(other->second);
                }
            }
        }
        const auto count = static_cast<double>(window.size());
        if (count != static_cast<double>(side * side)) {
            continue;
        }
        double mean = 0.0;
        for (const double v : window) {
            mean += v / count;
        }
        double variance = 0.0;
        for (const double v : window) {
            variance += (v - mean) * (v - mean) / count;
        }
        deviations.push_back(std::sqrt(variance));
    }
    return deviations;
}

// Every figure of every object of @p raster, over the whole level.
ExpectedFigures reference(const Value& raster, const Sample& sample, int channels, int levels,
                          const std::vector<int>& distances, int windowPx) {
    ExpectedFigures out;
    for (int c = 0; c < channels; ++c) {
        std::map<int64_t, Pixels> objects;
        for (int64_t y = 0; y < kHeight; ++y) {
            for (int64_t x = 0; x < kWidth; ++x) {
                // As a Float32 scene holds it; a UInt8 or UInt16 one holds integers, which this keeps.
                const auto v = static_cast<double>(static_cast<float>(sample(c, x, y)));
                if (raster(x, y) != -1 && !std::isnan(v)) {
                    objects[raster(x, y)][{x, y}] = v;
                }
            }
        }
        const std::string stem = "texture." + std::to_string(c);
        for (const auto& object : objects) {
            const int64_t anchor = object.first;
            const Pixels& pixels = object.second;
            for (const int distance : distances) {
                for (const auto& statistic : referenceHaralick(pixels, levels, distance)) {
                    // Near 0 the root turns a rounding of 1e-16 into 1e-8.
                    out[{anchor, haralickName(statistic.first, distance, c)}] =
                        statistic.first == "informationMeasure2" ? Expected{statistic.second, 1e-7}
                                                                 : within1e9(statistic.second);
                }
            }
            const std::vector<double> bins = referenceLbp(pixels);
            for (size_t bin = 0; bin < bins.size(); ++bin) {
                out[{anchor, lbpName(static_cast<int>(bin), c)}] = within1e9(bins[bin]);
            }

            std::vector<double> histogram(static_cast<size_t>(levels), 0.0);
            for (const auto& level : referenceLevels(pixels, levels)) {
                histogram[level.second] += 1.0 / static_cast<double>(pixels.size());
            }
            out[{anchor, stem + ".entropy"}] = within1e9(bitsOf(histogram));

            const std::vector<double> deviations = referenceDeviations(pixels, windowPx);
            if (!deviations.empty()) {
                double lowest = kInfinity;
                double highest = -kInfinity;
                for (const auto& pixel : pixels) {
                    lowest = std::min(lowest, pixel.second);
                    highest = std::max(highest, pixel.second);
                }
                double total = 0.0;
                for (const double deviation : deviations) {
                    total += deviation;
                }
                // The running sums round in proportion to the object's span.
                out[{anchor, stem + ".localStdDev"}] =
                    Expected{total / static_cast<double>(deviations.size()), 1e-7 * (highest - lowest)};
            }
        }
    }
    return out;
}

void expectMatches(const Assertions& got, const ExpectedFigures& want) {
    for (const auto& figure : want) {
        const auto found = got.find(figure.first);
        if (found == got.end()) {
            ADD_FAILURE() << figure.first.second << " of " << figure.first.first << " is missing";
            continue;
        }
        EXPECT_NEAR(found->second, figure.second.value, figure.second.tolerance)
            << figure.first.second << " of " << figure.first.first;
    }
    for (const auto& figure : got) {
        EXPECT_EQ(want.count(figure.first), 1u) << figure.first.second << " of " << figure.first.first
                                                << " is not in the reference";
    }
}

using Names = std::map<int64_t, std::set<std::string>>; // by object

Names namesByObject(const Assertions& values) {
    Names names;
    for (const auto& entry : values) {
        names[entry.first.first].insert(entry.first.second);
    }
    return names;
}

// Adds the names of one object in one plane at the distances 1 and 3; without
// @p neighbourhoods those that need a pixel's eight neighbours are left out.
void addNames(std::set<std::string>& names, int plane, bool neighbourhoods) {
    for (const int distance : {1, 3}) {
        for (const char* statistic : kHaralickStatistics) {
            names.insert(haralickName(statistic, distance, plane));
        }
    }
    names.insert("texture." + std::to_string(plane) + ".entropy");
    if (neighbourhoods) {
        names.insert("texture." + std::to_string(plane) + ".localStdDev");
        for (int bin = 0; bin < 10; ++bin) {
            names.insert(lbpName(bin, plane));
        }
    }
}

MeasureTextureParameters everything() {
    return selecting(kAllFeatures).levels(8).distancesPx("1,3").windowPx(3).maximumObjectSizePx(32);
}

// A stored object of one ring.
ObjectRecord stored(const std::vector<Point64>& ring) {
    Polygon polygon;
    polygon.addRing(ring.data(), static_cast<int64_t>(ring.size()), false);
    ObjectRecord record;
    record.setLayer(kLayer);
    record.setGeometry(polygon);
    return record;
}

// Expects @p object, whose anchor is its right-hand apex, to be measured alike
// at tiles 64 and 256 of analysis level @p level with objects of @p size.
void expectMeasuredAtBothTileSizes(const ObjectRecord& object, int32_t level, int32_t size) {
    SCOPED_TRACE("level " + std::to_string(level));
    const auto scene = ts::makeSyntheticScene({{kWidth, kHeight, 0, 0}, {kWidth / 2, kHeight / 2, 0, 0}},
                                              {slideio::DataType::DT_Float32}, texture);
    FakeObjectSource source({object});
    const TileRasterSourcePtr objects = makeLayerRasterSource(source, kLayer, LayerRasterContent::ObjectAnchor);
    PipelineSpec spec = measuring(selecting("Entropy").maximumObjectSizePx(size));
    spec.analysisLevel(level);
    // One worker: the fake source is not thread-safe.
    const Measured whole = measure(scene, spec, 256, *objects, 1);
    const Measured tiled = measure(scene, spec, 64, *objects, 1);
    ASSERT_EQ(whole.values.size(), 1u);
    EXPECT_EQ(whole.values.count({object.id().anchorPacked(), "texture.0.entropy"}), 1u);
    EXPECT_EQ(tiled.values, whole.values);
    EXPECT_EQ(whole.truncated, 0);
    EXPECT_EQ(tiled.truncated, 0);
}

// An anchor raster of two planes.
class TwoPlaneSource : public ts::AnchorSource {
public:
    using ts::AnchorSource::AnchorSource;
    int32_t planeCount() const override { return 2; }
};

} // namespace

// The columns 1, 2, 3, 5 and 6 see no smaller neighbour; column 4 sees its
// three left ones smaller.
TEST(MeasureTexture, AVerticalEdgeHasAKnownPatternHistogram) {
    const auto scene = sceneOf([](int, int64_t x, int64_t) { return x < 24 ? 0.0 : 1.0; });
    const Measured got = measure(scene, selecting("LocalBinaryPatterns"), rectangle(20, 30, 8, 8));
    expectSameFigures(figuresOf(got, packed(20, 30)), lbpFigures({{8, 30.0 / 36.0}, {5, 6.0 / 36.0}}));
}

TEST(MeasureTexture, AUniformObjectIsAllBinEight) {
    const Measured got = measure(sceneOf([](int, int64_t, int64_t) { return 2.0; }), selecting("LocalBinaryPatterns"),
                                 rectangle(20, 30, 9, 9));
    expectSameFigures(figuresOf(got, packed(20, 30)), lbpFigures({{8, 1.0}}));
}

// One 3 x 3 object for each of the 256 patterns around its centre. The samples
// of texture() give too few patterns to tell the order of the neighbours.
TEST(MeasureTexture, EveryPatternFallsInItsBin) {
    const Value objects = [](int64_t x, int64_t y) {
        const bool inside = x < 64 && y < 64 && x % 4 < 3 && y % 4 < 3;
        return inside ? packed(x / 4 * 4, y / 4 * 4) : int64_t{-1};
    };
    const Sample sample = [](int, int64_t x, int64_t y) {
        const int64_t pattern = y / 4 * 16 + x / 4;
        const int64_t place = y % 4 * 3 + x % 4; // in the object, 4 its centre
        if (place == 4) {
            return 1.0;
        }
        return static_cast<double>((pattern >> (place < 4 ? place : place - 1)) & 1);
    };
    const Assertions got = measure(sceneOf(sample), selecting("LocalBinaryPatterns"), objects).values;
    ExpectedFigures want;
    for (const auto& figure : reference(objects, sample, 1, 8, {1}, 3)) {
        if (figure.first.second.find(".lbp.") != std::string::npos) {
            want.insert(figure);
        }
    }
    ASSERT_EQ(want.size(), 2560u);
    expectMatches(got, want);

    // No set bit or all of them in one way, a run of 1 to 7 in eight rotations.
    std::map<std::string, double> patterns;
    for (const auto& figure : got) {
        patterns[figure.first.second] += figure.second;
    }
    std::map<int, double> counts{{0, 1.0}, {8, 1.0}, {9, 256.0 - 2.0 - 7.0 * 8.0}};
    for (int bin = 1; bin < 8; ++bin) {
        counts[bin] = 8.0;
    }
    expectSameFigures(patterns, lbpFigures(counts));
}

TEST(MeasureTexture, MatchesAPerObjectBruteForceReference) {
    const Measured got = measure(sceneOf(textureWithNaN, 3), everything(), discsAndStripe());
    EXPECT_EQ(got.truncated, 0);
    expectMatches(got.values, reference(discsAndStripe(), textureWithNaN, 3, 8, {1, 3}, 3));

    Names want;
    for (int plane = 0; plane < 3; ++plane) {
        addNames(want[kStripeAnchor], plane, true);
        for (size_t d = 0; d < discs().size(); ++d) {
            if (d == 2 && plane == 1) {
                continue; // all NaN
            }
            // Three columns in a row always hold a NaN one of disc 1.
            addNames(want[discs()[d].anchor()], plane, d != 1);
        }
    }
    EXPECT_EQ(namesByObject(got.values), want);
}

TEST(MeasureTexture, MatchesTheReferenceAtSixtyFourLevelsOnUInt16) {
    // Multipliers large enough to wrap within a window, so no object is a plain ramp.
    const Sample sample = [](int channel, int64_t x, int64_t y) {
        return static_cast<double>((x * 9473 + y * 25867 + channel * 13577) % 65536);
    };
    const MeasureTextureParameters parameters =
        selecting(kAllFeatures).levels(64).distancesPx("1,2,3,5,8").windowPx(5).maximumObjectSizePx(32);
    const Measured got = measure(sceneOf(sample, 2, slideio::DataType::DT_UInt16), parameters, discsAndStripe());
    EXPECT_EQ(got.truncated, 0);
    // No 5 x 5 window fits in the stripe, so it has no localStdDev in either plane.
    EXPECT_EQ(got.values.size(), (discs().size() + 1) * 2 * (5 * 13 + 10 + 2) - 2);
    expectMatches(got.values, reference(discsAndStripe(), sample, 2, 64, {1, 2, 3, 5, 8}, 5));
}

TEST(MeasureTexture, InvariantAtThreeTileSizes) {
    const auto scene = sceneOf(textureWithNaN, 3);
    const Measured whole = measure(scene, everything(), discsAndStripe(), 256);
    EXPECT_EQ(namesByObject(whole.values).size(), discs().size() + 1);
    EXPECT_EQ(whole.truncated, 0);
    for (const int32_t tileSize : {16, 37}) {
        const Measured tiled = measure(scene, everything(), discsAndStripe(), tileSize);
        EXPECT_EQ(tiled.values, whole.values) << "tile " << tileSize;
        EXPECT_EQ(tiled.truncated, 0) << "tile " << tileSize;
    }
}

TEST(MeasureTexture, IntegerPlanesStretchPerObject) {
    const Sample sample = [](int channel, int64_t x, int64_t y) {
        return static_cast<double>((x * 37 + y * 101 + channel * 53) % 251);
    };
    const Measured got = measure(sceneOf(sample, 2, slideio::DataType::DT_Byte), everything(), discRaster());
    EXPECT_EQ(got.values.size(), discs().size() * 2 * (2 * 13 + 10 + 2));
    expectMatches(got.values, reference(discRaster(), sample, 2, 8, {1, 3}, 3));
}

TEST(MeasureTexture, AOnePixelObjectRecordsEntropyOnly) {
    const Measured got = measure(sceneOf(texture), selecting(kAllFeatures), rectangle(20, 30, 1, 1));
    EXPECT_EQ(got.values, (Assertions{{{packed(20, 30), "texture.0.entropy"}, 0.0}}));
    EXPECT_EQ(got.truncated, 0);
}

// A 9 x 9 object with a NaN in its middle, which leaves 49 - 9 of the 49
// neighbourhoods and 3 x 3 windows.
TEST(MeasureTexture, NaNInANeighbourOrAWindowSkipsIt) {
    const auto figuresWith = [](const std::function<double(int64_t column)>& valueOfColumn) {
        const auto scene = sceneOf([&](int, int64_t x, int64_t y) {
            return x == 24 && y == 34 ? kNaN : valueOfColumn(x - 20);
        });
        return figuresOf(measure(scene, selecting(kAllFeatures).windowPx(3), rectangle(20, 30, 9, 9)),
                         packed(20, 30));
    };
    const auto lbpOf = [](const std::map<std::string, double>& figures) {
        std::map<std::string, double> bins;
        for (const auto& figure : figures) {
            if (figure.first.find(".lbp.") != std::string::npos) {
                bins.insert(figure);
            }
        }
        return bins;
    };
    // A gradient: every neighbourhood and every window alike.
    const std::map<std::string, double> gradient =
        figuresWith([](int64_t column) { return static_cast<double>(column); });
    expectSameFigures(lbpOf(gradient), lbpFigures({{5, 1.0}}));
    EXPECT_NEAR(gradient.at("texture.0.localStdDev"), std::sqrt(2.0 / 3.0), 1e-12);

    // An edge between the columns 5 and 6, which shows how many are counted.
    const std::map<std::string, double> edge = figuresWith([](int64_t column) { return column < 6 ? 0.0 : 1.0; });
    expectSameFigures(lbpOf(edge), lbpFigures({{5, 7.0 / 40.0}, {8, 33.0 / 40.0}}));
    // The windows over the edge: all seven centred on column 6, four on column 5.
    EXPECT_NEAR(edge.at("texture.0.localStdDev"), 11.0 * std::sqrt(2.0) / 3.0 / 40.0, 1e-12);
    // Pairs of the levels 0 and 7: 9 of 72 - 2 across, 8 of 64 - 2 on each diagonal.
    EXPECT_NEAR(edge.at(haralickName("contrast")), 49.0 * (9.0 / 70.0 + 2.0 * 8.0 / 62.0) / 4.0, 1e-12);
    EXPECT_NEAR(edge.at("texture.0.entropy"),
                -53.0 / 80.0 * std::log2(53.0 / 80.0) - 27.0 / 80.0 * std::log2(27.0 / 80.0), 1e-12);
}

TEST(MeasureTexture, FeaturesRestrictWhatIsRecorded) {
    const Value objects = [](int64_t x, int64_t y) {
        return std::max(rectangle(10, 30, 9, 9)(x, y), rectangle(40, 30, 9, 9)(x, y));
    };
    const Measured got = measure(sceneOf(texture, 2), selecting("LocalBinaryPatterns"), objects);
    std::set<std::string> names;
    std::map<std::string, MeasurementUnit> units;
    for (const int plane : {0, 1}) {
        for (int bin = 0; bin < 10; ++bin) {
            names.insert(lbpName(bin, plane));
            units.emplace(lbpName(bin, plane), MeasurementUnit::Dimensionless);
        }
    }
    EXPECT_EQ(namesByObject(got.values), (Names{{packed(10, 30), names}, {packed(40, 30), names}}));
    EXPECT_EQ(got.units, units);
}

TEST(MeasureTexture, ObjectLargerThanTheHaloIsSkippedAndCounted) {
    // 80 pixels wide with a halo of 17; and a small object beside it.
    const Value objects = [](int64_t x, int64_t y) {
        return std::max(rectangle(20, 40, 80, 10)(x, y), rectangle(120, 100, 10, 10)(x, y));
    };
    const MeasureTextureParameters parameters = selecting("Entropy").maximumObjectSizePx(16);
    const std::set<std::string> entropy{"texture.0.entropy"};
    const Measured tiled = measure(sceneOf(texture), parameters, objects, 32);
    EXPECT_EQ(tiled.truncated, 1);
    EXPECT_EQ(namesByObject(tiled.values), (Names{{packed(120, 100), entropy}}));

    // One tile over the level: no side of the halo rect lies inside it.
    const Measured whole = measure(sceneOf(texture), parameters, objects, 256);
    EXPECT_EQ(whole.truncated, 0);
    EXPECT_EQ(namesByObject(whole.values), (Names{{packed(20, 40), entropy}, {packed(120, 100), entropy}}));
}

// The anchor of a right-hand apex lies one pixel right of every pixel of the
// object, here on a seam of the 64-pixel tiles.
TEST(MeasureTexture, ObjectOfTheDeclaredSizeAnchoredAtItsRightApexIsMeasured) {
    expectMeasuredAtBothTileSizes(stored({{64, 20}, {64, 40}, {44, 40}, {44, 30}}), 0, 20);
    expectMeasuredAtBothTileSizes(stored({{128, 20}, {128, 40}, {108, 40}, {108, 30}}), 1, 10);
}

TEST(MeasureTexture, ObjectAnchoredOnTheLevelsRightEdgeIsMeasured) {
    const ObjectRecord object = stored({{kWidth, 20}, {kWidth, 40}, {kWidth - 20, 40}, {kWidth - 20, 30}});
    expectMeasuredAtBothTileSizes(object, 0, 20);
    expectMeasuredAtBothTileSizes(object, 1, 10);
}

// An admitted object is measured over all its pixels.
TEST(MeasureTexture, RestrictionAdmitsByAnchor) {
    const MeasureTextureParameters parameters = selecting("Entropy").maximumObjectSizePx(32);
    const Assertions all = measure(sceneOf(texture), parameters, discRaster(), 256).values;
    ASSERT_EQ(all.size(), discs().size());
    Assertions want;
    for (const size_t admitted : {size_t{1}, size_t{4}}) { // the discs at (64, 64) and (150, 90)
        want.insert(*all.find({discs()[admitted].anchor(), "texture.0.entropy"}));
    }
    PipelineSpec spec = measuring(parameters);
    spec.restrictTo(Rect64{60, 45, 100, 50});
    ts::AnchorSource objects(discRaster());
    for (const int32_t tileSize : {32, 256}) {
        EXPECT_EQ(measure(sceneOf(texture), spec, tileSize, objects).values, want) << "tile " << tileSize;
    }
}

TEST(MeasureTexture, BindingRefusalsOnTheFirstTile) {
    const auto expectRefusal = [](const std::function<void(Pipeline&)>& bind, const std::string& want) {
        const Configuration config =
            ConfigurationBuilder().tileSize(64, 64).tileSizeFromSlide(false).workerCount(1).build();
        RecordingAnnotationSink sink;
        Pipeline pipeline(sceneOf(texture), config, measuring(selecting("Entropy")));
        pipeline.annotationSink(&sink);
        bind(pipeline);
        // The run wraps the operation's refusal, naming the tile.
        std::string message;
        try {
            pipeline.run(nullptr, CancellationToken());
        } catch (const ProcessorError& e) {
            message = e.what();
        }
        EXPECT_TRUE(sink.values.empty());
        EXPECT_NE(message.find("measure.texture: parameter 'objects': " + want), std::string::npos) << message;
        EXPECT_NE(message.find("tile: (0, 0)"), std::string::npos) << message;
    };
    ts::AnchorSource anchors(discRaster());
    ts::AnchorSource real(discRaster(), DataType::Float64);
    TwoPlaneSource twoPlanes(discRaster());
    expectRefusal([](Pipeline&) {}, "no raster is bound under 'cells'");
    expectRefusal([&](Pipeline& p) { p.auxiliaryRaster("cells", &anchors); },
                  "the raster bound under 'cells' is bound without a layer");
    expectRefusal([&](Pipeline& p) { p.auxiliaryRaster("cells", &twoPlanes, kLayer); },
                  "the raster bound under 'cells' is not one Int64 plane");
    expectRefusal([&](Pipeline& p) { p.auxiliaryRaster("cells", &real, kLayer); },
                  "the raster bound under 'cells' is not one Int64 plane");
}
