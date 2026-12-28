// Requirements: UR-SEG-4, UR-SEG-5, UR-SEG-6, UR-SEG-7, UR-SEG-11
#include <slideio/processor/algorithm/measure/measure.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/measurement.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/pipeline/operation.hpp>
#include <slideio/processor/pipeline/standard_measurements.hpp>

#include <detail/measurement_finish.hpp>
#include <algorithm/support/polygon_validity.hpp>
#include <pipeline/test_support/synthetic_scene.hpp>

#include <slideio/slideio/scene.hpp>

#include <gtest/gtest.h>

#include <cstdint>
#include <cmath>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace slideio::processor;
namespace ts = slideio::processor::testing_support;

namespace {

const std::vector<std::string> kGeometricNames = {"area",          "perimeter",     "centroid.x",
                                                  "centroid.y",    "boundingBox.x", "boundingBox.y",
                                                  "boundingBox.width", "boundingBox.height"};
const std::vector<std::string> kIntensityNames = {"intensity.3.mean", "intensity.3.stddev", "intensity.3.min",
                                                  "intensity.3.max"};

void addBox(Polygon& polygon, int64_t x, int64_t y, int64_t w, int64_t h, bool hole) {
    // Outer rings clockwise on screen (positive), holes the other way.
    std::vector<Point64> ring = {{x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}};
    if (hole) {
        std::swap(ring[1], ring[3]);
    }
    polygon.addRing(ring.data(), static_cast<int64_t>(ring.size()), hole);
}

// A record as the framework hands it to finishObject(): the polygon with the
// standard measurements over it and one intensity partial on channel 3.
ObjectRecord recordOf(const Polygon& polygon) {
    ObjectRecord record;
    record.setGeometry(polygon);
    record.setLayer(LayerId(1));
    const IntensityPartial partial{4, 20.0, 110.0, 2.0, 8.0, 3};
    applyStandardMeasurements(polygon, &partial, 1, record.measurements());
    return record;
}

ObjectRecord rectangleRecord() {
    Polygon polygon;
    addBox(polygon, 10, 20, 2, 4, false);
    return recordOf(polygon);
}

ObjectRecord squareWithHoleRecord() {
    Polygon polygon;
    addBox(polygon, 0, 0, 6, 6, false);
    addBox(polygon, 2, 2, 2, 2, true);
    return recordOf(polygon);
}

bool has(const ObjectRecord& record, const std::string& name) {
    Measurement m;
    return record.measurements().find(name.c_str(), m);
}

double value(const ObjectRecord& record, const std::string& name) {
    Measurement m;
    return record.measurements().find(name.c_str(), m) ? m.value() : std::numeric_limits<double>::quiet_NaN();
}

MeasurementUnit unit(const ObjectRecord& record, const std::string& name) {
    Measurement m;
    record.measurements().find(name.c_str(), m);
    return m.unit();
}

const ObjectFinishContext kUncalibrated{0.0, 0};
const ObjectFinishContext kHalfMicron{0.5, 0};

std::shared_ptr<slideio::Scene> sceneWith(double resolutionX, double resolutionY) {
    auto source = std::make_shared<ts::SyntheticSource>(
        std::vector<ts::SyntheticLevel>{{64, 48, 0, 0}}, std::vector<slideio::DataType>{slideio::DataType::DT_Byte},
        [](int, int64_t, int64_t) { return 0.0; });
    source->setResolution(resolutionX, resolutionY);
    return ts::makeSyntheticScene(source);
}

} // namespace

TEST(MeasurementFinish, CalibratedNamesAtHalfMicron) {
    const detail::MeasurementPlan plan(MeasurementSelection::standard(), 0.0, 0.0, true);
    ObjectRecord record = rectangleRecord();
    ASSERT_TRUE(plan.finish(record, kHalfMicron));
    EXPECT_EQ(value(record, "area"), 8.0);
    EXPECT_EQ(value(record, "area.um2"), 2.0);
    EXPECT_EQ(unit(record, "area.um2"), MeasurementUnit::SquareMicrometres);
    EXPECT_EQ(value(record, "perimeter"), 12.0);
    EXPECT_EQ(value(record, "perimeter.um"), 6.0);
    EXPECT_EQ(unit(record, "perimeter.um"), MeasurementUnit::Micrometres);
    EXPECT_EQ(value(record, "centroid.x.um"), 5.5);
    EXPECT_EQ(value(record, "centroid.y.um"), 11.0);
    EXPECT_EQ(value(record, "boundingBox.width.um"), 1.0);
    EXPECT_EQ(value(record, "boundingBox.height.um"), 2.0);
    EXPECT_EQ(value(record, "boundingBox.x.um"), 5.0);
    EXPECT_EQ(value(record, "boundingBox.y.um"), 10.0);
}

TEST(MeasurementFinish, NoCalibratedNamesWhenThePixelSizeIsUnknown) {
    const detail::MeasurementPlan plan(MeasurementSelection::standard(), 0.0, 0.0, true);
    ObjectRecord record = rectangleRecord();
    ASSERT_TRUE(plan.finish(record, kUncalibrated));
    for (int32_t i = 0; i < record.measurements().count(); ++i) {
        const std::string name = record.measurements().at(i).name();
        EXPECT_EQ(name.find(".um"), std::string::npos) << name;
    }
    for (const std::string& name : kGeometricNames) {
        Measurement m;
        ASSERT_TRUE(record.measurements().find(name.c_str(), m)) << name;
        EXPECT_FALSE(m.isCalibrated()) << name;
    }
    for (const std::string& name : kIntensityNames) {
        EXPECT_TRUE(has(record, name)) << name;
    }
}

