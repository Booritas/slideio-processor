// Requirements: UR-SEG-21, UR-SEG-14, UR-ALG-6, UR-QA-2
#include <slideio/processor/algorithm/measure/measure_spots.hpp>
#include <slideio/processor/algorithm/pixel/filter.hpp>
#include <slideio/processor/algorithm/segment/segment.hpp>
#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/data_type.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/parameter_descriptor.hpp>
#include <slideio/processor/pipeline/pipeline.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>

#include <algorithm/support/harness.hpp>
#include <pipeline/test_support/synthetic_scene.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <random>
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

// One Float32 plane per function, of a level of the given size.
std::shared_ptr<slideio::Scene> planesScene(int64_t width, int64_t height,
                                            const std::vector<std::function<double(int64_t, int64_t)>>& planes) {
    return ts::makeSyntheticScene(
        {{static_cast<int>(width), static_cast<int>(height), 0, 0}},
        std::vector<slideio::DataType>(planes.size(), slideio::DataType::DT_Float32),
        [planes](int channel, int64_t x, int64_t y) { return planes[static_cast<size_t>(channel)](x, y); });
}

// Dots at least 14 pixels apart leave each other's centre samples, the
// background plus the height, exact.
std::function<double(int64_t, int64_t)> dotsPlane(double background, const std::vector<Dot>& dots) {
    return [=](int64_t x, int64_t y) {
        double value = background;
        for (const Dot& dot : dots) {
            const auto squared = static_cast<double>((x - dot.x) * (x - dot.x) + (y - dot.y) * (y - dot.y));
            value += dot.height * std::exp(-squared / (2.0 * dot.sigma * dot.sigma));
        }
        return value;
    };
}

std::shared_ptr<slideio::Scene> dotsScene(const std::vector<Dot>& dots, double background = kBackground) {
    return planesScene(kWidth, kHeight, {dotsPlane(background, dots)});
}

// The dots with the sample at one pixel replaced.
std::shared_ptr<slideio::Scene> dotsSceneWith(const std::vector<Dot>& dots, Point64 pixel, double sample) {
    const auto plane = dotsPlane(kBackground, dots);
    return planesScene(kWidth, kHeight, {[=](int64_t x, int64_t y) {
                           return x == pixel.x && y == pixel.y ? sample : plane(x, y);
                       }});
}

