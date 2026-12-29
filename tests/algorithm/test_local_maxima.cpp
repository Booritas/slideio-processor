// Requirements: UR-SEG-15, UR-SEG-5, UR-QA-2, UR-ALG-6
#include <slideio/processor/algorithm/measure/measure.hpp>
#include <slideio/processor/algorithm/pixel/filter.hpp>
#include <slideio/processor/algorithm/segment/segment.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/measurement.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>

#include <algorithm/support/harness.hpp>
#include <pipeline/detail/parameters_json.hpp>
#include <pipeline/test_support/synthetic_scene.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace slideio::processor;
namespace ts = slideio::processor::testing_support;
using ts::expectSameObjects;

namespace {

constexpr const char* kName = "segment.local_maxima";
const double kNaN = std::numeric_limits<double>::quiet_NaN();

using Plane = std::function<double(int64_t x, int64_t y)>;

double measurement(const ObjectRecord& record, const char* name) {
    Measurement m;
    return record.measurements().find(name, m) ? m.value() : kNaN;
}

// The message of the InvalidArgumentError @p create throws; "" when none.
std::string rejection(const std::function<void()>& create) {
    try {
        create();
    } catch (const InvalidArgumentError& e) {
        return e.what();
    }
    return "";
}

OperationPtr localMaxima(int32_t distance, double floor) {
    return makeLocalMaxima(LocalMaximaParameters().minimumDistancePx(distance).minimumValue(floor));
}

// The anchors of what @p op emits on one size x size Float64 tile of @p f, in
// emission order; every object must be whole.
std::vector<Point64> anchorsOn(const OperationPtr& op, int64_t size, const Plane& f) {
    const ts::DirectObjects result =
        ts::applyDirectObjects(*op, {DataType::Float64}, {0}, size, size,
                               [&f](int32_t, int64_t x, int64_t y) { return f(x, y); });
    EXPECT_TRUE(result.fragments.empty());
    std::vector<Point64> anchors;
    for (const ObjectRecord& object : result.objects) {
        const Point64 anchor = object.geometry().anchor();
        EXPECT_EQ(object.boundingBox(), (Rect64{anchor.x, anchor.y, 1, 1}));
        anchors.push_back(anchor);
    }
    return anchors;
}

// The definition written out: the pixels of a width x height level above
// @p floor that come before every other pixel of the level within @p distance.
std::set<std::pair<int64_t, int64_t>> maximaByDefinition(const Plane& f, int64_t width, int64_t height,
                                                         int64_t distance, double floor) {
    std::set<std::pair<int64_t, int64_t>> maxima; // (y, x)
    for (int64_t y = 0; y < height; ++y) {
        for (int64_t x = 0; x < width; ++x) {
            const double v = f(x, y);
            bool first = v > floor;
            for (int64_t ny = std::max<int64_t>(0, y - distance); first && ny <= std::min(height - 1, y + distance);
                 ++ny) {
                for (int64_t nx = std::max<int64_t>(0, x - distance);
                     first && nx <= std::min(width - 1, x + distance); ++nx) {
                    const double n = f(nx, ny);
                    const bool earlier = ny < y || (ny == y && nx < x);
                    first = !(n > v || (n == v && earlier));
                }
            }
            if (first) {
                maxima.emplace(y, x);
            }
        }
    }
    return maxima;
}

std::set<std::pair<int64_t, int64_t>> anchorSet(const std::vector<ObjectRecord>& objects) {
    std::set<std::pair<int64_t, int64_t>> anchors;
    for (const ObjectRecord& object : objects) {
        const Point64 anchor = object.geometry().anchor();
        EXPECT_TRUE(anchors.emplace(anchor.y, anchor.x).second);
    }
    return anchors;
}

// Integers from -20 to 29, so equal neighbours are common.
double noise(int64_t x, int64_t y) {
    auto h = static_cast<uint32_t>(x * 73856093 + y * 19349663);
    h = (h ^ (h >> 13)) * 1274126177u;
    return static_cast<double>((h ^ (h >> 16)) % 50u) - 20.0;
}

std::shared_ptr<slideio::Scene> sceneOf(int64_t width, int64_t height, const Plane& f) {
    return ts::makeSyntheticScene({{width, height, 0, 0}}, {slideio::DataType::DT_Float32},
                                  [f](int, int64_t x, int64_t y) { return f(x, y); });
}

} // namespace