TEST(MeasurementFinish, CentroidAndBoundingBoxExact) {
    const detail::MeasurementPlan plan(MeasurementSelection::standard(), 0.0, 0.0, true);
    ObjectRecord record = rectangleRecord();
    ASSERT_TRUE(plan.finish(record, kUncalibrated));
    EXPECT_EQ(value(record, "centroid.x"), 11.0);
    EXPECT_EQ(value(record, "centroid.y"), 22.0);
    EXPECT_EQ(unit(record, "centroid.x"), MeasurementUnit::Pixels);
    EXPECT_EQ(value(record, "boundingBox.x"), 10.0);
    EXPECT_EQ(value(record, "boundingBox.y"), 20.0);
    EXPECT_EQ(value(record, "boundingBox.width"), 2.0);
    EXPECT_EQ(value(record, "boundingBox.height"), 4.0);
}

TEST(MeasurementFinish, CentroidExactFarFromTheOrigin) {
    // A long object at level-0 coordinates of a large slide: summed in slide
    // coordinates, the shoelace products leave double's exact integer range
    // and the centroid drifts by about 1e-10 pixels.
    Polygon polygon;
    addBox(polygon, 200000, 300000, 10001, 100001, false);
    ObjectRecord record = recordOf(polygon);
    const detail::MeasurementPlan plan(MeasurementSelection::geometryOnly(), 0.0, 0.0, true);
    ASSERT_TRUE(plan.finish(record, kUncalibrated));
    EXPECT_EQ(value(record, "centroid.x"), 205000.5);
    EXPECT_EQ(value(record, "centroid.y"), 350000.5);
}

TEST(MeasurementFinish, CentroidIsUnroundedAndHolesWeighNegatively) {
    // An L of three unit pixels: (0,0), (1,0), (0,1). Centroid (5/6, 5/6), which
    // Polygon::centroid() would round to (1, 1).
    Polygon polygon;
    const std::vector<Point64> ring = {{0, 0}, {2, 0}, {2, 1}, {1, 1}, {1, 2}, {0, 2}};
    polygon.addRing(ring.data(), static_cast<int64_t>(ring.size()), false);
    ObjectRecord record = recordOf(polygon);
    const detail::MeasurementPlan plan(MeasurementSelection::geometryOnly(), 0.0, 0.0, true);
    ASSERT_TRUE(plan.finish(record, kUncalibrated));
    EXPECT_DOUBLE_EQ(value(record, "centroid.x"), 5.0 / 6.0);
    EXPECT_DOUBLE_EQ(value(record, "centroid.y"), 5.0 / 6.0);

    // A 6 x 6 square with a 2 x 2 hole off-centre at (3, 1): the hole pulls the
    // centroid away from it. (36 * 3 - 4 * 4) / 32 = 2.875; (36 * 3 - 4 * 2) / 32 = 3.125.
    Polygon holed;
    addBox(holed, 0, 0, 6, 6, false);
    addBox(holed, 3, 1, 2, 2, true);
    ObjectRecord holedRecord = recordOf(holed);
    ASSERT_TRUE(plan.finish(holedRecord, kUncalibrated));
    EXPECT_EQ(value(holedRecord, "centroid.x"), 2.875);
    EXPECT_EQ(value(holedRecord, "centroid.y"), 3.125);
}

TEST(MeasurementFinish, UnselectedNamesAreRemoved) {
    MeasurementSelection selection;
    selection.add(MeasurementKind::Area).add(MeasurementKind::IntensityMean);
    const detail::MeasurementPlan plan(selection, 0.0, 0.0, true);
    ObjectRecord record = rectangleRecord();
    ASSERT_TRUE(plan.finish(record, kHalfMicron));
    EXPECT_TRUE(has(record, "area"));
    EXPECT_TRUE(has(record, "area.um2"));
    EXPECT_TRUE(has(record, "intensity.3.mean"));
    EXPECT_EQ(value(record, "intensity.3.mean"), 5.0);
    for (const char* name : {"perimeter", "perimeter.um", "centroid.x", "centroid.y.um", "boundingBox.x",
                             "boundingBox.height.um", "intensity.3.stddev", "intensity.3.min",
                             "intensity.3.max"}) {
        EXPECT_FALSE(has(record, name)) << name;
    }
    EXPECT_EQ(record.measurements().count(), 3);
}

TEST(MeasurementFinish, EmptySelectionKeepsNoMeasurement) {
    const detail::MeasurementPlan plan(MeasurementSelection(), 0.0, 0.0, true);
    ObjectRecord record = rectangleRecord();
    ASSERT_TRUE(plan.finish(record, kHalfMicron));
    EXPECT_EQ(record.measurements().count(), 0);
}

