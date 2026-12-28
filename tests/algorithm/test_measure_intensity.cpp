// Requirements: UR-SEG-5, UR-SEG-14, UR-ALG-6, UR-QA-2
//
// MeasureIntensity.WorkingSetIsDeclared is in test_working_set_segment.cpp,
// whose executable meters operator new.
#include <slideio/processor/algorithm/measure/measure_intensity.hpp>
#include <slideio/processor/algorithm/pixel/from_auxiliary.hpp>
#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/pipeline.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>

#include <algorithm/support/harness.hpp>
#include <core/fake_object_source.hpp>
#include <pipeline/test_support/synthetic_scene.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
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

constexpr const char* kName = "measure.intensity";
constexpr int64_t kWidth = 200;
constexpr int64_t kHeight = 160;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
const LayerId kLayer(5);

using Value = std::function<int64_t(int64_t x, int64_t y)>;
using Sample = std::function<double(int channel, int64_t x, int64_t y)>;
// (packed anchor, measurement name) to value.
using Assertions = std::map<std::pair<int64_t, std::string>, double>;

int64_t packed(int64_t x, int64_t y) { return (y << 31) | x; }

// Keeps every measurement asserted; one asserted twice, on another layer or in
// another unit fails the test.
class RecordingAnnotationSink : public AnnotationSink {
public:
    void assertLabel(ObjectId, LabelId) override { ADD_FAILURE() << "a label was asserted"; }
    void assertMeasurement(ObjectId object, const char* name, double value, MeasurementUnit unit) override {
        std::lock_guard<std::mutex> lock(mutex_);
        EXPECT_EQ(object.layer(), kLayer);
        EXPECT_EQ(unit, MeasurementUnit::Intensity);
        EXPECT_TRUE(values.emplace(std::make_pair(object.anchorPacked(), std::string(name)), value).second)
            << name << " asserted twice on " << object.anchorPacked();
    }
    void flush() override {}
    int64_t assertedCount() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return static_cast<int64_t>(values.size());
    }

    Assertions values;

private:
    mutable std::mutex mutex_;
};

// Checks each written Float32 sample, bit for bit, against the scene's.
class ComparingRasterSink : public RasterSink {
public:
    explicit ComparingRasterSink(Sample expected) : expected_(std::move(expected)) {}
    void writeTile(const BlockView& tile) override {
        ++tiles;
        const Rect64 rect = tile.slideRect();
        for (int32_t p = 0; p < tile.planeCount(); ++p) {
            if (tile.planeType(p) != DataType::Float32) {
                ++different;
                continue;
            }
            for (int64_t y = 0; y < tile.height(); ++y) {
                const auto* row = static_cast<const uint8_t*>(tile.planeData(p)) + y * tile.planeRowStrideBytes(p);
                for (int64_t x = 0; x < tile.width(); ++x) {
                    const auto want = static_cast<float>(expected_(p, rect.x + x, rect.y + y));
                    different += std::memcmp(row + x * 4, &want, 4) == 0 ? 0 : 1;
                    ++samples;
                }
            }
        }
    }
    void flush() override {}
    int64_t tilesWritten() const override { return tiles; }

    std::atomic<int64_t> tiles{0};
    std::atomic<int64_t> samples{0};
    std::atomic<int64_t> different{0};

private:
    Sample expected_;
};

double texture(int channel, int64_t x, int64_t y) {
    return static_cast<double>((x * 37 + y * 101 + channel * 53) % 251) * 0.37 - 20.0;
}

