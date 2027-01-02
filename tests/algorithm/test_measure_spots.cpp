// Requirements: UR-SEG-21, UR-SEG-14, UR-ALG-6, UR-QA-2
#include <slideio/processor/algorithm/measure/measure_spots.hpp>
#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/data_type.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/parameter_descriptor.hpp>
#include <slideio/processor/pipeline/pipeline.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>

#include <algorithm/support/harness.hpp>
#include <pipeline/test_support/synthetic_scene.hpp>

#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

using namespace slideio::processor;
namespace ts = slideio::processor::testing_support;

namespace {

constexpr const char* kName = "measure.spots";
constexpr int64_t kWidth = 200;
constexpr int64_t kHeight = 80;
constexpr double kBackground = 10.0;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kInfinity = std::numeric_limits<double>::infinity();
const LayerId kLayer(5);

// (packed anchor, measurement name) to value.
using Assertions = std::map<std::pair<int64_t, std::string>, double>;
using Units = std::map<std::string, MeasurementUnit>;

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
    Units units;

private:
    mutable std::mutex mutex_;
};

// A Gaussian bump on the background, its centre on a pixel.
struct Dot {
    int64_t x;
    int64_t y;
    double height;
    double sigma = 2.0;
};

// One Float32 plane. Dots at least 14 pixels apart leave each other's centre
// samples, the background plus the height, exact.
std::shared_ptr<slideio::Scene> dotsScene(int64_t width, int64_t height, double background,
                                          const std::vector<Dot>& dots) {
    return ts::makeSyntheticScene(
        {{static_cast<int>(width), static_cast<int>(height), 0, 0}}, {slideio::DataType::DT_Float32},
        [=](int, int64_t x, int64_t y) {
            double value = background;
            for (const Dot& dot : dots) {
                const auto squared = static_cast<double>((x - dot.x) * (x - dot.x) + (y - dot.y) * (y - dot.y));
                value += dot.height * std::exp(-squared / (2.0 * dot.sigma * dot.sigma));
            }
            return value;
        });
}

std::shared_ptr<slideio::Scene> dotsScene(const std::vector<Dot>& dots) {
    return dotsScene(kWidth, kHeight, kBackground, dots);
}

struct Disc {
    int64_t x;
    int64_t y;
    int64_t radius;

    bool holds(int64_t px, int64_t py) const {
        return (px - x) * (px - x) + (py - y) * (py - y) <= radius * radius;
    }
    // The one pixel of its top row.
    int64_t anchor() const { return packed(x, y - radius); }
};

// Separate discs, each the object of its anchor.
std::function<int64_t(int64_t, int64_t)> discRaster(const std::vector<Disc>& discs) {
    return [discs](int64_t x, int64_t y) {
        for (const Disc& disc : discs) {
            if (disc.holds(x, y)) {
                return disc.anchor();
            }
        }
        return int64_t{-1};
    };
}

// A floor above the response to the Float32 rounding of the bumps' tails.
MeasureSpotsParameters spots() {
    return MeasureSpotsParameters().objects("cells").minimumValue(1.0).maximumObjectSizePx(50);
}

struct Measured {
    Assertions values;
    Units units;
    int64_t truncated = 0;
};

// One run with @p discs bound as "cells" with kLayer.
Measured measure(const std::shared_ptr<slideio::Scene>& scene, const MeasureSpotsParameters& parameters,
                 const std::vector<Disc>& discs, int32_t tileSize = 64) {
    PipelineSpec spec;
    spec.operation(kName, makeMeasureSpots(parameters)->parameters());
    const Configuration config =
        ConfigurationBuilder().tileSize(tileSize, tileSize).tileSizeFromSlide(false).workerCount(4).build();
    ts::AnchorSource objects(discRaster(discs));
    RecordingAnnotationSink sink;
    Pipeline pipeline(scene, config, spec);
    pipeline.auxiliaryRaster("cells", &objects, kLayer).annotationSink(&sink);
    pipeline.run(nullptr, CancellationToken());
    return Measured{std::move(sink.values), std::move(sink.units), pipeline.truncatedObjectCount()};
}