TEST(MeasurementFinish, AreaBoundsDiscard) {
    // The rectangle's area is 8.
    struct Case {
        double minimum;
        double maximum;
        bool kept;
    };
    for (const Case& c : {Case{9.0, 0.0, false}, Case{0.0, 7.0, false}, Case{8.0, 8.0, true},
                          Case{0.0, 0.0, true}, Case{7.5, 0.0, true}, Case{0.0, 8.5, true}}) {
        const detail::MeasurementPlan plan(MeasurementSelection::standard(), c.minimum, c.maximum, true);
        ObjectRecord record = rectangleRecord();
        EXPECT_EQ(plan.finish(record, kUncalibrated), c.kept) << c.minimum << " " << c.maximum;
    }
}

TEST(MeasurementFinish, AreaBoundsIgnoreTheSelection) {
    // Area need not be selected to be filtered on.
    const detail::MeasurementPlan plan(MeasurementSelection(), 9.0, 0.0, true);
    ObjectRecord record = rectangleRecord();
    EXPECT_FALSE(plan.finish(record, kUncalibrated));
}

TEST(MeasurementFinish, DroppingHolesRecomputesAreaAndPerimeter) {
    {
        const detail::MeasurementPlan plan(MeasurementSelection::standard(), 0.0, 0.0, true);
        ObjectRecord record = squareWithHoleRecord();
        ASSERT_TRUE(plan.finish(record, kUncalibrated));
        EXPECT_EQ(record.geometry().ringCount(), 2);
        EXPECT_EQ(value(record, "area"), 32.0);
        EXPECT_EQ(value(record, "perimeter"), 32.0);
    }
    {
        const detail::MeasurementPlan plan(MeasurementSelection::standard(), 0.0, 0.0, false);
        ObjectRecord record = squareWithHoleRecord();
        const Point64 anchor = record.geometry().anchor();
        ASSERT_TRUE(plan.finish(record, kHalfMicron));
        EXPECT_EQ(record.geometry().ringCount(), 1);
        EXPECT_FALSE(record.geometry().ringIsHole(0));
        EXPECT_EQ(record.geometry().anchor(), anchor);
        EXPECT_EQ(value(record, "area"), 36.0);
        EXPECT_EQ(value(record, "perimeter"), 24.0);
        EXPECT_EQ(value(record, "area.um2"), 9.0);
        EXPECT_EQ(value(record, "centroid.x"), 3.0);
        // Intensity stays over the object's own pixels.
        EXPECT_EQ(value(record, "intensity.3.mean"), 5.0);
    }
}

TEST(MeasurementFinish, AreaFilterSeesTheAreaWithoutHoles) {
    // 32 with the hole, 36 without: a minimum of 34 keeps it only once the hole is gone.
    const detail::MeasurementPlan keeping(MeasurementSelection::standard(), 34.0, 0.0, true);
    ObjectRecord withHole = squareWithHoleRecord();
    EXPECT_FALSE(keeping.finish(withHole, kUncalibrated));
    const detail::MeasurementPlan dropping(MeasurementSelection::standard(), 34.0, 0.0, false);
    ObjectRecord withoutHole = squareWithHoleRecord();
    EXPECT_TRUE(dropping.finish(withoutHole, kUncalibrated));
}

TEST(MeasurementSelectionTest, FactoriesAndCounts) {
    const MeasurementSelection empty;
    EXPECT_EQ(empty.count(), 0);
    EXPECT_FALSE(empty.contains(MeasurementKind::Area));

    const MeasurementSelection all = MeasurementSelection::standard();
    EXPECT_EQ(all.count(), 9);
    for (int32_t k = 0; k < 9; ++k) {
        EXPECT_TRUE(all.contains(static_cast<MeasurementKind>(k))) << k;
    }
    EXPECT_FALSE(all.contains(static_cast<MeasurementKind>(9)));
    EXPECT_FALSE(all.contains(static_cast<MeasurementKind>(-1)));

    const MeasurementSelection geometry = MeasurementSelection::geometryOnly();
    EXPECT_EQ(geometry.count(), 5);
    EXPECT_TRUE(geometry.contains(MeasurementKind::Shape));
    EXPECT_TRUE(geometry.contains(MeasurementKind::Area));
    EXPECT_TRUE(geometry.contains(MeasurementKind::Perimeter));
    EXPECT_TRUE(geometry.contains(MeasurementKind::Centroid));
    EXPECT_TRUE(geometry.contains(MeasurementKind::BoundingBox));
    EXPECT_FALSE(geometry.contains(MeasurementKind::IntensityMean));

    MeasurementSelection some;
    some.add(MeasurementKind::Centroid).add(MeasurementKind::Centroid).add(MeasurementKind::IntensityMax);
    EXPECT_EQ(some.count(), 2);
    EXPECT_EQ(some.addAll().count(), 11);
}

TEST(MeasurementSelectionTest, ShapeSpellingRoundTrips) {
    MeasurementSelection selection;
    ASSERT_TRUE(detail::parseMeasurementSelection("Shape", selection));
    EXPECT_TRUE(selection.contains(MeasurementKind::Shape));
    EXPECT_EQ(selection.count(), 1);
    EXPECT_EQ(detail::formatMeasurementSelection(MeasurementSelection::standard()),
              "Area,Perimeter,Centroid,BoundingBox,IntensityMean,IntensityStdDev,IntensityMin,IntensityMax,Shape");
}