TEST(LocalMaxima, FactoryEqualsNamePath) {
    const OperationCatalog& catalog = OperationCatalog::instance();
    const auto expectSame = [](const OperationPtr& byFactory, const OperationPtr& byName, int32_t halo,
                               int32_t keys) {
        EXPECT_TRUE(detail::parametersEqual(byFactory->parameters(), byName->parameters()));
        EXPECT_EQ(byFactory->parameters().count(), keys);
        for (const OperationPtr& op : {byFactory, byName}) {
            EXPECT_STREQ(op->name(), kName);
            EXPECT_EQ(op->arity(), ChannelArity::Joint);
            EXPECT_FALSE(op->requiresUniformTypes());
            EXPECT_TRUE(op->producesObjects());
            EXPECT_FALSE(op->objectsAreEightConnected());
            EXPECT_EQ(op->outputPlaneCount(1), 1);
            EXPECT_EQ(op->outputPlaneCount(4), 1);
            EXPECT_EQ(op->outputType(DataType::Float32), DataType::Int32);
            const Halo h = op->halo();
            EXPECT_EQ(h.left, halo);
            EXPECT_EQ(h.top, halo);
            EXPECT_EQ(h.right, halo);
            EXPECT_EQ(h.bottom, halo);
        }
    };
    const OperationPtr byDefault = makeLocalMaxima(LocalMaximaParameters());
    expectSame(byDefault, catalog.create(kName, OperationParameters()), 5, 3);
    int64_t distance = 0;
    double floor = -1.0;
    EXPECT_TRUE(byDefault->parameters().getInt("minimumDistancePx", distance));
    EXPECT_EQ(distance, 5);
    EXPECT_TRUE(byDefault->parameters().getDouble("minimumValue", floor));
    EXPECT_EQ(floor, 0.0);
    EXPECT_STREQ(byDefault->parameters().getString("measurements", ""), "Area,Perimeter,Centroid,BoundingBox,Shape");

    MeasurementSelection selection;
    selection.add(MeasurementKind::Area).add(MeasurementKind::PlaneMean);
    OperationParameters bag;
    bag.setInt("minimumDistancePx", 9)
        .setDouble("minimumValue", -1.5)
        .setString("measurements", "Area,PlaneMean")
        .setString("targetLayer", "seeds");
    expectSame(makeLocalMaxima(LocalMaximaParameters()
                                   .minimumDistancePx(9)
                                   .minimumValue(-1.5)
                                   .measurements(selection)
                                   .targetLayer("seeds")),
               catalog.create(kName, bag), 9, 4);
    for (int32_t i = 0; i < 11; ++i) {
        EXPECT_TRUE(byDefault->supportedTypes().contains(static_cast<DataType>(i)));
    }
}

TEST(LocalMaxima, Refusals) {
    const auto expectNamed = [](const std::string& message, const char* key) {
        EXPECT_NE(message.find(kName), std::string::npos) << key << ": " << message;
        EXPECT_NE(message.find(key), std::string::npos) << key << ": " << message;
    };
    const auto byName = [](const OperationParameters& bag) {
        return rejection([&bag] { OperationCatalog::instance().create(kName, bag); });
    };
    for (const int32_t distance : {0, 4097, -1}) {
        expectNamed(rejection([distance] { localMaxima(distance, 0.0); }), "'minimumDistancePx'");
        expectNamed(byName(OperationParameters().setInt("minimumDistancePx", distance)), "'minimumDistancePx'");
    }
    // Would be 5 if narrowed to 32 bits.
    expectNamed(byName(OperationParameters().setInt("minimumDistancePx", (int64_t{1} << 32) + 5)),
                "'minimumDistancePx'");
    for (const double floor : {kNaN, std::numeric_limits<double>::infinity()}) {
        expectNamed(rejection([floor] { localMaxima(5, floor); }), "'minimumValue'");
    }
    expectNamed(rejection([] { LocalMaximaParameters().targetLayer(nullptr); }), "'targetLayer'");
    expectNamed(byName(OperationParameters().setInt("minimumDistance", 5)), "'minimumDistance'");
    expectNamed(byName(OperationParameters().setString("measurements", "Area,Bogus")), "'measurements'");
    EXPECT_TRUE(rejection([] { localMaxima(1, 0.0); }).empty());
    EXPECT_TRUE(rejection([] { localMaxima(4096, 0.0); }).empty());

    LocalMaximaParameters moved;
    const LocalMaximaParameters target(std::move(moved));
    EXPECT_FALSE(rejection([&moved] { moved.minimumDistancePx(3); }).empty());
    EXPECT_FALSE(rejection([&moved] { makeLocalMaxima(moved); }).empty());

    // Three measured planes besides the response, no more.
    EXPECT_NE(rejection([] { localMaxima(5, 0.0)->outputPlaneCount(5); }).find(kName), std::string::npos);
}