// That @p measured holds exactly the figures of @p count spots of plane 0 whose
// samples sum to @p sum on the object @p anchor, its only one.
void expectOnly(const Measured& measured, int64_t anchor, int64_t count, double sum) {
    Assertions want{{{anchor, "spots.0.count"}, static_cast<double>(count)}, {{anchor, "spots.0.peak.sum"}, sum}};
    if (count > 0) {
        want[{anchor, "spots.0.peak.mean"}] = sum / static_cast<double>(count);
    }
    EXPECT_EQ(measured.values, want);
    EXPECT_EQ(measured.truncated, 0);
}

std::string jsonOf(const OperationParameters& parameters) {
    const int32_t length = parameters.toJson(nullptr, 0);
    std::string json(static_cast<size_t>(length) + 1, '\0');
    parameters.toJson(json.data(), length + 1);
    json.pop_back();
    return json;
}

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

TEST(MeasureSpots, CountsTheDotsInsideEachDisc) {
    const std::vector<Disc> discs{{40, 40, 24}, {100, 40, 24}, {160, 40, 24}};
    const auto scene = dotsScene({{92, 40, 40.0},
                                  {108, 40, 80.0},
                                  {160, 40, 80.0},
                                  {146, 40, 40.0},
                                  {174, 40, 40.0},
                                  {160, 26, 40.0},
                                  {160, 54, 40.0}});
    // Tiles whose seams cut the discs, and one tile over the level.
    for (const int32_t tileSize : {32, 64, 256}) {
        SCOPED_TRACE("tile " + std::to_string(tileSize));
        const Measured got = measure(scene, spots(), discs, tileSize);
        const auto figure = [&](size_t disc, const char* name) {
            const auto found = got.values.find({discs[disc].anchor(), name});
            return found == got.values.end() ? kNaN : found->second;
        };
        EXPECT_EQ(figure(0, "spots.0.count"), 0.0);
        EXPECT_EQ(figure(0, "spots.0.peak.sum"), 0.0);
        EXPECT_EQ(got.values.count({discs[0].anchor(), "spots.0.peak.mean"}), 0u);
        EXPECT_EQ(figure(1, "spots.0.count"), 2.0);
        EXPECT_DOUBLE_EQ(figure(1, "spots.0.peak.sum"), 140.0);
        EXPECT_DOUBLE_EQ(figure(1, "spots.0.peak.mean"), 70.0);
        EXPECT_EQ(figure(2, "spots.0.count"), 5.0);
        EXPECT_DOUBLE_EQ(figure(2, "spots.0.peak.sum"), 290.0);
        EXPECT_DOUBLE_EQ(figure(2, "spots.0.peak.mean"), 58.0);
        EXPECT_EQ(got.values.size(), 8u);
        EXPECT_EQ(got.truncated, 0);
        EXPECT_EQ(got.units, (Units{{"spots.0.count", MeasurementUnit::Dimensionless},
                                    {"spots.0.peak.sum", MeasurementUnit::Intensity},
                                    {"spots.0.peak.mean", MeasurementUnit::Intensity}}));
    }
}

TEST(MeasureSpots, ADotOutsideEveryObjectIsNotCounted) {
    const Disc disc{40, 40, 15};
    expectOnly(measure(dotsScene({{40, 40, 40.0}, {100, 40, 80.0}}), spots(), {disc}), disc.anchor(), 1, 50.0);
}

TEST(MeasureSpots, ADotOnTheBoundaryBelongsToThePixelsOwner) {
    const Disc disc{40, 40, 15};
    expectOnly(measure(dotsScene({{55, 40, 40.0}}), spots(), {disc}), disc.anchor(), 1, 50.0);
    expectOnly(measure(dotsScene({{56, 40, 40.0}}), spots(), {disc}), disc.anchor(), 0, 0.0);
    // Between two discs that touch, the one that holds the centre.
    const Disc neighbour{71, 40, 15};
    const Measured got = measure(dotsScene({{56, 40, 40.0}}), spots(), {disc, neighbour});
    EXPECT_EQ(got.values.at({disc.anchor(), "spots.0.count"}), 0.0);
    EXPECT_EQ(got.values.at({neighbour.anchor(), "spots.0.count"}), 1.0);
}

// A bump of the filter's own sigma responds with about half its height: 20 and 40.
TEST(MeasureSpots, TheFloorDropsDimDots) {
    const Disc disc{40, 40, 20};
    const auto scene = dotsScene({{32, 40, 40.0}, {48, 40, 80.0}});
    expectOnly(measure(scene, spots(), {disc}), disc.anchor(), 2, 140.0);
    expectOnly(measure(scene, spots().minimumValue(30.0), {disc}), disc.anchor(), 1, 90.0);
}