TEST(MeasurementSelectionTest, PlaneMeanSpellingRoundTrips) {
    MeasurementSelection selection;
    ASSERT_TRUE(detail::parseMeasurementSelection("Area,PlaneMean", selection));
    EXPECT_TRUE(selection.contains(MeasurementKind::PlaneMean));
    EXPECT_EQ(selection.count(), 2);
    EXPECT_EQ(detail::formatMeasurementSelection(selection), "Area,PlaneMean");
    // Opt-in: neither factory selects it, so no existing output changes.
    EXPECT_FALSE(MeasurementSelection::standard().contains(MeasurementKind::PlaneMean));
    EXPECT_FALSE(MeasurementSelection::geometryOnly().contains(MeasurementKind::PlaneMean));
    EXPECT_TRUE(MeasurementSelection().addAll().contains(MeasurementKind::PlaneMean));
}

TEST(MeasurementSelectionTest, AddRefusesAValueThatIsNotAKind) {
    MeasurementSelection selection;
    selection.add(MeasurementKind::Area);
    EXPECT_THROW(selection.add(static_cast<MeasurementKind>(11)), InvalidArgumentError);
    EXPECT_THROW(selection.add(static_cast<MeasurementKind>(-1)), InvalidArgumentError);
    EXPECT_EQ(selection.count(), 1);
}

TEST(MeasurementSelectionTest, CopyAndMove) {
    MeasurementSelection original;
    original.add(MeasurementKind::Perimeter);
    MeasurementSelection copy(original);
    copy.add(MeasurementKind::Area);
    EXPECT_EQ(original.count(), 1);
    EXPECT_EQ(copy.count(), 2);

    MeasurementSelection assigned;
    assigned = copy;
    EXPECT_EQ(assigned.count(), 2);
    // Self-assignment through an alias, deliberately: the compiler flags a literal x = x.
    MeasurementSelection& same = assigned;
    assigned = same; // self-assignment keeps the selection
    EXPECT_EQ(assigned.count(), 2);

    MeasurementSelection moved(std::move(copy));
    EXPECT_EQ(moved.count(), 2);
    EXPECT_EQ(copy.count(), 0); // NOLINT(bugprone-use-after-move): moved-from is empty
    MeasurementSelection moveAssigned;
    moveAssigned = std::move(moved);
    EXPECT_TRUE(moveAssigned.contains(MeasurementKind::Area));
    EXPECT_EQ(moved.count(), 0); // NOLINT(bugprone-use-after-move)
    moved.add(MeasurementKind::IntensityMin);
    EXPECT_EQ(moved.count(), 1);
}

TEST(SceneCalibration, NullSceneIsUncalibrated) {
    EXPECT_FALSE(sceneIsCalibrated(nullptr));
    EXPECT_EQ(scenePixelSizeMicrons(nullptr), 0.0);
}

TEST(SceneCalibration, SameRuleAsTheRun) {
    // The resolutions tests/pipeline/test_pixel_size.cpp checks the run's rule with.
    EXPECT_DOUBLE_EQ(scenePixelSizeMicrons(sceneWith(0.25e-6, 0.25e-6)), 0.25);
    EXPECT_TRUE(sceneIsCalibrated(sceneWith(0.25e-6, 0.25e-6)));
    EXPECT_EQ(scenePixelSizeMicrons(sceneWith(0.0, 0.0)), 0.0);
    EXPECT_FALSE(sceneIsCalibrated(sceneWith(0.0, 0.0)));
    EXPECT_EQ(scenePixelSizeMicrons(sceneWith(0.25e-6, 0.5e-6)), 0.0);
    EXPECT_FALSE(sceneIsCalibrated(sceneWith(0.25e-6, 0.5e-6)));
    EXPECT_EQ(scenePixelSizeMicrons(sceneWith(0.25e-6, 0.0)), 0.0);
    EXPECT_EQ(scenePixelSizeMicrons(sceneWith(-0.25e-6, -0.25e-6)), 0.0);
    EXPECT_NEAR(scenePixelSizeMicrons(sceneWith(0.25e-6, 0.25e-6 * (1.0 + 5e-7))), 0.25 * (1.0 + 2.5e-7), 1e-12);
    EXPECT_EQ(scenePixelSizeMicrons(sceneWith(0.25e-6, 0.25e-6 * (1.0 + 5e-6))), 0.0);
}

namespace {

using Rings = std::vector<std::vector<Point64>>;

Rings ringsOf(const Polygon& polygon) {
    Rings rings;
    for (int32_t ring = 0; ring < polygon.ringCount(); ++ring) {
        std::vector<Point64> points(static_cast<size_t>(polygon.ringPointCount(ring)));
        polygon.ringPoints(ring, points.data(), static_cast<int64_t>(points.size()));
        rings.push_back(points);
    }
    return rings;
}

// An outer ring with a 40-step staircase for one edge, lying along the
// diagonal; every step vertex is within 0.71 of the line through the corners.
// @p holes are (x, y, side) squares well inside the region.
Polygon staircase(const std::vector<std::vector<int64_t>>& holes = {}) {
    std::vector<Point64> ring = {{0, 0}};
    for (int64_t i = 0; i < 40; ++i) {
        ring.push_back({i + 1, i});
        ring.push_back({i + 1, i + 1});
    }
    ring.push_back({0, 40});
    Polygon polygon;
    polygon.addRing(ring.data(), static_cast<int64_t>(ring.size()), false);
    for (const std::vector<int64_t>& h : holes) {
        addBox(polygon, h[0], h[1], h[2], h[2], true);
    }
    return polygon;
}

const ObjectFinishContext kUnitScale{0.0, 0, 1.0};

ObjectRecord boxRecord(int64_t x, int64_t y, int64_t w, int64_t h) {
    Polygon polygon;
    addBox(polygon, x, y, w, h, false);
    return recordOf(polygon);
}

bool sameRecords(const ObjectRecord& a, const ObjectRecord& b) {
    if (ringsOf(a.geometry()) != ringsOf(b.geometry()) || a.measurements().count() != b.measurements().count()) {
        return false;
    }
    for (int32_t i = 0; i < a.measurements().count(); ++i) {
        Measurement other;
        if (!b.measurements().find(a.measurements().at(i).name(), other) ||
            other.value() != a.measurements().at(i).value()) {
            return false;
        }
    }
    return true;
}

} // namespace