// The packed anchor at each pixel, -1 for none.
using Raster = std::function<int64_t(int64_t, int64_t)>;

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
Raster discRaster(const std::vector<Disc>& discs) {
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

Configuration configured(int32_t tileSize) {
    return ConfigurationBuilder().tileSize(tileSize, tileSize).tileSizeFromSlide(false).workerCount(4).build();
}

PipelineSpec measuring(const MeasureSpotsParameters& parameters) {
    PipelineSpec spec;
    spec.operation(kName, makeMeasureSpots(parameters)->parameters());
    return spec;
}

// One run with @p anchors bound as "cells" with kLayer.
Measured measureUnder(const std::shared_ptr<slideio::Scene>& scene, const MeasureSpotsParameters& parameters,
                      const Raster& anchors, int32_t tileSize = 64) {
    ts::AnchorSource objects(anchors);
    RecordingAnnotationSink sink;
    Pipeline pipeline(scene, configured(tileSize), measuring(parameters));
    pipeline.auxiliaryRaster("cells", &objects, kLayer).annotationSink(&sink);
    pipeline.run(nullptr, CancellationToken());
    return Measured{std::move(sink.values), std::move(sink.units), pipeline.truncatedObjectCount()};
}

Measured measure(const std::shared_ptr<slideio::Scene>& scene, const MeasureSpotsParameters& parameters,
                 const std::vector<Disc>& discs, int32_t tileSize = 64) {
    return measureUnder(scene, parameters, discRaster(discs), tileSize);
}

// The pixels of the objects pixel.blob_response and segment.local_maxima make
// of the scene's first plane with the values of @p parameters, by the anchor
// @p anchors holds there; those without one are left out.
std::map<int64_t, std::vector<Point64>> chainSpotsByAnchor(const std::shared_ptr<slideio::Scene>& scene,
                                                           const MeasureSpotsParameters& parameters,
                                                           const Raster& anchors) {
    const OperationPtr operation = makeMeasureSpots(parameters);
    const OperationParameters& bag = operation->parameters();
    double sigmaMin = 0.0;
    double sigmaMax = 0.0;
    double floor = 0.0;
    int64_t scales = 0;
    int64_t distance = 0;
    EXPECT_TRUE(bag.getDouble("sigmaMinPx", sigmaMin) && bag.getDouble("sigmaMaxPx", sigmaMax) &&
                bag.getDouble("minimumValue", floor) && bag.getInt("scales", scales) &&
                bag.getInt("minimumDistancePx", distance));
    const BlobPolarity polarity =
        std::string(bag.getString("polarity", "")) == "Dark" ? BlobPolarity::Dark : BlobPolarity::Bright;
    PipelineSpec spec;
    spec.operation("pixel.blob_response",
                   makeBlobResponse(sigmaMin, sigmaMax, static_cast<int32_t>(scales), polarity)->parameters());
    spec.operation("segment.local_maxima", makeLocalMaxima(LocalMaximaParameters()
                                                               .minimumDistancePx(static_cast<int32_t>(distance))
                                                               .minimumValue(floor))
                                               ->parameters());
    std::map<int64_t, std::vector<Point64>> spotsByAnchor;
    for (const ObjectRecord& object : ts::runEagerObjects(scene, spec, 64, 4)) {
        const Rect64 box = object.boundingBox();
        EXPECT_EQ(box, (Rect64{box.x, box.y, 1, 1}));
        const int64_t anchor = anchors(box.x, box.y);
        if (anchor >= 0) {
            spotsByAnchor[anchor].push_back(Point64{box.x, box.y});
        }
    }
    return spotsByAnchor;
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

// The samples of a level's one plane, row-major, as a channel of @p type holds
// them: Float32 rounded to nearest, Byte to whole numbers.
struct Level {
    int64_t width;
    int64_t height;
    slideio::DataType type;
    std::vector<double> samples;

    double at(int64_t x, int64_t y) const { return samples[static_cast<size_t>(y * width + x)]; }
};

Level renderedAs(slideio::DataType type, Level level) {
    level.type = type;
    for (double& sample : level.samples) {
        if (type == slideio::DataType::DT_Byte) {
            sample = std::round(sample);
            EXPECT_TRUE(sample >= 0.0 && sample <= 255.0) << sample << " would be clamped";
        } else if (type == slideio::DataType::DT_Float32) {
            sample = static_cast<double>(static_cast<float>(sample));
        }
    }
    return level;
}

std::shared_ptr<slideio::Scene> sceneOf(const Level& level) {
    return ts::makeSyntheticScene({{level.width, level.height, 0, 0}}, {level.type},
                                  [level](int, int64_t x, int64_t y) { return level.at(x, y); });
}

const std::vector<std::pair<const char*, slideio::DataType>>& renderings() {
    static const std::vector<std::pair<const char*, slideio::DataType>> types = {
        {"Float32", slideio::DataType::DT_Float32},
        {"Float64", slideio::DataType::DT_Float64},
        {"UInt8", slideio::DataType::DT_Byte}};
    return types;
}

// A number in [low, high) of one draw; the standard distributions differ
// between libraries.
double drawn(std::mt19937& rng, double low, double high) {
    return low + (high - low) * (static_cast<double>(rng()) / 4294967296.0);
}

int64_t drawnInt(std::mt19937& rng, int64_t low, int64_t high) {
    return low + static_cast<int64_t>(rng()) % (high - low);
}

struct RandomScene {
    Level level; // Float64
    std::vector<Disc> discs;
};

// 300 dots on a noisy background under 40 discs, which may overlap and reach
// beyond the level's left, right and bottom edges; the top pixel of each, its
// anchor, lies in the level.
RandomScene randomScene() {
    std::mt19937 rng(20270103u); // no dots add up beyond 255
    RandomScene scene{{300, 220, slideio::DataType::DT_Float64, {}}, {}};
    for (int i = 0; i < 40; ++i) {
        const int64_t radius = drawnInt(rng, 8, 21);
        const int64_t x = drawnInt(rng, 0, scene.level.width);
        scene.discs.push_back(Disc{x, drawnInt(rng, radius, scene.level.height), radius});
    }
    std::vector<Dot> dots;
    for (int i = 0; i < 300; ++i) {
        const int64_t x = drawnInt(rng, 0, scene.level.width);
        const int64_t y = drawnInt(rng, 0, scene.level.height);
        const double height = drawn(rng, 20.0, 120.0);
        dots.push_back(Dot{x, y, height, drawn(rng, 1.5, 2.5)});
    }
    const auto plane = dotsPlane(kBackground, dots);
    for (int64_t y = 0; y < scene.level.height; ++y) {
        for (int64_t x = 0; x < scene.level.width; ++x) {
            scene.level.samples.push_back(plane(x, y) + drawn(rng, -2.0, 2.0));
        }
    }
    return scene;
}

// One scale and no floor, so that the noise has spots too; and three scales
// with a short distance and a floor.
std::vector<std::pair<const char*, MeasureSpotsParameters>> randomSceneParameters() {
    const MeasureSpotsParameters common = MeasureSpotsParameters().objects("cells").maximumObjectSizePx(50);
    return {{"one scale", MeasureSpotsParameters(common).minimumDistancePx(5).minimumValue(0.0)},
            {"three scales", MeasureSpotsParameters(common)
                                 .sigmaMinPx(1.5)
                                 .sigmaMaxPx(3.0)
                                 .scales(3)
                                 .minimumDistancePx(3)
                                 .minimumValue(50.0)}};
}

// That @p measured holds, on every object of @p anchors, the figures of the
// spots @p chain gives it, and nothing else.
void expectChainFigures(const Measured& measured, const std::map<int64_t, std::vector<Point64>>& chain,
                        const Level& level, const Raster& anchors) {
    std::map<int64_t, std::vector<Point64>> spotsOfObject = chain;
    for (int64_t y = 0; y < level.height; ++y) {
        for (int64_t x = 0; x < level.width; ++x) {
            if (const int64_t anchor = anchors(x, y); anchor >= 0) {
                spotsOfObject.try_emplace(anchor);
            }
        }
    }
    size_t figures = 0;
    for (const auto& [anchor, pixels] : spotsOfObject) {
        SCOPED_TRACE("object " + std::to_string(anchor));
        double sum = 0.0;
        for (const Point64& pixel : pixels) {
            sum += level.at(pixel.x, pixel.y);
        }
        const auto figure = [&, object = anchor](const char* name) {
            const auto found = measured.values.find({object, name});
            return found == measured.values.end() ? kNaN : found->second;
        };
        EXPECT_EQ(figure("spots.0.count"), static_cast<double>(pixels.size()));
        EXPECT_DOUBLE_EQ(figure("spots.0.peak.sum"), sum);
        figures += 2;
        if (!pixels.empty()) {
            EXPECT_DOUBLE_EQ(figure("spots.0.peak.mean"), sum / static_cast<double>(pixels.size()));
            ++figures;
        }
    }
    EXPECT_EQ(measured.values.size(), figures);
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
        EXPECT_EQ(figure(1, "spots.0.peak.sum"), 140.0);
        EXPECT_EQ(figure(1, "spots.0.peak.mean"), 70.0);
        EXPECT_EQ(figure(2, "spots.0.count"), 5.0);
        EXPECT_EQ(figure(2, "spots.0.peak.sum"), 290.0);
        EXPECT_EQ(figure(2, "spots.0.peak.mean"), 58.0);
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

TEST(MeasureSpots, TwoPlanesAndRatios) {
    const Disc both{40, 40, 24};
    const Disc firstOnly{120, 40, 24};
    const auto first = dotsPlane(kBackground, {{32, 40, 40.0}, {48, 40, 40.0}, {120, 40, 40.0}});
    const auto second =
        dotsPlane(kBackground, {{26, 40, 40.0}, {54, 40, 40.0}, {40, 26, 40.0}, {40, 54, 40.0}});
    const auto scene = planesScene(kWidth, kHeight, {first, second});
    for (const int32_t tileSize : {32, 64, 256}) {
        SCOPED_TRACE("tile " + std::to_string(tileSize));
        const Measured got = measure(scene, spots().ratios("0/1,1/0"), {both, firstOnly}, tileSize);
        EXPECT_EQ(got.values, (Assertions{{{both.anchor(), "spots.0.count"}, 2.0},
                                          {{both.anchor(), "spots.0.peak.sum"}, 100.0},
                                          {{both.anchor(), "spots.0.peak.mean"}, 50.0},
                                          {{both.anchor(), "spots.1.count"}, 4.0},
                                          {{both.anchor(), "spots.1.peak.sum"}, 200.0},
                                          {{both.anchor(), "spots.1.peak.mean"}, 50.0},
                                          {{both.anchor(), "spots.ratio.0.1"}, 0.5},
                                          {{both.anchor(), "spots.ratio.1.0"}, 2.0},
                                          // No spot in plane 1, so no ratio over it.
                                          {{firstOnly.anchor(), "spots.0.count"}, 1.0},
                                          {{firstOnly.anchor(), "spots.0.peak.sum"}, 50.0},
                                          {{firstOnly.anchor(), "spots.0.peak.mean"}, 50.0},
                                          {{firstOnly.anchor(), "spots.1.count"}, 0.0},
                                          {{firstOnly.anchor(), "spots.1.peak.sum"}, 0.0},
                                          {{firstOnly.anchor(), "spots.ratio.1.0"}, 0.0}}));
        EXPECT_EQ(got.units.at("spots.ratio.0.1"), MeasurementUnit::Dimensionless);
        EXPECT_EQ(got.units.at("spots.ratio.1.0"), MeasurementUnit::Dimensionless);
        EXPECT_EQ(got.truncated, 0);
    }

    // Planes named out of order, with one between them that no pair names.
    const Measured apart = measure(planesScene(kWidth, kHeight, {first, dotsPlane(kBackground, {}), second}),
                                   spots().ratios("2/0").prefix("fish"), {both});
    EXPECT_EQ(apart.values.at({both.anchor(), "fish.spots.ratio.2.0"}), 2.0);
    EXPECT_EQ(apart.values.size(), 3u + 2u + 3u + 1u);
}

TEST(MeasureSpots, ARatioPlaneBeyondTheInputIsRefusedAtTheFirstTile) {
    const Disc disc{40, 40, 24};
    const auto plane = dotsPlane(kBackground, {{40, 40, 40.0}});
    const auto scene = planesScene(kWidth, kHeight, {plane, plane});
    // The largest index is the one named.
    const std::vector<std::pair<std::string, std::string>> cases = {{"0/2", "2"}, {"3/0,0/2", "3"}};
    for (const auto& [ratios, named] : cases) {
        SCOPED_TRACE(ratios);
        ts::AnchorSource objects(discRaster({disc}));
        RecordingAnnotationSink sink;
        Pipeline pipeline(scene, configured(64), measuring(spots().ratios(ratios.c_str())));
        pipeline.auxiliaryRaster("cells", &objects, kLayer).annotationSink(&sink);
        // The run wraps the operation's refusal, naming the tile.
        std::string message;
        try {
            pipeline.run(nullptr, CancellationToken());
        } catch (const ProcessorError& e) {
            message = e.what();
        }
        EXPECT_NE(message.find("measure.spots: parameter 'ratios' names plane " + named +
                               ", but the input has 2 planes"),
                  std::string::npos)
            << message;
        EXPECT_TRUE(sink.values.empty());
    }
}

TEST(MeasureSpots, RefusesBadRatios) {
    const auto refused = [](const char* ratios) {
        return refusal([&] { makeMeasureSpots(spots().ratios(ratios)); });
    };
    const std::string parameter = "measure.spots: parameter 'ratios' ";
    for (const char* ratios : {"", "0/1", "0/1,1/0", "10/2,0/10"}) {
        EXPECT_EQ(refused(ratios), "") << ratios;
    }
    for (const char* ratios : {"a/b", "0-1", "0", "/", "0/", "/1", "0/1,", ",0/1", "0/1,,1/0", ",", " ", "0/1, 1/0",
                               "0 /1", "0/1 ", "-1/0", "+1/0", "0/1/2", "0.5/1", "0/1;1/0", "0x1/0",
                               // Beyond every plane index, and beyond 64 bits.
                               "2147483648/0", "0/99999999999999999999"}) {
        EXPECT_EQ(refused(ratios), parameter + "must list pairs p/q of plane indices") << ratios;
    }
    for (const char* ratios : {"0/0", "0/1,2/2", "1/01"}) {
        EXPECT_EQ(refused(ratios), parameter + "must not name a plane with itself") << ratios;
    }
    for (const char* ratios : {"0/1,0/1", "0/1,1/0,0/1", "0/1,00/1"}) {
        EXPECT_EQ(refused(ratios), parameter + "must not list a pair twice") << ratios;
    }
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

TEST(MeasureSpots, ATruncatedObjectRecordsNothing) {
    // 80 pixels wide under a cap of 16, and a disc beside it that fits.
    const Disc disc{150, 40, 7};
    const Raster anchors = [disc](int64_t x, int64_t y) {
        if (x >= 20 && x < 100 && y >= 36 && y < 45) return packed(20, 36);
        return disc.holds(x, y) ? disc.anchor() : int64_t{-1};
    };
    const auto scene = dotsScene({{40, 40, 40.0}, {90, 40, 40.0}, {150, 40, 40.0}});
    const MeasureSpotsParameters parameters = spots().maximumObjectSizePx(16);
    const Measured tiled = measureUnder(scene, parameters, anchors, 32);
    EXPECT_EQ(tiled.truncated, 1);
    EXPECT_EQ(tiled.values, (Assertions{{{disc.anchor(), "spots.0.count"}, 1.0},
                                        {{disc.anchor(), "spots.0.peak.sum"}, 50.0},
                                        {{disc.anchor(), "spots.0.peak.mean"}, 50.0}}));

    // One tile over the level: nothing cuts the object.
    const Measured whole = measureUnder(scene, parameters, anchors, 256);
    EXPECT_EQ(whole.truncated, 0);
    EXPECT_EQ(whole.values.at({packed(20, 36), "spots.0.count"}), 2.0);
}

// Tile 64, cap 16, distance 5, sigma 2 (reach 6), so a halo of 28. The tile at
// the origin holds columns 0 to 63; its walked rect ends with column 80, 17
// beyond the tile, and its halo rect with column 91. A bar over columns 62 to
// 81, anchored in that tile, crosses the walked rect's side and not the halo's,
// and its dot at column 81 lies in the band between them, where no spot is
// looked for: measured, the bar would lose it.
TEST(MeasureSpots, AnObjectLeavingTheInnerRectIsTruncated) {
    const int64_t anchor = packed(62, 30);
    const auto bar = [anchor](int64_t right) {
        return [=](int64_t x, int64_t y) {
            return x >= 62 && x < right && y >= 30 && y < 35 ? anchor : int64_t{-1};
        };
    };
    const MeasureSpotsParameters parameters =
        spots().maximumObjectSizePx(16).minimumDistancePx(5).sigmaMinPx(2.0).sigmaMaxPx(2.0);
    ASSERT_EQ(makeMeasureSpots(parameters)->halo().right, 28);
    const auto scene = dotsScene({{81, 32, 40.0}});
    const Measured cut = measureUnder(scene, parameters, bar(82), 64);
    EXPECT_EQ(cut.truncated, 1);
    EXPECT_TRUE(cut.values.empty());
    expectOnly(measureUnder(scene, parameters, bar(82), 256), anchor, 1, 50.0);
    // Up to column 79, the cap beyond the tile, with a dot there: measured whole.
    expectOnly(measureUnder(dotsScene({{79, 32, 40.0}}), parameters, bar(80), 64), anchor, 1, 50.0);
}

// The geometry of AnObjectLeavingTheInnerRectIsTruncated with an object in two
// parts farther apart than the cap: the second, over columns 82 to 84, lies
// between the walked rect and the halo's side, where a maximum's window is not
// whole. It does not cut the object, and its dot is not counted.
TEST(MeasureSpots, APartBeyondTheInnerRectIsNotCounted) {
    const int64_t anchor = packed(50, 30);
    const Raster parts = [anchor](int64_t x, int64_t y) {
        return ((x >= 50 && x < 55) || (x >= 82 && x < 85)) && y >= 30 && y < 35 ? anchor : int64_t{-1};
    };
    const MeasureSpotsParameters parameters = spots().maximumObjectSizePx(16);
    const auto scene = dotsScene({{52, 32, 40.0}, {83, 32, 80.0}});
    expectOnly(measureUnder(scene, parameters, parts, 64), anchor, 1, 50.0);
    expectOnly(measureUnder(scene, parameters, parts, 256), anchor, 2, 140.0);
}

// An anchor on the level's right or bottom edge, as an object's far apex gives,
// lies in no tile rect; the tile holding the level's last column or row owns the
// object. The background is that of the pixels beyond the level, 0, so the edge
// itself has no response.
TEST(MeasureSpots, AnAnchorBeyondTheLevelEdgeIsJudgedAtTheEdge) {
    const Disc right{188, 40, 11};
    const Disc bottom{100, 68, 11};
    const int64_t rightAnchor = packed(kWidth, 40);
    const int64_t bottomAnchor = packed(100, kHeight);
    const Raster anchors = [=](int64_t x, int64_t y) {
        return right.holds(x, y) ? rightAnchor : bottom.holds(x, y) ? bottomAnchor : int64_t{-1};
    };
    const auto scene = dotsScene({{188, 40, 40.0}, {100, 68, 80.0}}, 0.0);
    for (const int32_t tileSize : {32, 64, 256}) {
        SCOPED_TRACE("tile " + std::to_string(tileSize));
        const Measured got = measureUnder(scene, spots(), anchors, tileSize);
        EXPECT_EQ(got.values, (Assertions{{{rightAnchor, "spots.0.count"}, 1.0},
                                          {{rightAnchor, "spots.0.peak.sum"}, 40.0},
                                          {{rightAnchor, "spots.0.peak.mean"}, 40.0},
                                          {{bottomAnchor, "spots.0.count"}, 1.0},
                                          {{bottomAnchor, "spots.0.peak.sum"}, 80.0},
                                          {{bottomAnchor, "spots.0.peak.mean"}, 80.0}}));
        EXPECT_EQ(got.truncated, 0);
    }
}

// Narrow dots under a narrow filter, 1 pixel from the left and bottom edges, on
// a background far below the zeros read beyond the level: those pixels respond
// more than the dots and lie within the distance, and must not come first.
TEST(MeasureSpots, ADotAtTheLevelEdge) {
    const Disc left{10, 40, 12};
    const Disc bottom{100, 70, 12};
    const auto scene = dotsScene({{1, 40, 80.0, 0.5}, {100, kHeight - 2, 80.0, 0.5}}, -1000.0);
    const MeasureSpotsParameters parameters = spots().sigmaMinPx(0.5).sigmaMaxPx(0.5);
    for (const int32_t tileSize : {32, 64, 256}) {
        SCOPED_TRACE("tile " + std::to_string(tileSize));
        expectOnly(measure(scene, parameters, {left}, tileSize), left.anchor(), 1, -920.0);
        expectOnly(measure(scene, parameters, {bottom}, tileSize), bottom.anchor(), 1, -920.0);
    }
}

TEST(MeasureSpots, NaNSamplesHostNoSpot) {
    const Disc disc{44, 40, 24};
    const std::vector<Dot> dots{{32, 40, 40.0}, {56, 40, 80.0}};
    expectOnly(measure(dotsScene(dots), spots(), {disc}), disc.anchor(), 2, 140.0);
    expectOnly(measure(dotsSceneWith(dots, {32, 40}, kNaN), spots(), {disc}), disc.anchor(), 1, 90.0);
}

// The infinite pixel's own response is NaN. Neighbours may respond infinitely
// and become spots, as in the chain.
TEST(MeasureSpots, AnInfiniteSampleIsNoSpotItself) {
    const Disc disc{100, 40, 24};
    const Point64 infinite{88, 40};
    const std::vector<Dot> dots{{112, 40, 40.0}};
    const auto scene = dotsSceneWith(dots, infinite, kInfinity);
    const auto chain = chainSpotsByAnchor(scene, spots(), discRaster({disc}));
    ASSERT_EQ(chain.count(disc.anchor()), 1u);
    const std::vector<Point64>& pixels = chain.at(disc.anchor());
    const auto plane = dotsPlane(kBackground, dots);
    double sum = 0.0;
    for (const Point64& pixel : pixels) {
        EXPECT_FALSE(pixel.x == infinite.x && pixel.y == infinite.y);
        sum += static_cast<double>(static_cast<float>(plane(pixel.x, pixel.y)));
    }
    const Measured got = measure(scene, spots(), {disc});
    EXPECT_EQ(got.values.at({disc.anchor(), "spots.0.count"}), static_cast<double>(pixels.size()));
    // Left out if the infinite sample were among the spots'.
    ASSERT_EQ(got.values.count({disc.anchor(), "spots.0.peak.sum"}), 1u);
    EXPECT_DOUBLE_EQ(got.values.at({disc.anchor(), "spots.0.peak.sum"}), sum);
}

// Two samples that are finite and whose sum is not. The responses are about half
// the height, so finite, and the floor is a tenth of it. The second disc, with
// one of these dots, keeps its figures.
TEST(MeasureSpots, AnOverflowingSumLeavesThePeakFiguresOut) {
    constexpr double kHuge = 1e308;
    const Disc two{40, 40, 20};
    const Disc one{140, 40, 20};
    const auto plane = dotsPlane(0.0, {{32, 40, kHuge}, {48, 40, kHuge}, {140, 40, kHuge}});
    ASSERT_TRUE(std::isfinite(plane(32, 40)) && std::isfinite(plane(48, 40)));
    ASSERT_FALSE(std::isfinite(plane(32, 40) + plane(48, 40)));
    const auto scene = ts::makeSyntheticScene({{static_cast<int>(kWidth), static_cast<int>(kHeight), 0, 0}},
                                              {slideio::DataType::DT_Float64},
                                              [plane](int, int64_t x, int64_t y) { return plane(x, y); });
    const Measured got = measure(scene, spots().minimumValue(1e307), {two, one});
    EXPECT_EQ(got.values, (Assertions{{{two.anchor(), "spots.0.count"}, 2.0},
                                      {{one.anchor(), "spots.0.count"}, 1.0},
                                      {{one.anchor(), "spots.0.peak.sum"}, kHuge},
                                      {{one.anchor(), "spots.0.peak.mean"}, kHuge}}));
    EXPECT_EQ(got.truncated, 0);
}

// The spots are the one-pixel objects of pixel.blob_response and
// segment.local_maxima, by the object at their pixel.
TEST(MeasureSpots, AgreesWithTheSeedingChain) {
    const RandomScene drawnScene = randomScene();
    const Raster anchors = discRaster(drawnScene.discs);
    for (const auto& [rendering, type] : renderings()) {
        const Level level = renderedAs(type, drawnScene.level);
        const auto scene = sceneOf(level);
        for (const auto& [name, parameters] : randomSceneParameters()) {
            SCOPED_TRACE(std::string(rendering) + ", " + name);
            const auto chain = chainSpotsByAnchor(scene, parameters, anchors);
            size_t spotCount = 0;
            size_t most = 0;
            for (const auto& entry : chain) {
                spotCount += entry.second.size();
                most = std::max(most, entry.second.size());
            }
            // Enough to tell, and objects with several.
            EXPECT_GE(spotCount, 10u);
            EXPECT_GE(most, 2u);
            expectChainFigures(measureUnder(scene, parameters, anchors), chain, level, anchors);
        }
    }
}

// Dots centred between two pixels, whose responses are equal but for the order
// of their sums, each pixel under an object of its own. Rounded to Float32, as
// the chain stores them, they tie and the left one comes first; in double, as
// for a Float64 plane, either may.
TEST(MeasureSpots, AgreesWithTheSeedingChainOnTies) {
    constexpr int64_t kCell = 20;
    Level exact{15 * kCell, 11 * kCell, slideio::DataType::DT_Float64, {}};
    for (int64_t y = 0; y < exact.height; ++y) {
        for (int64_t x = 0; x < exact.width; ++x) {
            const auto cell = static_cast<double>(y / kCell * 15 + x / kCell);
            const double dx = static_cast<double>(x % kCell) - 9.5;
            const double dy = static_cast<double>(y % kCell) - 10.0;
            const double sigma = 1.5 + cell / 165.0;
            exact.samples.push_back(kBackground +
                                    (40.0 + cell) * std::exp(-(dx * dx + dy * dy) / (2.0 * sigma * sigma)));
        }
    }
    const auto isRight = [](int64_t x) { return x % kCell >= 10; };
    const Raster halves = [=](int64_t x, int64_t y) {
        const int64_t inX = x % kCell;
        const int64_t inY = y % kCell;
        if (inX < 5 || inX >= 15 || inY < 5 || inY >= 15) return int64_t{-1};
        return packed(x - inX + (isRight(x) ? 10 : 5), y - inY + 5);
    };
    for (const auto& [rendering, type] : renderings()) {
        SCOPED_TRACE(rendering);
        const Level level = renderedAs(type, exact);
        const auto scene = sceneOf(level);
        const auto chain = chainSpotsByAnchor(scene, spots(), halves);
        size_t left = 0;
        size_t right = 0;
        for (const auto& entry : chain) {
            for (const Point64& pixel : entry.second) {
                ++(isRight(pixel.x) ? right : left);
            }
        }
        EXPECT_EQ(left + right, 165u);
        // That the order of the sums shows in double is what makes this a test. It is
        // portable: SeparableFilter fixes the order, and no compiler contracts the sums
        // (built with -ffp-contract=off) or reassociates them: the language fixes the order
        // of evaluation, which compilers keep unless a fast-math flag is set, and the build
        // files set none. About a fifth of the 165 dots fall right in double, so an ulp in a
        // library's exp cannot remove them all.
        EXPECT_EQ(right > 0, type == slideio::DataType::DT_Float64) << right;
        expectChainFigures(measureUnder(scene, spots(), halves), chain, level, halves);
    }
}

// Two planes, the second the first mirrored left to right, and their ratios.
TEST(MeasureSpots, InvariantAtThreeTileSizes) {
    const RandomScene drawnScene = randomScene();
    for (const auto& [rendering, type] : renderings()) {
        const Level level = renderedAs(type, drawnScene.level);
        const auto scene = ts::makeSyntheticScene({{level.width, level.height, 0, 0}}, {type, type},
                                                  [level](int channel, int64_t x, int64_t y) {
                                                      return level.at(channel == 0 ? x : level.width - 1 - x, y);
                                                  });
        for (const auto& [name, unpaired] : randomSceneParameters()) {
            SCOPED_TRACE(std::string(rendering) + ", " + name);
            const MeasureSpotsParameters parameters = MeasureSpotsParameters(unpaired).ratios("0/1,1/0");
            const Measured whole = measure(scene, parameters, drawnScene.discs, 256);
            EXPECT_EQ(whole.units.count("spots.1.count"), 1u);
            EXPECT_EQ(whole.units.count("spots.ratio.0.1"), 1u);
            EXPECT_EQ(whole.units.count("spots.ratio.1.0"), 1u);
            for (const int32_t tileSize : {32, 64}) {
                SCOPED_TRACE("tile " + std::to_string(tileSize));
                const Measured tiled = measure(scene, parameters, drawnScene.discs, tileSize);
                // Every figure to the bit.
                EXPECT_EQ(tiled.values, whole.values);
                EXPECT_EQ(tiled.truncated, whole.truncated);
            }
        }
    }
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
