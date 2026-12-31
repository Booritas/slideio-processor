// Requirements: UR-SPA-2
// The geometry of the rule object.relate: a region's rings under a segment grid, and the
// distances of an outline and of a point to them.
#include <workspace/rules/detail/region_index.hpp>

#include <slideio/processor/core/geometry.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <random>
#include <vector>

using namespace slideio::processor;
using detail::outlineDistance;
using detail::pointDistance;

namespace {

void addRing(Polygon& polygon, const std::vector<Point64>& points, bool isHole) {
    polygon.addRing(points.data(), static_cast<int64_t>(points.size()), isHole);
}

std::vector<Point64> squareRing(int64_t x0, int64_t y0, int64_t x1, int64_t y1) {
    return {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}};
}

Polygon outline(const std::vector<Point64>& points) {
    Polygon polygon;
    addRing(polygon, points, false);
    return polygon;
}

Polygon square(int64_t x0, int64_t y0, int64_t x1, int64_t y1) {
    return outline(squareRing(x0, y0, x1, y1));
}

Polygon withHole(const std::vector<Point64>& outer, const std::vector<Point64>& hole) {
    Polygon polygon = outline(outer);
    addRing(polygon, hole, true);
    return polygon;
}

// The region of the hand-made cases: 100 x 100 with a hole of 20 x 20 in its middle.
Polygon holedRegion() { return withHole(squareRing(0, 0, 100, 100), squareRing(40, 40, 60, 60)); }

// The reference: every segment against every segment, written apart from the library's own
// arithmetic (a clamped projection, and an integer orientation test).
using Rings = std::vector<std::vector<Point64>>;

double referencePoint(double x, double y, Point64 p, Point64 q) {
    const double px = static_cast<double>(p.x);
    const double py = static_cast<double>(p.y);
    const double dx = static_cast<double>(q.x) - px;
    const double dy = static_cast<double>(q.y) - py;
    const double squaredLength = dx * dx + dy * dy;
    double t = 0.0;
    if (squaredLength > 0.0) {
        t = std::min(1.0, std::max(0.0, ((x - px) * dx + (y - py) * dy) / squaredLength));
    }
    return std::hypot(x - (px + t * dx), y - (py + t * dy));
}

int orientation(Point64 a, Point64 b, Point64 c) {
    const int64_t cross = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
    return cross > 0 ? 1 : (cross < 0 ? -1 : 0);
}

double referenceSegment(Point64 a, Point64 b, Point64 p, Point64 q) {
    if (orientation(a, b, p) * orientation(a, b, q) < 0 &&
        orientation(p, q, a) * orientation(p, q, b) < 0) {
        return 0.0;
    }
    const auto toPoint = [](Point64 v, Point64 from, Point64 to) {
        return referencePoint(static_cast<double>(v.x), static_cast<double>(v.y), from, to);
    };
    return std::min({toPoint(a, p, q), toPoint(b, p, q), toPoint(p, a, b), toPoint(q, a, b)});
}

double referencePointDistance(double x, double y, const Rings& region) {
    double smallest = std::numeric_limits<double>::infinity();
    for (const std::vector<Point64>& ring : region) {
        for (size_t i = 0; i < ring.size(); ++i) {
            const Point64 next = ring[(i + 1) % ring.size()];
            smallest = std::min(smallest, referencePoint(x, y, ring[i], next));
        }
    }
    return smallest;
}

double referenceOutlineDistance(const std::vector<Point64>& object, const Rings& region) {
    double smallest = std::numeric_limits<double>::infinity();
    for (const std::vector<Point64>& ring : region) {
        for (size_t i = 0; i < ring.size(); ++i) {
            const Point64 next = ring[(i + 1) % ring.size()];
            for (size_t k = 0; k < object.size(); ++k) {
                const Point64 objectNext = object[(k + 1) % object.size()];
                smallest =
                    std::min(smallest, referenceSegment(object[k], objectNext, ring[i], next));
            }
        }
    }
    return smallest;
}

// The engine alone, not the standard distributions: its sequence is the same on every
// platform, theirs is not.
class Random {
public:
    explicit Random(uint32_t seed) : engine_(seed) {}
    // An integer of [low, high].
    int64_t between(int64_t low, int64_t high) {
        return low + static_cast<int64_t>(engine_()) % (high - low + 1);
    }

private:
    std::mt19937 engine_;
};

constexpr double kPi = 3.14159265358979323846;