TEST(MeasurementFinish, DefaultOutlineRulesChangeNothing) {
    for (const bool keepHoles : {true, false}) {
        const detail::MeasurementPlan plain(MeasurementSelection::standard(), 0.0, 0.0, keepHoles);
        const detail::MeasurementPlan withRules(MeasurementSelection::standard(), 0.0, 0.0, keepHoles,
                                                detail::OutlineRules());
        for (ObjectRecord (*make)() : {&rectangleRecord, &squareWithHoleRecord}) {
            ObjectRecord a = make();
            ObjectRecord b = make();
            ASSERT_TRUE(plain.finish(a, kHalfMicron));
            ASSERT_TRUE(withRules.finish(b, kHalfMicron));
            EXPECT_TRUE(sameRecords(a, b)) << "keepHoles " << keepHoles;
        }
    }
}

TEST(MeasurementFinish, HoleBelowBoundRemovedEqualKept) {
    Polygon polygon;
    addBox(polygon, 0, 0, 100, 100, false);
    addBox(polygon, 10, 10, 3, 5, true);  // area 15
    addBox(polygon, 50, 50, 4, 4, true);  // area 16
    ObjectRecord record = recordOf(polygon);
    const detail::MeasurementPlan plan(MeasurementSelection::standard(), 0.0, 0.0, true,
                                       detail::OutlineRules{16, 0.0});
    ASSERT_TRUE(plan.finish(record, kUnitScale));
    ASSERT_EQ(record.geometry().ringCount(), 2);
    EXPECT_TRUE(record.geometry().ringIsHole(1));
    EXPECT_EQ(record.geometry().ringPointCount(1), 4);
    EXPECT_EQ(value(record, "area"), 10000.0 - 16.0);
    EXPECT_EQ(value(record, "perimeter"), record.geometry().perimeter());
}

TEST(MeasurementFinish, AllHolesRemovedThenSimplified) {
    const Polygon input = staircase({{5, 30, 2}, {10, 35, 2}});
    ObjectRecord record = recordOf(input);
    const detail::MeasurementPlan plan(MeasurementSelection::standard(), 0.0, 0.0, true,
                                       detail::OutlineRules{5, 1.0});
    ASSERT_TRUE(plan.finish(record, kUnitScale));
    const Polygon& out = record.geometry();
    ASSERT_EQ(out.ringCount(), 1);
    EXPECT_LT(out.ringPointCount(0), input.ringPointCount(0));
    std::string why;
    EXPECT_TRUE(testsupport::polygonIsValid(out, &why)) << why;
    EXPECT_EQ(out.anchor(), input.anchor());
    EXPECT_EQ(value(record, "area"), out.area());
    EXPECT_EQ(value(record, "perimeter"), out.perimeter());
}

TEST(MeasurementFinish, ToleranceUsesLevelScale) {
    const detail::MeasurementPlan coarse(MeasurementSelection::standard(), 0.0, 0.0, true,
                                         detail::OutlineRules{0, 0.25});
    const detail::MeasurementPlan level0(MeasurementSelection::standard(), 0.0, 0.0, true,
                                         detail::OutlineRules{0, 1.0});
    ObjectRecord a = recordOf(staircase());
    ObjectRecord b = recordOf(staircase());
    ASSERT_TRUE(coarse.finish(a, ObjectFinishContext{0.0, 1, 4.0}));
    ASSERT_TRUE(level0.finish(b, kUnitScale));
    EXPECT_EQ(ringsOf(a.geometry()), ringsOf(b.geometry()));
    EXPECT_LT(a.geometry().ringPointCount(0), staircase().ringPointCount(0));
    // At scale 1 the same 0.25 tolerance keeps the whole staircase.
    ObjectRecord c = recordOf(staircase());
    ASSERT_TRUE(coarse.finish(c, kUnitScale));
    EXPECT_EQ(c.geometry().ringPointCount(0), staircase().ringPointCount(0));
}

TEST(MeasurementFinish, RegionBoundIsMaxOfBoth) {
    const auto kept = [](double regionBound, int64_t holeBound) {
        const detail::MeasurementPlan plan(MeasurementSelection::standard(), regionBound, 0.0, true,
                                           detail::OutlineRules{holeBound, 0.0});
        ObjectRecord record = boxRecord(0, 0, 4, 20);  // area 80
        return plan.finish(record, kUnitScale);
    };
    EXPECT_FALSE(kept(50.0, 100));
    EXPECT_FALSE(kept(100.0, 50));
    EXPECT_TRUE(kept(50.0, 0));
    EXPECT_TRUE(kept(50.0, 70));   // both set, the 80 px^2 box clears both
    EXPECT_TRUE(kept(80.0, 80));   // both bounds are inclusive
}