// Narrow dots under a narrow filter: at sigma 2 the response of two dots 3
// pixels apart has one maximum whatever the distance.
TEST(MeasureSpots, TheDistanceMergesCloseDots) {
    const Disc disc{40, 40, 20};
    const auto scene = dotsScene({{40, 40, 40.0, 0.5}, {43, 40, 80.0, 0.5}});
    const auto at = [](int32_t distance) {
        return spots().sigmaMinPx(0.5).sigmaMaxPx(0.5).minimumDistancePx(distance);
    };
    expectOnly(measure(scene, at(2), {disc}), disc.anchor(), 2, 140.0);
    expectOnly(measure(scene, at(5), {disc}), disc.anchor(), 1, 90.0);
}

// The floor is above the ring of the opposite response around each dot.
TEST(MeasureSpots, DarkPolarityFindsDarkDots) {
    const Disc disc{40, 40, 20};
    const auto scene = dotsScene({{32, 40, -40.0}, {48, 40, 40.0}});
    const MeasureSpotsParameters parameters = spots().minimumValue(10.0);
    expectOnly(measure(scene, parameters, {disc}), disc.anchor(), 1, 50.0);
    expectOnly(measure(scene, MeasureSpotsParameters(parameters).polarity(BlobPolarity::Dark), {disc}),
               disc.anchor(), 1, -30.0);
}

TEST(MeasureSpots, TheCatalogDescribesTheOperation) {
    const OperationCatalog& catalog = OperationCatalog::instance();
    // Name and declared default, null for none.
    const std::vector<std::pair<std::string, std::string>> want = {
        {"objects", "null"},          {"sigmaMinPx", "2.0"}, {"sigmaMaxPx", "2.0"},
        {"scales", "1"},              {"polarity", "\"Bright\""}, {"minimumDistancePx", "5"},
        {"minimumValue", "0.0"},      {"ratios", "\"\""},    {"maximumObjectSizePx", "256"},
        {"prefix", "\"\""}};
    std::vector<std::pair<std::string, std::string>> got;
    for (int32_t i = 0; i < catalog.parameterCount(kName); ++i) {
        const ParameterDescriptor& parameter = catalog.parameterAt(kName, i);
        got.emplace_back(parameter.name(), parameter.hasDefault() ? parameter.defaultJson() : "null");
        EXPECT_EQ(parameter.isRequired(), i == 0) << parameter.name();
    }
    EXPECT_EQ(got, want);
    EXPECT_GT(catalog.describe(kName, nullptr, 0), 0);
    EXPECT_EQ(catalog.arity(kName), ChannelArity::Joint);
    EXPECT_FALSE(catalog.producesObjects(kName));
    for (const DataType type : {DataType::Int64, DataType::UInt64}) {
        EXPECT_FALSE(catalog.supportedTypes(kName).contains(type)) << dataTypeName(type);
    }

    // The size and one, the distance, and three sigmas.
    const Halo halo = catalog.halo(kName);
    for (const int32_t side : {halo.left, halo.top, halo.right, halo.bottom}) {
        EXPECT_EQ(side, 256 + 1 + 5 + 6);
    }

    // The bag records every key, so a run can be replayed from it.
    const OperationPtr typed = makeMeasureSpots(MeasureSpotsParameters()
                                                    .objects("o")
                                                    .sigmaMinPx(1.0)
                                                    .sigmaMaxPx(3.0)
                                                    .scales(3)
                                                    .polarity(BlobPolarity::Dark)
                                                    .minimumDistancePx(7)
                                                    .minimumValue(-1.5)
                                                    .ratios("0/1")
                                                    .maximumObjectSizePx(64)
                                                    .prefix("fish"));
    const OperationPtr created = catalog.create(kName, OperationParameters()
                                                           .setString("objects", "o")
                                                           .setDouble("sigmaMinPx", 1.0)
                                                           .setDouble("sigmaMaxPx", 3.0)
                                                           .setInt("scales", 3)
                                                           .setString("polarity", "Dark")
                                                           .setInt("minimumDistancePx", 7)
                                                           .setDouble("minimumValue", -1.5)
                                                           .setString("ratios", "0/1")
                                                           .setInt("maximumObjectSizePx", 64)
                                                           .setString("prefix", "fish"));
    ASSERT_NE(created, nullptr);
    EXPECT_EQ(jsonOf(created->parameters()), jsonOf(typed->parameters()));
    EXPECT_EQ(created->halo().left, 64 + 1 + 7 + 9);
}