TEST(LocalMaxima, PlateauGivesTopmostThenLeftmost) {
    const auto plateau = [](int64_t x, int64_t y) { return x >= 12 && x < 15 && y >= 9 && y < 12 ? 9.0 : 0.0; };
    EXPECT_EQ(anchorsOn(localMaxima(5, 0.0), 32, plateau), (std::vector<Point64>{{12, 9}}));
    // The topmost row decides before the column: the pixel to the right comes first here.
    const auto step = [](int64_t x, int64_t y) { return (x == 13 && y == 9) || (x == 12 && y == 10) ? 9.0 : 0.0; };
    EXPECT_EQ(anchorsOn(localMaxima(5, 0.0), 32, step), (std::vector<Point64>{{13, 9}}));
}

TEST(LocalMaxima, FloorAndSuppression) {
    const auto twoPeaks = [](int64_t x, int64_t y) {
        return y == 10 && x == 10 ? 5.0 : y == 10 && x == 13 ? 3.0 : 0.0;
    };
    EXPECT_EQ(anchorsOn(localMaxima(5, 0.0), 32, twoPeaks), (std::vector<Point64>{{10, 10}}));
    EXPECT_EQ(anchorsOn(localMaxima(3, 0.0), 32, twoPeaks), (std::vector<Point64>{{10, 10}}));
    // One pixel closer than the peaks' distance: both.
    EXPECT_EQ(anchorsOn(localMaxima(2, 0.0), 32, twoPeaks), (std::vector<Point64>{{10, 10}, {13, 10}}));
    // The floor is strict.
    EXPECT_TRUE(anchorsOn(localMaxima(5, 5.0), 32, twoPeaks).empty());

    const auto threePixels = [](int64_t x, int64_t y) {
        return y != 10 ? 0.0 : x == 10 ? 5.0 : x == 13 ? 3.0 : x == 14 ? 2.0 : 0.0;
    };
    EXPECT_EQ(anchorsOn(localMaxima(2, 4.0), 32, threePixels), (std::vector<Point64>{{10, 10}}));

    // A suppressed pixel suppresses in turn: the 3.0 is out of the 5.0's reach, not of the 4.0's.
    const auto chain = [](int64_t x, int64_t y) {
        return y != 10 ? 0.0 : x == 8 ? 5.0 : x == 12 ? 4.0 : x == 16 ? 3.0 : 0.0;
    };
    EXPECT_EQ(anchorsOn(localMaxima(5, 0.0), 32, chain), (std::vector<Point64>{{8, 10}}));
}

TEST(LocalMaxima, NaNNeverWinsOrSuppresses) {
    const auto beside = [](int64_t x, int64_t y) {
        return y == 10 && x == 10 ? 1.0 : y == 10 && x == 9 ? kNaN : 0.0;
    };
    EXPECT_EQ(anchorsOn(localMaxima(5, 0.0), 32, beside), (std::vector<Point64>{{10, 10}}));
    const auto isolated = [](int64_t x, int64_t y) { return y == 10 && x == 10 ? kNaN : 0.0; };
    EXPECT_TRUE(anchorsOn(localMaxima(5, 0.0), 32, isolated).empty());
    EXPECT_TRUE(anchorsOn(localMaxima(5, -1.0e300), 32, [](int64_t, int64_t) { return kNaN; }).empty());
}

TEST(LocalMaxima, ZeroIsAnOrdinaryValue) {
    const auto plane = [](int64_t x, int64_t y) { return x == 20 && y == 17 ? 0.0 : -1.0; };
    // Through a run, so the level is known and what lies beyond it does not count.
    PipelineSpec spec;
    spec.then(localMaxima(5, -0.5));
    const std::vector<ObjectRecord> objects = ts::runEagerObjects(sceneOf(40, 40, plane), spec, 40, 1);
    ASSERT_EQ(objects.size(), 1u);
    EXPECT_EQ(objects[0].geometry().anchor(), (Point64{20, 17}));
}