TEST(MeasurementFinish, RegionBoundSeesTheAreaOnceHolesAreRemoved) {
    // 100 with the hole's 9 back, 91 as traced: a region bound of 95 keeps the
    // object only because the hole (below the hole bound of 10) is removed.
    const auto outerWithSmallHole = [] {
        Polygon polygon;
        addBox(polygon, 0, 0, 10, 10, false);
        addBox(polygon, 3, 3, 3, 3, true);
        return recordOf(polygon);
    };
    const detail::MeasurementPlan removing(MeasurementSelection::standard(), 95.0, 0.0, true,
                                           detail::OutlineRules{10, 0.0});
    ObjectRecord record = outerWithSmallHole();
    ASSERT_TRUE(removing.finish(record, kUnitScale));
    EXPECT_EQ(record.geometry().ringCount(), 1);
    EXPECT_EQ(value(record, "area"), 100.0);
    const detail::MeasurementPlan keepingHole(MeasurementSelection::standard(), 95.0, 0.0, true,
                                              detail::OutlineRules{9, 0.0});
    ObjectRecord withHole = outerWithSmallHole();
    EXPECT_FALSE(keepingHole.finish(withHole, kUnitScale));
}

TEST(MeasurementFinish, HoleBoundIsAppliedBeforeSimplification) {
    // A box whose top edge runs along a staircase cutting into the region: the
    // simplified outline has 20 more square pixels than the traced one. An
    // island of a removed hole is such an object; simplification must not lift
    // it past the hole bound that its hole was below.
    std::vector<Point64> ring = {{5, 5}};
    for (int64_t i = 0; i < 40; ++i) {
        ring.push_back({5 + i, 5 + i + 1});
        ring.push_back({5 + i + 1, 5 + i + 1});
    }
    ring.push_back({45, 100});
    ring.push_back({0, 100});
    ring.push_back({0, 5});
    Polygon polygon;
    polygon.addRing(ring.data(), static_cast<int64_t>(ring.size()), false);

    ObjectRecord simplifiedOnly = recordOf(polygon);
    const detail::MeasurementPlan simplifying(MeasurementSelection::standard(), 0.0, 0.0, true,
                                              detail::OutlineRules{0, 1.0});
    ASSERT_TRUE(simplifying.finish(simplifiedOnly, kUnitScale));
    const double traced = polygon.area();
    const double simplified = value(simplifiedOnly, "area");
    ASSERT_GT(simplified, traced);

    const auto finishWithHoleBound = [&](int64_t holeBound) {
        const detail::MeasurementPlan plan(MeasurementSelection::standard(), 0.0, 0.0, true,
                                           detail::OutlineRules{holeBound, 1.0});
        ObjectRecord record = recordOf(polygon);
        return plan.finish(record, kUnitScale);
    };
    const auto bound = static_cast<int64_t>(traced) + 1;  // above the traced area, within the simplified one
    ASSERT_LE(static_cast<double>(bound), simplified);
    EXPECT_FALSE(finishWithHoleBound(bound));
    EXPECT_TRUE(finishWithHoleBound(static_cast<int64_t>(traced)));  // inclusive at the traced area
}

TEST(MeasurementFinish, IslandDiscardedWithItsHole) {
    const auto outerWithHole = [] {
        Polygon polygon;
        addBox(polygon, 0, 0, 100, 100, false);
        addBox(polygon, 40, 40, 10, 10, true);
        return recordOf(polygon);
    };
    {
        const detail::MeasurementPlan plan(MeasurementSelection::standard(), 0.0, 0.0, true,
                                           detail::OutlineRules{101, 0.0});
        ObjectRecord parent = outerWithHole();
        ObjectRecord island = boxRecord(43, 43, 4, 4);
        ASSERT_TRUE(plan.finish(parent, kUnitScale));
        EXPECT_EQ(parent.geometry().ringCount(), 1);
        EXPECT_EQ(value(parent, "area"), 10000.0);
        EXPECT_FALSE(plan.finish(island, kUnitScale));
    }
    {
        // The bound is inclusive: a hole of exactly 100 stays.
        const detail::MeasurementPlan plan(MeasurementSelection::standard(), 0.0, 0.0, true,
                                           detail::OutlineRules{100, 0.0});
        ObjectRecord parent = outerWithHole();
        ASSERT_TRUE(plan.finish(parent, kUnitScale));
        EXPECT_EQ(parent.geometry().ringCount(), 2);
        EXPECT_EQ(value(parent, "area"), 9900.0);
    }
}

TEST(MeasurementFinish, IslandKeptWithItsHole) {
    Polygon polygon;
    addBox(polygon, 0, 0, 200, 200, false);
    addBox(polygon, 80, 80, 30, 30, true);
    ObjectRecord parent = recordOf(polygon);
    ObjectRecord island = boxRecord(89, 89, 12, 12);
    const detail::MeasurementPlan plan(MeasurementSelection::standard(), 0.0, 0.0, true,
                                       detail::OutlineRules{100, 0.0});
    ASSERT_TRUE(plan.finish(parent, kUnitScale));
    ASSERT_TRUE(plan.finish(island, kUnitScale));
    EXPECT_EQ(parent.geometry().ringCount(), 2);
    EXPECT_EQ(value(island, "area"), 144.0);
}

