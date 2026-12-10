// Requirements: UR-SEG-3, UR-SEG-5, UR-SEG-11
#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/core/measurement.hpp>
#include <slideio/processor/pipeline/operation.hpp>
#include <slideio/processor/pipeline/standard_measurements.hpp>

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

using namespace slideio::processor;

namespace {

Polygon square(int64_t x, int64_t y, int64_t side) {
    const std::vector<Point64> ring = {{x, y}, {x + side, y}, {x + side, y + side}, {x, y + side}};
    Polygon polygon;
    polygon.addRing(ring.data(), static_cast<int64_t>(ring.size()), false);
    return polygon;
}

bool has(const MeasurementSet& set, const char* name) {
    Measurement m;
    return set.find(name, m);
}

} // namespace

TEST(StandardMeasurements, NegativeChannelPartialSetsPlaneMeanOnly) {
    // Channel -1 is input plane 0; channel 2 is a scene channel beside it.
    const IntensityPartial partials[] = {{4, 10.0, 30.0, 1.0, 4.0, -1}, {2, 6.0, 20.0, 2.0, 4.0, 2},
                                         {3, 9.0, 27.0, 3.0, 3.0, -3}};
    MeasurementSet out;
    applyStandardMeasurements(square(0, 0, 10), partials, 3, out);
    Measurement m;
    ASSERT_TRUE(out.find("plane.0.mean", m));
    EXPECT_EQ(m.value(), 2.5);
    EXPECT_EQ(m.unit(), MeasurementUnit::Intensity);
    ASSERT_TRUE(out.find("plane.2.mean", m));
    EXPECT_EQ(m.value(), 3.0);
    for (const char* name : {"plane.0.stddev", "plane.0.min", "plane.0.max", "intensity.-1.mean",
                             "intensity.-3.mean"}) {
        EXPECT_FALSE(has(out, name)) << name;
    }
    ASSERT_TRUE(out.find("intensity.2.mean", m));
    EXPECT_EQ(m.value(), 3.0);
    // area, perimeter, four intensity.2.* and two plane means.
    EXPECT_EQ(out.count(), 8);

    // A plane partial with no sample adds nothing, as an intensity one does.
    const IntensityPartial empty{0, 0.0, 0.0, 0.0, 0.0, -1};
    MeasurementSet none;
    applyStandardMeasurements(square(0, 0, 10), &empty, 1, none);
    EXPECT_FALSE(has(none, "plane.0.mean"));
    EXPECT_EQ(none.count(), 2);
}