TEST(MeasureSpots, RefusesBadParameters) {
    const auto refused = [](const MeasureSpotsParameters& parameters) {
        return refusal([&] { makeMeasureSpots(parameters); });
    };
    const auto message = [](const char* key, const std::string& problem) {
        return std::string("measure.spots: parameter '") + key + "' " + problem;
    };
    const std::string distanceRule = "must be between 1 and 4096";
    const std::string sizeRule = "must be from 1 to 4096";
    ASSERT_EQ(refused(spots()), "");
    EXPECT_EQ(refused(MeasureSpotsParameters()), message("objects", "must not be empty"));
    for (const double sigma : {0.4, kNaN, kInfinity}) {
        EXPECT_EQ(refused(spots().sigmaMinPx(sigma)), message("sigmaMinPx", "must be finite and at least 0.5"));
    }
    for (const double sigma : {1.9, kNaN, kInfinity}) {
        EXPECT_EQ(refused(spots().sigmaMaxPx(sigma)),
                  message("sigmaMaxPx", "must be finite and at least 'sigmaMinPx'"));
    }
    EXPECT_EQ(refused(spots().sigmaMaxPx(3.0)), message("sigmaMaxPx", "must equal 'sigmaMinPx' when 'scales' is 1"));
    EXPECT_EQ(refused(spots().sigmaMaxPx(200.0).scales(2)),
              message("sigmaMaxPx", "must derive a kernel no larger than 1025"));
    for (const int32_t scales : {0, 17}) {
        EXPECT_EQ(refused(spots().scales(scales)), message("scales", "must be from 1 to 16")) << scales;
    }
    EXPECT_EQ(refused(spots().polarity(static_cast<BlobPolarity>(2))), message("polarity", "is not a BlobPolarity"));
    for (const int32_t pixels : {0, 4097}) {
        EXPECT_EQ(refused(spots().minimumDistancePx(pixels)), message("minimumDistancePx", distanceRule)) << pixels;
        EXPECT_EQ(refused(spots().maximumObjectSizePx(pixels)), message("maximumObjectSizePx", sizeRule)) << pixels;
    }
    for (const double value : {kNaN, kInfinity, -kInfinity}) {
        EXPECT_EQ(refused(spots().minimumValue(value)), message("minimumValue", "must be finite"));
    }

    // Through the catalog, with integers beyond 32 bits that would wrap to a value in range.
    const auto refusedBag = [](const std::function<void(OperationParameters&)>& set) {
        OperationParameters bag;
        bag.setString("objects", "cells");
        set(bag);
        return refusal([&] { OperationCatalog::instance().create(kName, bag); });
    };
    ASSERT_EQ(refusedBag([](OperationParameters&) {}), "");
    EXPECT_EQ(refusal([] { OperationCatalog::instance().create(kName, OperationParameters()); }),
              message("objects", "must not be empty"));
    EXPECT_EQ(refusedBag([](OperationParameters& bag) { bag.setDouble("sigmaMinPx", 0.4); }),
              message("sigmaMinPx", "must be finite and at least 0.5"));
    EXPECT_EQ(refusedBag([](OperationParameters& bag) { bag.setString("polarity", "bright"); }),
              message("polarity", "is not one of its accepted spellings"));
    constexpr int64_t kWraps = (int64_t{1} << 32) + 5;
    EXPECT_EQ(refusedBag([](OperationParameters& bag) { bag.setInt("scales", kWraps); }),
              message("scales", "must be from 1 to 16"));
    EXPECT_EQ(refusedBag([](OperationParameters& bag) { bag.setInt("minimumDistancePx", kWraps); }),
              message("minimumDistancePx", distanceRule));
    EXPECT_EQ(refusedBag([](OperationParameters& bag) { bag.setInt("maximumObjectSizePx", kWraps); }),
              message("maximumObjectSizePx", sizeRule));
    EXPECT_NE(refusedBag([](OperationParameters& bag) { bag.setInt("sigma", 1); }), "");
}