TEST(MeasurementFinish, MicrometreFormsFollowStoredGeometry) {
    const detail::MeasurementPlan plan(MeasurementSelection::standard(), 0.0, 0.0, true,
                                       detail::OutlineRules{0, 1.0});
    const Polygon input = staircase();
    ObjectRecord record = recordOf(input);
    ASSERT_TRUE(plan.finish(record, kHalfMicron));
    ASSERT_NE(record.geometry().area(), input.area());
    EXPECT_EQ(value(record, "area"), record.geometry().area());
    EXPECT_EQ(value(record, "area.um2"), value(record, "area") * 0.25);
    EXPECT_EQ(value(record, "perimeter.um"), value(record, "perimeter") * 0.5);
}

TEST(MeasurementFinish, BadLevelScaleThrows) {
    const detail::MeasurementPlan simplifying(MeasurementSelection::standard(), 0.0, 0.0, true,
                                              detail::OutlineRules{0, 1.0});
    for (const double scale : {0.0, -1.0, std::numeric_limits<double>::quiet_NaN()}) {
        ObjectRecord record = rectangleRecord();
        EXPECT_THROW(simplifying.finish(record, ObjectFinishContext{0.0, 0, scale}), InternalError) << scale;
    }
    const detail::MeasurementPlan plain(MeasurementSelection::standard(), 0.0, 0.0, true,
                                        detail::OutlineRules{0, 0.0});
    ObjectRecord record = rectangleRecord();
    EXPECT_NO_THROW(plain.finish(record, ObjectFinishContext{0.0, 0, 0.0}));
}

TEST(MeasurementFinish, ShapeOfARectangle) {
    const detail::MeasurementPlan plan(MeasurementSelection::standard(), 0.0, 0.0, true);
    ObjectRecord record = rectangleRecord(); // area 8, perimeter 12, box 2 x 4
    ASSERT_TRUE(plan.finish(record, kHalfMicron));
    EXPECT_DOUBLE_EQ(value(record, "compactness"), 12.0 / std::sqrt(8.0));
    EXPECT_DOUBLE_EQ(value(record, "smoothness"), 1.0);
    EXPECT_EQ(unit(record, "compactness"), MeasurementUnit::Dimensionless);
    EXPECT_EQ(unit(record, "smoothness"), MeasurementUnit::Dimensionless);
}

TEST(MeasurementFinish, ShapeOfASquareAndABar) {
    const detail::MeasurementPlan plan(MeasurementSelection::standard(), 0.0, 0.0, true);
    Polygon square; addBox(square, 0, 0, 10, 10, false);
    ObjectRecord s = recordOf(square);
    ASSERT_TRUE(plan.finish(s, kHalfMicron));
    EXPECT_DOUBLE_EQ(value(s, "compactness"), 4.0);
    EXPECT_DOUBLE_EQ(value(s, "smoothness"), 1.0);
    Polygon bar; addBox(bar, 0, 0, 1, 10, false);
    ObjectRecord b = recordOf(bar);
    ASSERT_TRUE(plan.finish(b, kHalfMicron));
    EXPECT_DOUBLE_EQ(value(b, "compactness"), 22.0 / std::sqrt(10.0));
    EXPECT_DOUBLE_EQ(value(b, "smoothness"), 1.0);
}

TEST(MeasurementFinish, ShapeCountsHoleRingsAndSubtractsHoleArea) {
    const detail::MeasurementPlan plan(MeasurementSelection::standard(), 0.0, 0.0, true);
    ObjectRecord record = squareWithHoleRecord(); // perimeter 24 + 8, area 36 - 4
    ASSERT_TRUE(plan.finish(record, kHalfMicron));
    EXPECT_DOUBLE_EQ(value(record, "compactness"), 32.0 / std::sqrt(32.0));
    EXPECT_DOUBLE_EQ(value(record, "smoothness"), 32.0 / 24.0);
}

TEST(MeasurementFinish, ShapeFollowsHoleRemoval) {
    const detail::MeasurementPlan plan(MeasurementSelection::standard(), 0.0, 0.0, false);
    ObjectRecord record = squareWithHoleRecord();
    ASSERT_TRUE(plan.finish(record, kHalfMicron));
    EXPECT_DOUBLE_EQ(value(record, "compactness"), 4.0);
    EXPECT_DOUBLE_EQ(value(record, "smoothness"), 1.0);
}

TEST(MeasurementFinish, ShapeIsUncalibrated) {
    const detail::MeasurementPlan plan(MeasurementSelection::standard(), 0.0, 0.0, true);
    ObjectRecord calibrated = rectangleRecord();
    ObjectRecord plain = rectangleRecord();
    ASSERT_TRUE(plan.finish(calibrated, kHalfMicron));
    ASSERT_TRUE(plan.finish(plain, kUncalibrated));
    EXPECT_EQ(value(calibrated, "compactness"), value(plain, "compactness"));
    EXPECT_EQ(value(calibrated, "smoothness"), value(plain, "smoothness"));
    EXPECT_FALSE(has(calibrated, "compactness.um"));
    EXPECT_FALSE(has(calibrated, "smoothness.um"));
}