TEST(LocalMaxima, OnePixelObjectsWithPlaneMeans) {
    // A Gaussian blob of width 3 px: its response peaks at its centre, at sigma 3.
    const auto blob = [](int64_t x, int64_t y) {
        const auto r2 = static_cast<double>((x - 30) * (x - 30) + (y - 33) * (y - 33));
        return 100.0 * std::exp(-r2 / 18.0);
    };
    // The blob lies at the same level pixel of both levels.
    const auto scene = ts::makeSyntheticScene({{128, 128, 0, 0}, {64, 64, 0, 0}}, {slideio::DataType::DT_Float32},
                                              [blob](int, int64_t x, int64_t y) { return blob(x, y); });
    const OperationPtr response = makeBlobResponse(1.5, 6.0, 5, BlobPolarity::Bright);
    MeasurementSelection selection;
    selection.add(MeasurementKind::Area)
        .add(MeasurementKind::Centroid)
        .add(MeasurementKind::PlaneMean)
        .add(MeasurementKind::IntensityIntegrated);
    for (const int32_t level : {0, 1}) {
        PipelineSpec responseOnly;
        responseOnly.then(response).analysisLevel(level);
        const ts::Image planes = ts::runEager(scene, responseOnly, 128, 1);
        PipelineSpec spec;
        spec.then(response)
            .then(makeLocalMaxima(LocalMaximaParameters().minimumValue(10.0).measurements(selection)))
            .analysisLevel(level);
        const std::vector<ObjectRecord> objects = ts::runEagerObjects(scene, spec, 128, 1);
        ASSERT_EQ(objects.size(), 1u) << level;
        const ObjectRecord& seed = objects[0];
        const int64_t scale = level == 0 ? 1 : 2;
        EXPECT_EQ(seed.layer(), ts::objectsLayer());
        EXPECT_EQ(seed.boundingBox(), (Rect64{30 * scale, 33 * scale, scale, scale})) << level;
        EXPECT_EQ(seed.geometry().ringCount(), 1);
        EXPECT_EQ(measurement(seed, "area"), static_cast<double>(scale * scale));
        EXPECT_EQ(measurement(seed, "centroid.x"), 30.5 * static_cast<double>(scale));
        EXPECT_EQ(measurement(seed, "centroid.y"), 33.5 * static_cast<double>(scale));
        EXPECT_EQ(measurement(seed, "plane.0.mean"), planes.at(0, 30, 33));
        EXPECT_GT(measurement(seed, "plane.0.mean"), 45.0);
        EXPECT_EQ(measurement(seed, "plane.1.mean"), 3.0);
        // Integrated over the pixel's level-0 area: planes 0 and 1, and the scene channel of plane 1.
        const auto pixelArea = static_cast<double>(scale * scale);
        EXPECT_EQ(measurement(seed, "plane.0.integrated"), measurement(seed, "plane.0.mean") * pixelArea);
        EXPECT_EQ(measurement(seed, "plane.1.integrated"), 3.0 * pixelArea);
        EXPECT_EQ(measurement(seed, "intensity.0.integrated"), blob(30, 33) * pixelArea);
        EXPECT_EQ(seed.measurements().count(), 8) << "only the selected kinds";
    }

    // A second plane's scene samples under the intensity kinds.
    selection.add(MeasurementKind::IntensityMean);
    const ts::DirectObjects two = ts::applyDirectObjects(
        *makeLocalMaxima(LocalMaximaParameters().measurements(selection)), {DataType::UInt16, DataType::Float32},
        {4, 7}, 32, 32, [](int32_t plane, int64_t x, int64_t y) {
            return plane == 1 ? static_cast<double>(x + 100 * y) : x == 31 && y == 12 ? 300.0 : 0.0;
        });
    EXPECT_TRUE(two.fragments.empty()) << "a pixel on the tile's edge is emitted whole";
    ASSERT_EQ(two.objects.size(), 1u);
    EXPECT_EQ(measurement(two.objects[0], "plane.0.mean"), 300.0);
    EXPECT_EQ(measurement(two.objects[0], "plane.1.mean"), 1231.0);
    EXPECT_EQ(measurement(two.objects[0], "intensity.7.mean"), 1231.0);
}