// A ring around the origin whose radius varies by up to jitter percent from vertex to vertex.
std::vector<Point64> randomRing(Random& random, int64_t vertices, int64_t radius, int64_t jitter) {
    std::vector<Point64> ring;
    for (int64_t i = 0; i < vertices; ++i) {
        const double angle = 2.0 * kPi * static_cast<double>(i) / static_cast<double>(vertices);
        const double r = static_cast<double>(radius * random.between(100 - jitter, 100)) / 100.0;
        ring.push_back({std::llround(r * std::cos(angle)), std::llround(r * std::sin(angle))});
    }
    return ring;
}

} // namespace

TEST(RegionIndex, ReportsItsBoxAndSegments) {
    const detail::RegionIndex index(holedRegion());
    EXPECT_EQ(index.boundingBox(), (Rect64{0, 0, 100, 100}));
    // Four sides of the outer ring and four of the hole.
    EXPECT_EQ(index.segmentCount(), 8);
}

TEST(RegionIndex, OutlineOfAnInnerSquareIsTheGap) {
    // The square's left side x = 10 is 10 from the region's x = 0.
    const detail::RegionIndex index(square(0, 0, 100, 100));
    EXPECT_DOUBLE_EQ(outlineDistance(square(10, 10, 20, 20), index), 10.0);
}

TEST(RegionIndex, AHoleRingCounts) {
    const detail::RegionIndex index(holedRegion());
    // In the hole: x = 45 is 5 from the hole's x = 40.
    EXPECT_DOUBLE_EQ(outlineDistance(square(45, 45, 55, 55), index), 5.0);
    // The outer ring is at 10; the hole's corner (40,40) is sqrt(800) from (20,20).
    EXPECT_DOUBLE_EQ(outlineDistance(square(10, 10, 20, 20), index), 10.0);
    // Nearer the hole: x = 35 is 5 from x = 40, and x = 25 is 25 from x = 0.
    EXPECT_DOUBLE_EQ(outlineDistance(square(25, 45, 35, 55), index), 5.0);
}

TEST(RegionIndex, TouchingAndCrossingGiveZero) {
    const detail::RegionIndex index(square(0, 0, 100, 100));
    // x = 100 runs between x = 94 and x = 104.
    EXPECT_EQ(outlineDistance(square(94, 10, 104, 20), index), 0.0);
    // The corner (0,0) is common.
    EXPECT_EQ(outlineDistance(square(0, 0, 10, 10), index), 0.0);
}

TEST(RegionIndex, AnOutlineAroundTheRegionIsTheGap) {
    // No containment test: x = -30 is 30 from x = 0.
    const detail::RegionIndex index(holedRegion());
    EXPECT_DOUBLE_EQ(outlineDistance(square(-30, -40, 150, 160), index), 30.0);
}

TEST(RegionIndex, OutlineOutsideTheBox) {
    const detail::RegionIndex index(holedRegion());
    // Corner (103,104) to corner (100,100): 3, 4, 5.
    EXPECT_DOUBLE_EQ(outlineDistance(square(103, 104, 110, 110), index), 5.0);
    // Far to the left: x = -1000000 to x = 0.
    EXPECT_DOUBLE_EQ(outlineDistance(square(-1000010, 45, -1000000, 55), index), 1000000.0);
}

TEST(RegionIndex, PointDistanceToTheNearestRing) {
    const detail::RegionIndex index(holedRegion());
    EXPECT_DOUBLE_EQ(pointDistance(15.0, 15.0, index), 15.0);  // to x = 0
    EXPECT_DOUBLE_EQ(pointDistance(50.0, 50.0, index), 10.0);  // to the hole's x = 40
    EXPECT_DOUBLE_EQ(pointDistance(125.0, 45.0, index), 25.0); // to x = 100
    EXPECT_DOUBLE_EQ(pointDistance(12.5, 50.0, index), 12.5);  // a point off the lattice
    EXPECT_EQ(pointDistance(100.0, 30.0, index), 0.0);         // on the outline
}

TEST(RegionIndex, AnEmptyPolygonIsInfinitelyFar) {
    const double infinity = std::numeric_limits<double>::infinity();
    const detail::RegionIndex empty{Polygon()};
    EXPECT_EQ(empty.segmentCount(), 0);
    EXPECT_EQ(outlineDistance(square(0, 0, 10, 10), empty), infinity);
    EXPECT_EQ(pointDistance(0.0, 0.0, empty), infinity);
    EXPECT_EQ(outlineDistance(Polygon(), detail::RegionIndex(square(0, 0, 10, 10))), infinity);
}