std::shared_ptr<slideio::Scene> sceneOf(const Sample& sample, int channels = 2) {
    return ts::makeSyntheticScene(
        {{kWidth, kHeight, 0, 0}},
        std::vector<slideio::DataType>(static_cast<size_t>(channels), slideio::DataType::DT_Float32), sample);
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

PipelineSpec measuring(const MeasureIntensityParameters& parameters) {
    PipelineSpec spec;
    spec.operation(kName, makeMeasureIntensity(parameters)->parameters());
    return spec;
}

MeasureIntensityParameters sized(int32_t size) {
    return MeasureIntensityParameters().objects("cells").maximumObjectSizePx(size);
}

struct Measured {
    Assertions values;
    int64_t truncated = 0;
};

// One run with @p objects bound as "cells" with kLayer.
Measured measure(const std::shared_ptr<slideio::Scene>& scene, const PipelineSpec& spec, int32_t tileSize,
                 TileRasterSource& objects, int32_t workers = 4, RasterSink* raster = nullptr,
                 TileRasterSource* values = nullptr) {
    const Configuration config =
        ConfigurationBuilder().tileSize(tileSize, tileSize).tileSizeFromSlide(false).workerCount(workers).build();
    RecordingAnnotationSink sink;
    Pipeline pipeline(scene, config, spec);
    pipeline.auxiliaryRaster("cells", &objects, kLayer).annotationSink(&sink);
    if (values != nullptr) {
        pipeline.auxiliaryRaster("values", values);
    }
    if (raster != nullptr) {
        pipeline.rasterSink(raster);
    }
    pipeline.run(nullptr, CancellationToken());
    return Measured{std::move(sink.values), pipeline.truncatedObjectCount()};
}

// The four figures of every object of @p raster in every channel, by a direct
// pass over the level in row-major order; NaN samples skipped.
Assertions reference(const Value& raster, const Sample& sample, int channels) {
    struct Sums {
        double n = 0.0, sum = 0.0, squares = 0.0;
        double minimum = std::numeric_limits<double>::infinity();
        double maximum = -std::numeric_limits<double>::infinity();
    };
    Assertions out;
    for (int c = 0; c < channels; ++c) {
        std::map<int64_t, Sums> sums;
        for (int64_t y = 0; y < kHeight; ++y) {
            for (int64_t x = 0; x < kWidth; ++x) {
                const int64_t anchor = raster(x, y);
                const auto v = static_cast<double>(static_cast<float>(sample(c, x, y)));
                if (anchor == -1 || std::isnan(v)) {
                    continue;
                }
                Sums& s = sums[anchor];
                s.n += 1.0;
                s.sum += v;
                s.squares += v * v;
                s.minimum = std::min(s.minimum, v);
                s.maximum = std::max(s.maximum, v);
            }
        }
        const std::string name = "intensity." + std::to_string(c);
        for (const auto& entry : sums) {
            const Sums& s = entry.second;
            const double mean = s.sum / s.n;
            out[{entry.first, name + ".mean"}] = mean;
            out[{entry.first, name + ".stddev"}] = std::sqrt(std::max(0.0, s.squares / s.n - mean * mean));
            out[{entry.first, name + ".min"}] = s.minimum;
            out[{entry.first, name + ".max"}] = s.maximum;
        }
    }
    return out;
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
    PipelineSpec spec = measuring(sized(size));
    spec.analysisLevel(level);
    // One worker: the fake source is not thread-safe.
    const Measured whole = measure(scene, spec, 256, *objects, 1);
    const Measured tiled = measure(scene, spec, 64, *objects, 1);
    EXPECT_EQ(whole.values.size(), 4u);
    EXPECT_EQ(whole.values.count({object.id().anchorPacked(), "intensity.0.mean"}), 1u);
    EXPECT_EQ(tiled.values, whole.values);
    EXPECT_EQ(whole.truncated, 0);
    EXPECT_EQ(tiled.truncated, 0);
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

TEST(MeasureIntensity, MatchesAPerObjectDoubleReference) {
    // One disc has NaN samples in part of its pixels, another in all of them.
    const Sample sample = [](int channel, int64_t x, int64_t y) {
        if ((discs()[1].holds(x, y) && x % 3 == 0) || (channel == 1 && discs()[2].holds(x, y))) {
            return kNaN;
        }
        return texture(channel, x, y);
    };
    const Assertions want = reference(discRaster(), sample, 2);
    ASSERT_EQ(want.size(), (2 * discs().size() - 1) * 4);
    ts::AnchorSource objects(discRaster());
    ComparingRasterSink raster(sample);
    const Measured got = measure(sceneOf(sample), measuring(sized(32)), 64, objects, 4, &raster);
    EXPECT_EQ(got.values, want);
    EXPECT_EQ(got.truncated, 0);
    // The chain's planes pass through byte for byte.
    EXPECT_EQ(raster.different.load(), 0);
    EXPECT_EQ(raster.samples.load(), 2 * kWidth * kHeight);
}

TEST(MeasureIntensity, InvariantAtTwoTileSizes) {
    ts::AnchorSource objects(discRaster());
    const auto scene = sceneOf(texture);
    const Measured whole = measure(scene, measuring(sized(31)), 256, objects);
    ASSERT_EQ(whole.values.size(), discs().size() * 8);
    for (const int32_t tileSize : {16, 37}) {
        const Measured tiled = measure(scene, measuring(sized(31)), tileSize, objects);
        EXPECT_EQ(tiled.values, whole.values) << "tile " << tileSize;
        EXPECT_EQ(tiled.truncated, 0) << "tile " << tileSize;
    }
}

TEST(MeasureIntensity, ObjectLargerThanTheHaloIsSkippedAndCounted) {
    // 80 pixels wide with a halo of 16; and a small object beside it.
    const Value raster = [](int64_t x, int64_t y) {
        if (x >= 20 && x < 100 && y >= 40 && y < 50) return packed(20, 40);
        if (x >= 120 && x < 130 && y >= 100 && y < 110) return packed(120, 100);
        return int64_t{-1};
    };
    ts::AnchorSource objects(raster);
    const auto scene = sceneOf(texture);
    const Measured tiled = measure(scene, measuring(sized(16)), 32, objects);
    EXPECT_EQ(tiled.truncated, 1);
    EXPECT_EQ(tiled.values.size(), 8u);
    EXPECT_EQ(tiled.values.count({packed(20, 40), "intensity.0.mean"}), 0u);
    EXPECT_EQ(tiled.values.count({packed(120, 100), "intensity.0.mean"}), 1u);

    // One tile over the level: no side of the halo rect lies inside it.
    const Measured whole = measure(scene, measuring(sized(16)), 256, objects);
    EXPECT_EQ(whole.truncated, 0);
    EXPECT_EQ(whole.values, reference(raster, texture, 2));
}

// The anchor of a right-hand apex lies one pixel right of every pixel of the
// object, here on a seam of the 64-pixel tiles: the far side is a whole size
// away from the tile, and still inside the halo.
TEST(MeasureIntensity, ObjectOfTheDeclaredSizeAnchoredAtItsRightApexIsMeasured) {
    expectMeasuredAtBothTileSizes(stored({{64, 20}, {64, 40}, {44, 40}, {44, 30}}), 0, 20);
    expectMeasuredAtBothTileSizes(stored({{128, 20}, {128, 40}, {108, 40}, {108, 30}}), 1, 10);
}

// Such an anchor on the level's right edge lies in no tile rect; the tile
// holding the level's last pixel owns the object.
TEST(MeasureIntensity, ObjectAnchoredOnTheLevelsRightEdgeIsMeasured) {
    const ObjectRecord object = stored({{kWidth, 20}, {kWidth, 40}, {kWidth - 20, 40}, {kWidth - 20, 30}});
    expectMeasuredAtBothTileSizes(object, 0, 20);
    expectMeasuredAtBothTileSizes(object, 1, 10);
}

TEST(MeasureIntensity, PrefixAndPlaneMeanNames) {
    ts::AnchorSource objects([](int64_t x, int64_t y) { return x < 4 && y < 4 ? packed(0, 0) : int64_t{-1}; });
    const auto scene = sceneOf(texture);
    const auto namesOf = [&](const MeasureIntensityParameters& parameters) {
        std::vector<std::string> names;
        for (const auto& entry : measure(scene, measuring(parameters), 64, objects).values) {
            names.push_back(entry.first.second);
        }
        return names;
    };
    const MeasurementSelection two =
        MeasurementSelection().add(MeasurementKind::IntensityMax).add(MeasurementKind::PlaneMean);
    EXPECT_EQ(namesOf(sized(8).measurements(two).prefix("dab")),
              (std::vector<std::string>{"dab.intensity.0.max", "dab.intensity.1.max", "dab.plane.0.mean",
                                        "dab.plane.1.mean"}));
    // One dot at the end of the prefix is the separator itself.
    EXPECT_EQ(namesOf(sized(8).measurements(two).prefix("dab.")), namesOf(sized(8).measurements(two).prefix("dab")));
    EXPECT_EQ(namesOf(sized(8).prefix(".")), namesOf(sized(8)));
    EXPECT_EQ(namesOf(sized(8)),
              (std::vector<std::string>{"intensity.0.max", "intensity.0.mean", "intensity.0.min",
                                        "intensity.0.stddev", "intensity.1.max", "intensity.1.mean",
                                        "intensity.1.min", "intensity.1.stddev"}));
    const Measured plane = measure(
        scene, measuring(sized(8).measurements(
                   MeasurementSelection().add(MeasurementKind::IntensityMean).add(MeasurementKind::PlaneMean))),
        64, objects);
    EXPECT_EQ(plane.values.at({0, "plane.1.mean"}), plane.values.at({0, "intensity.1.mean"}));
}

TEST(MeasureIntensity, OverlappingObjectsSplitPixelsBySmallestId) {
    // Two stored squares sharing [30, 40) x [30, 40), which the anchor raster
    // gives to the smaller id, the upper one.
    FakeObjectSource stored({rec(5, 20, 20, 20), rec(5, 30, 30, 20)});
    const TileRasterSourcePtr objects = makeLayerRasterSource(stored, kLayer, LayerRasterContent::ObjectAnchor);
    const auto inSquare = [](int64_t x, int64_t y, int64_t at) {
        return x >= at && x < at + 20 && y >= at && y < at + 20;
    };
    const Value split = [&](int64_t x, int64_t y) {
        if (inSquare(x, y, 20)) return packed(20, 20);
        return inSquare(x, y, 30) ? packed(30, 30) : int64_t{-1};
    };
    const Assertions want = reference(split, texture, 2);
    ASSERT_EQ(want.size(), 16u);
    for (const int32_t tileSize : {32, 256}) {
        // One worker: the fake source is not thread-safe.
        EXPECT_EQ(measure(sceneOf(texture), measuring(sized(24)), tileSize, *objects, 1).values, want)
            << "tile " << tileSize;
    }
}

TEST(MeasureIntensity, GeometricKindsAreRefusedAtCreation) {
    const std::pair<MeasurementKind, const char*> kinds[] = {{MeasurementKind::Area, "Area"},
                                                             {MeasurementKind::Perimeter, "Perimeter"},
                                                             {MeasurementKind::Centroid, "Centroid"},
                                                             {MeasurementKind::BoundingBox, "BoundingBox"},
                                                             {MeasurementKind::Shape, "Shape"}};
    for (const auto& kind : kinds) {
        const std::string want = std::string("measure.intensity: parameter 'measurements' selects the geometric kind ") +
                                 kind.second + ";";
        const MeasurementSelection selection =
            MeasurementSelection().add(MeasurementKind::IntensityMean).add(kind.first);
        EXPECT_EQ(refusal([&] { makeMeasureIntensity(sized(8).measurements(selection)); }).rfind(want, 0), 0u)
            << kind.second;
        const OperationParameters bag = OperationParameters()
                                            .setString("objects", "cells")
                                            .setString("measurements", (std::string("IntensityMean,") + kind.second).c_str());
        EXPECT_EQ(refusal([&] { OperationCatalog::instance().create(kName, bag); }).rfind(want, 0), 0u)
            << kind.second;
    }
    // The other values outside their ranges.
    EXPECT_EQ(refusal([] { makeMeasureIntensity(MeasureIntensityParameters()); }),
              "measure.intensity: parameter 'objects' must not be empty");
    for (const int32_t size : {0, -1, 4097}) {
        EXPECT_EQ(refusal([&] { makeMeasureIntensity(sized(size)); }),
                  "measure.intensity: parameter 'maximumObjectSizePx' must be from 1 to 4096");
    }
    EXPECT_EQ(refusal([] {
                  OperationCatalog::instance().create(kName, OperationParameters()
                                                                 .setString("objects", "cells")
                                                                 .setInt("maximumObjectSizePx", int64_t{1} << 32));
              }),
              "measure.intensity: parameter 'maximumObjectSizePx' must be from 1 to 4096");
}

TEST(MeasureIntensity, BindingRefusalsOnTheFirstTile) {
    const auto scene = sceneOf(texture);
    const Configuration config =
        ConfigurationBuilder().tileSize(64, 64).tileSizeFromSlide(false).workerCount(1).build();
    const auto refusalWith = [&](const std::function<void(Pipeline&)>& bind) {
        RecordingAnnotationSink sink;
        Pipeline pipeline(scene, config, measuring(sized(8)));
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
        return message;
    };
    ts::AnchorSource anchors(discRaster());
    ts::AnchorSource narrow(discRaster(), DataType::UInt16);
    const auto expectRefusal = [](const std::string& message, const std::string& want) {
        EXPECT_NE(message.find("measure.intensity: parameter 'objects': " + want), std::string::npos) << message;
        EXPECT_NE(message.find("tile: (0, 0)"), std::string::npos) << message;
    };
    expectRefusal(refusalWith([](Pipeline&) {}), "no raster is bound under 'cells'");
    expectRefusal(refusalWith([&](Pipeline& p) { p.auxiliaryRaster("cells", &anchors); }),
                  "the raster bound under 'cells' is bound without a layer");
    expectRefusal(refusalWith([&](Pipeline& p) { p.auxiliaryRaster("cells", &narrow, kLayer); }),
                  "the raster bound under 'cells' is not one Int64 plane");
}

// The restriction admits an object by its anchor, as it admits an emitted one,
// and an admitted object is measured over all its pixels.
TEST(MeasureIntensity, RestrictionAdmitsByAnchor) {
    ts::AnchorSource objects(discRaster());
    const Assertions all = reference(discRaster(), texture, 2);
    const Rect64 roi{60, 45, 100, 50};
    Assertions want;
    for (const auto& entry : all) {
        const int64_t anchor = entry.first.first;
        if (roi.contains(Point64{anchor & ((int64_t(1) << 31) - 1), anchor >> 31})) {
            want.insert(entry);
        }
    }
    ASSERT_EQ(want.size(), 16u); // the discs at (64, 64) and (150, 90)
    PipelineSpec spec = measuring(sized(32));
    spec.restrictTo(roi);
    for (const int32_t tileSize : {32, 256}) {
        EXPECT_EQ(measure(sceneOf(texture), spec, tileSize, objects).values, want) << "tile " << tileSize;
    }
}

// The chain's planes are measured, so a chain that reads no scene is accepted
// with the intensity kinds.
TEST(MeasureIntensity, MeasuresAChainThatReadsNoScene) {
    const Value stored = [](int64_t x, int64_t y) { return (x * 7 + y * 13) % 101; };
    ts::AnchorSource objects(discRaster());
    ts::AnchorSource values(stored, DataType::UInt16);
    PipelineSpec spec;
    spec.operation("pixel.from_auxiliary", makeFromAuxiliary("values", DataType::UInt16)->parameters());
    spec.operation(kName, makeMeasureIntensity(sized(32))->parameters());
    const Sample sample = [&](int, int64_t x, int64_t y) { return static_cast<double>(stored(x, y)); };
    EXPECT_EQ(measure(sceneOf(texture), spec, 64, objects, 4, nullptr, &values).values,
              reference(discRaster(), sample, 1));
}

// A store refuses a value that is not finite: such figures are left out, the
// finite ones of the same object kept.
TEST(MeasureIntensity, FiguresThatAreNotFiniteAreLeftOut) {
    const Sample sample = [](int, int64_t x, int64_t y) {
        return x == 1 && y == 1 ? std::numeric_limits<double>::infinity() : 2.0;
    };
    ts::AnchorSource objects([](int64_t x, int64_t y) { return x < 4 && y < 4 ? packed(0, 0) : int64_t{-1}; });
    EXPECT_EQ(measure(sceneOf(sample, 1), measuring(sized(8)), 64, objects).values,
              (Assertions{{{0, "intensity.0.min"}, 2.0}}));
}

namespace {

MeasurementSelection integratedOnly() {
    return MeasurementSelection().add(MeasurementKind::IntensityIntegrated);
}

// Per object of @p raster over a width x height level, the sum of channel
// @p channel's samples; NaN skipped.
std::map<int64_t, double> sumsOf(const Value& raster, const Sample& sample, int channel, int64_t width,
                                 int64_t height) {
    std::map<int64_t, double> sums;
    for (int64_t y = 0; y < height; ++y) {
        for (int64_t x = 0; x < width; ++x) {
            const int64_t anchor = raster(x, y);
            const auto v = static_cast<double>(static_cast<float>(sample(channel, x, y)));
            if (anchor != -1 && !std::isnan(v)) {
                sums[anchor] += v;
            }
        }
    }
    return sums;
}

} // namespace

TEST(MeasureIntensity, IntegratedMatchesAHandSumAtLevelZeroAndScaleTwo) {
    const Sample sample = [](int channel, int64_t x, int64_t y) {
        return discs()[1].holds(x, y) && x % 3 == 0 ? kNaN : texture(channel, x, y);
    };
    ts::AnchorSource objects(discRaster());
    const Measured got = measure(sceneOf(sample), measuring(sized(32).measurements(integratedOnly())), 64, objects);
    ASSERT_EQ(got.values.size(), 2 * discs().size());
    for (int c = 0; c < 2; ++c) {
        const std::string name = "intensity." + std::to_string(c) + ".integrated";
        for (const auto& entry : sumsOf(discRaster(), sample, c, kWidth, kHeight)) {
            EXPECT_EQ(got.values.at({entry.first, name}), entry.second) << name << " of " << entry.first;
        }
    }

    // Level 1 of a two-level scene, scale 2: the coarse samples' sum, four
    // level-0 pixels each.
    const auto scene = ts::makeSyntheticScene({{kWidth, kHeight, 0, 0}, {kWidth / 2, kHeight / 2, 0, 0}},
                                              {slideio::DataType::DT_Float32}, texture);
    const ObjectRecord object = stored({{128, 20}, {128, 40}, {108, 40}, {108, 30}});
    FakeObjectSource source({object});
    const TileRasterSourcePtr layer = makeLayerRasterSource(source, kLayer, LayerRasterContent::ObjectAnchor);
    PipelineSpec spec = measuring(sized(16).measurements(
        integratedOnly().add(MeasurementKind::IntensityMean).add(MeasurementKind::PlaneMean)));
    spec.analysisLevel(1);
    const Measured coarse = measure(scene, spec, 256, *layer, 1);
    // The level's pixels of the object, from the raster source's own mean and
    // the hand count over the coarse samples.
    Polygon polygon = object.geometry();
    double sum = 0.0;
    int64_t pixels = 0;
    for (int64_t y = 0; y < kHeight / 2; ++y) {
        for (int64_t x = 0; x < kWidth / 2; ++x) {
            if (polygon.contains(Point64{2 * x + 1, 2 * y + 1})) {
                sum += static_cast<double>(static_cast<float>(texture(0, x, y)));
                ++pixels;
            }
        }
    }
    const int64_t anchor = object.id().anchorPacked();
    const double mean = coarse.values.at({anchor, "intensity.0.mean"});
    ASSERT_NEAR(mean, sum / static_cast<double>(pixels), 1e-9 * std::abs(sum / static_cast<double>(pixels)));
    EXPECT_NEAR(coarse.values.at({anchor, "intensity.0.integrated"}), 4.0 * sum, 1e-9 * std::abs(4.0 * sum));
    EXPECT_EQ(coarse.values.at({anchor, "plane.0.integrated"}), coarse.values.at({anchor, "intensity.0.integrated"}));
}

TEST(MeasureIntensity, IntegratedIsTileInvariant) {
    ts::AnchorSource objects(discRaster());
    const auto scene = sceneOf(texture);
    const PipelineSpec spec = measuring(sized(31).measurements(integratedOnly()));
    const Measured whole = measure(scene, spec, 256, objects);
    ASSERT_EQ(whole.values.size(), discs().size() * 2);
    for (const int32_t tileSize : {16, 37}) {
        const Measured tiled = measure(scene, spec, tileSize, objects);
        EXPECT_EQ(tiled.values, whole.values) << "tile " << tileSize;
        EXPECT_EQ(tiled.truncated, 0) << "tile " << tileSize;
    }
}

TEST(MeasureIntensity, IntegratedNamesFollowThePrefixAndPlaneMean) {
    ts::AnchorSource objects([](int64_t x, int64_t y) { return x < 4 && y < 4 ? packed(0, 0) : int64_t{-1}; });
    const auto scene = sceneOf(texture);
    const auto namesOf = [&](const MeasureIntensityParameters& parameters) {
        std::vector<std::string> names;
        for (const auto& entry : measure(scene, measuring(parameters), 64, objects).values) {
            names.push_back(entry.first.second);
        }
        return names;
    };
    EXPECT_EQ(namesOf(sized(8).measurements(integratedOnly()).prefix("dab")),
              (std::vector<std::string>{"dab.intensity.0.integrated", "dab.intensity.1.integrated"}));
    EXPECT_EQ(namesOf(sized(8).measurements(integratedOnly().add(MeasurementKind::PlaneMean)).prefix("dab")),
              (std::vector<std::string>{"dab.intensity.0.integrated", "dab.intensity.1.integrated",
                                        "dab.plane.0.integrated", "dab.plane.0.mean", "dab.plane.1.integrated",
                                        "dab.plane.1.mean"}));
}