TEST(LocalMaxima, RestrictedRunEmitsTheInsideSeeds) {
    const Rect64 roi{50, 40, 80, 70};
    // The peak at (48, 60) lies 2 px outside and suppresses the one at (51, 60).
    const auto plane = [](int64_t x, int64_t y) {
        return x == 48 && y == 60 ? 2000.0 : x == 51 && y == 60 ? 1000.0 : noise(x, y);
    };
    const auto scene = sceneOf(200, 160, plane);
    PipelineSpec spec;
    spec.then(localMaxima(5, 0.0));
    std::vector<ObjectRecord> inside;
    for (const ObjectRecord& object : ts::runEagerObjects(scene, spec, 512, 4)) {
        const Point64 a = object.geometry().anchor();
        if (a.x >= roi.x && a.x < roi.x + roi.width && a.y >= roi.y && a.y < roi.y + roi.height) {
            EXPECT_FALSE(a == (Point64{51, 60}));
            inside.push_back(object);
        }
    }
    ASSERT_GT(inside.size(), 20u);
    spec.restrictTo(roi);
    for (const int32_t tile : {512, 64}) {
        expectSameObjects(inside, ts::runEagerObjects(scene, spec, tile, 4), "tile " + std::to_string(tile));
    }
}

TEST(LocalMaxima, TilingInvariantAtThreeSizes) {
    constexpr int64_t kWidth = 300;
    constexpr int64_t kHeight = 260;
    // Peaks on the first column and row of a tile at each size.
    const auto plane = [](int64_t x, int64_t y) {
        return (x == 64 && y == 41) || (x == 171 && y == 100) || (x == 257 && y == 257) ? 1000.0 : noise(x, y);
    };
    const auto scene = sceneOf(kWidth, kHeight, plane);
    // With the negative floor the pixels beyond the level, which read as 0, would show.
    const std::vector<std::pair<int32_t, double>> settings{{5, 0.0}, {2, -15.0}, {40, -15.0}};
    for (const auto& [distance, floor] : settings) {
        const std::string label = "distance " + std::to_string(distance);
        PipelineSpec spec;
        spec.then(localMaxima(distance, floor));
        const ts::EagerRun reference = ts::runEagerAll(scene, spec, 512, 1);
        const auto expected = maximaByDefinition(plane, kWidth, kHeight, distance, floor);
        EXPECT_EQ(anchorSet(reference.objects), expected) << label;
        EXPECT_EQ(expected.count({41, 64}), 1u) << label;
        EXPECT_EQ(expected.count({100, 171}), 1u) << label;
        EXPECT_EQ(expected.count({257, 257}), 1u) << label;
        for (const int32_t tile : {64, 100, 257}) {
            const std::string where = label + ", tile " + std::to_string(tile);
            const ts::EagerRun tiled = ts::runEagerAll(scene, spec, tile, 4);
            expectSameObjects(reference.objects, tiled.objects, where);
            const ts::CountedRun counted = ts::runEagerCounted(scene, spec, tile, 4);
            EXPECT_EQ(counted.truncatedObjects, 0) << where;
            EXPECT_EQ(counted.droppedPixels, 0) << where;
            // A label at each maximum, distinct within its tile, and 0 elsewhere.
            ASSERT_EQ(tiled.raster.types, (std::vector<DataType>{DataType::Int32}));
            std::set<std::pair<int64_t, int64_t>> labels; // (tile, label)
            for (int64_t y = 0; y < kHeight; ++y) {
                for (int64_t x = 0; x < kWidth; ++x) {
                    const auto value = static_cast<int64_t>(tiled.raster.at(0, x, y));
                    ASSERT_EQ(value > 0, expected.count({y, x}) == 1) << where << " at " << x << "," << y;
                    if (value > 0) {
                        EXPECT_TRUE(labels.emplace(y / tile * 1000 + x / tile, value).second) << where;
                    }
                }
            }
        }
    }

    // A maximum in each corner of a tile is a finished object, never a seam fragment.
    const auto corners = [](int64_t x, int64_t y) { return x % 31 == 0 && y % 31 == 0 ? 7.0 : 0.0; };
    EXPECT_EQ(anchorsOn(localMaxima(5, 0.0), 32, corners), (std::vector<Point64>{{0, 0}, {31, 0}, {0, 31}, {31, 31}}));
}