TEST(RegionIndex, AgreesWithBruteForceOnRandomPolygons) {
    Random random(20261231u);
    for (int region = 0; region < 200; ++region) {
        const int64_t vertices = random.between(20, 2000);
        const int64_t radius = random.between(200, 5000);
        // From a smooth outline of short segments to spikes as long as the radius.
        const int64_t jitter = random.between(0, 3) * 30;
        Rings rings = {randomRing(random, vertices, radius, jitter)};
        Polygon polygon = outline(rings[0]);
        if (region % 2 == 1) {
            rings.push_back(randomRing(random, 20, radius / 4, 20));
            addRing(polygon, rings[1], true);
        }
        const detail::RegionIndex index(polygon);
        for (int query = 0; query < 50; ++query) {
            // Inside, across and outside the region, up to one radius beyond it.
            const int64_t x = random.between(-2 * radius, 2 * radius);
            const int64_t y = random.between(-2 * radius, 2 * radius);
            const int64_t side = random.between(1, 30);
            const std::vector<Point64> object = squareRing(x, y, x + side, y + side);
            ASSERT_NEAR(outlineDistance(outline(object), index),
                        referenceOutlineDistance(object, rings), 1e-9)
                << "region " << region << ", query " << query;
            const double cx = static_cast<double>(x) + static_cast<double>(side) / 2.0;
            const double cy = static_cast<double>(y) + static_cast<double>(side) / 2.0;
            ASSERT_NEAR(pointDistance(cx, cy, index), referencePointDistance(cx, cy, rings), 1e-9)
                << "region " << region << ", query " << query;
        }
    }
}

TEST(RegionIndex, AThousandQueriesAgainstAHundredThousandSegmentsFinishFast) {
    constexpr int64_t kVertices = 100000;
    constexpr double kRadius = 50000.0;
    // How far the region's outline is from the circle, at most. A vertex is rounded to the
    // lattice, by at most sqrt(0.5) = 0.70711. A chord of the exact vertices is within the
    // sagitta R (1 - cos(pi / n)) = 50000 * 4.93e-10 = 0.000025 of its arc, and rounding the two
    // ends moves no point of it by more than it moves an end. The sum is below 0.7072, both
    // from the outline to the circle and back, so a distance to the one is within 0.7072 of
    // the distance to the other.
    constexpr double kTolerance = 0.7072;
    Random random(1u);
    const detail::RegionIndex index(
        outline(randomRing(random, kVertices, static_cast<int64_t>(kRadius), 0)));
    ASSERT_EQ(index.segmentCount(), kVertices);

    for (int i = 0; i < 1000; ++i) {
        // A square of side 10 whose centre is 20 to 69 from the circle, inside it and outside
        // in turn: its corners are 7.08 from its centre at most, so it never touches.
        const bool inside = i % 2 == 0;
        const double angle = 2.0 * kPi * static_cast<double>(i) / 1000.0;
        const double offset = static_cast<double>(20 + i % 50);
        const double r = inside ? kRadius - offset : kRadius + offset;
        const int64_t x = std::llround(r * std::cos(angle));
        const int64_t y = std::llround(r * std::sin(angle));
        const double cx = static_cast<double>(x);
        const double cy = static_cast<double>(y);
        // Inside, the point of the square nearest the circle is the one farthest from the
        // origin, a corner. Outside, it is the one nearest the origin.
        const double expected =
            inside ? kRadius - std::hypot(std::abs(cx) + 5.0, std::abs(cy) + 5.0)
                   : std::hypot(std::max(0.0, std::abs(cx) - 5.0),
                                std::max(0.0, std::abs(cy) - 5.0)) -
                         kRadius;
        const Polygon object = square(x - 5, y - 5, x + 5, y + 5);
        ASSERT_NEAR(outlineDistance(object, index), expected, kTolerance) << i;
        ASSERT_NEAR(pointDistance(cx, cy, index), std::abs(kRadius - std::hypot(cx, cy)),
                    kTolerance)
            << i;
    }
    // The farthest a query can be from the outline inside it: the middle.
    EXPECT_NEAR(pointDistance(0.0, 0.0, index), kRadius, kTolerance);
    EXPECT_NEAR(outlineDistance(square(-5, -5, 5, 5), index), kRadius - std::sqrt(50.0), kTolerance);
}