TEST(MeasurementFinish, ShapeIsComputedWithoutItsInputsSelected) {
    MeasurementSelection selection;
    selection.add(MeasurementKind::Shape);
    const detail::MeasurementPlan plan(selection, 0.0, 0.0, true);
    ObjectRecord record = rectangleRecord();
    ASSERT_TRUE(plan.finish(record, kHalfMicron));
    EXPECT_EQ(record.measurements().count(), 2);
    EXPECT_DOUBLE_EQ(value(record, "compactness"), 12.0 / std::sqrt(8.0));
    EXPECT_DOUBLE_EQ(value(record, "smoothness"), 1.0);
    EXPECT_FALSE(has(record, "area"));
    EXPECT_FALSE(has(record, "boundingBox.width"));
}

TEST(MeasurementFinish, ShapeUnselectedRecordsNeither) {
    MeasurementSelection selection;
    selection.add(MeasurementKind::Area);
    const detail::MeasurementPlan plan(selection, 0.0, 0.0, true);
    ObjectRecord record = rectangleRecord();
    record.measurements().set("compactness", 9.0, MeasurementUnit::Dimensionless); // a stale value is removed
    ASSERT_TRUE(plan.finish(record, kHalfMicron));
    EXPECT_FALSE(has(record, "compactness"));
    EXPECT_FALSE(has(record, "smoothness"));
}

TEST(MeasurementFinish, ShapeOfADegenerateObjectIsUnset) {
    // A polygon whose rings enclose no area under the even-odd rule: an outer ring and
    // a hole on the same box (addRing accepts both; area 16 - 16 = 0, perimeter 32).
    // It has no shape: neither name is set and a stale value is removed, where a 0
    // would read as the most compact object possible to a threshold, and the box's
    // perimeter alone would still give a smoothness.
    Polygon polygon;
    addBox(polygon, 0, 0, 4, 4, false);
    addBox(polygon, 0, 0, 4, 4, true);
    ObjectRecord record = recordOf(polygon);
    record.measurements().set("compactness", 9.0, MeasurementUnit::Dimensionless);
    record.measurements().set("smoothness", 9.0, MeasurementUnit::Dimensionless);
    const detail::MeasurementPlan plan(MeasurementSelection::standard(), 0.0, 0.0, true);
    ASSERT_TRUE(plan.finish(record, kHalfMicron));
    EXPECT_TRUE(has(record, "area"));
    EXPECT_FALSE(has(record, "compactness"));
    EXPECT_FALSE(has(record, "smoothness"));
}

TEST(MeasurementFinish, PlaneMeanNamesAreRemovedWhenUnselected) {
    // A plane partial travels with channel -(plane + 1); plane 0 here, mean 2.5.
    const auto planeRecord = [] {
        Polygon polygon;
        addBox(polygon, 10, 20, 2, 4, false);
        ObjectRecord record;
        record.setGeometry(polygon);
        record.setLayer(LayerId(1));
        const IntensityPartial partials[] = {{4, 20.0, 110.0, 2.0, 8.0, 3}, {4, 10.0, 30.0, 1.0, 4.0, -1}};
        applyStandardMeasurements(polygon, partials, 2, record.measurements());
        return record;
    };
    ObjectRecord without = planeRecord();
    ASSERT_TRUE(has(without, "plane.0.mean"));
    MeasurementSelection standard = MeasurementSelection::standard();
    ASSERT_TRUE(detail::MeasurementPlan(standard, 0.0, 0.0, true).finish(without, kUncalibrated));
    EXPECT_FALSE(has(without, "plane.0.mean"));
    EXPECT_TRUE(has(without, "intensity.3.mean"));

    ObjectRecord with = planeRecord();
    standard.add(MeasurementKind::PlaneMean);
    ASSERT_TRUE(detail::MeasurementPlan(standard, 0.0, 0.0, true).finish(with, kUncalibrated));
    EXPECT_EQ(value(with, "plane.0.mean"), 2.5);
    EXPECT_EQ(unit(with, "plane.0.mean"), MeasurementUnit::Intensity);
    EXPECT_TRUE(has(with, "intensity.3.mean"));

    // PlaneMean alone keeps the plane mean and drops every intensity name.
    ObjectRecord alone = planeRecord();
    ASSERT_TRUE(detail::MeasurementPlan(MeasurementSelection().add(MeasurementKind::PlaneMean), 0.0, 0.0, true)
                    .finish(alone, kUncalibrated));
    EXPECT_EQ(value(alone, "plane.0.mean"), 2.5);
    EXPECT_EQ(alone.measurements().count(), 1);
}

TEST(MeasurementSelectionTest, IntensityIntegratedSpellingRoundTrips) {
    MeasurementSelection selection;
    ASSERT_TRUE(detail::parseMeasurementSelection("IntensityIntegrated,Area", selection));
    EXPECT_TRUE(selection.contains(MeasurementKind::IntensityIntegrated));
    EXPECT_EQ(selection.count(), 2);
    EXPECT_EQ(detail::formatMeasurementSelection(selection), "Area,IntensityIntegrated");
    // Opt-in: neither factory selects it, so no existing output changes.
    EXPECT_FALSE(MeasurementSelection::standard().contains(MeasurementKind::IntensityIntegrated));
    EXPECT_FALSE(MeasurementSelection::geometryOnly().contains(MeasurementKind::IntensityIntegrated));
    EXPECT_TRUE(MeasurementSelection().addAll().contains(MeasurementKind::IntensityIntegrated));
}
