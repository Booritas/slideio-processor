// Requirements: UR-SPA-1, UR-STG-14
// The geometry of the rule object.neighbours: the edge distance between two polygons, the
// distance between two boxes, and the unrounded centroid shared with the measurements.
#include <algorithm/detail/polygon_centroid.hpp>
#include <workspace/rules/detail/polygon_distance.hpp>

#include <slideio/processor/core/geometry.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

using namespace slideio::processor;
using detail::boxDistance;
using detail::centroidOf;
using detail::edgeDistance;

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

Polygon square(int64_t x0, int64_t y0, int64_t x1, int64_t y1) { return outline(squareRing(x0, y0, x1, y1)); }

Polygon withHole(const std::vector<Point64>& outer, const std::vector<Point64>& hole) {
    Polygon polygon = outline(outer);
    addRing(polygon, hole, true);
    return polygon;
}

} // namespace

TEST(PolygonDistance, SeparatedSquares) {
    EXPECT_DOUBLE_EQ(edgeDistance(square(0, 0, 10, 10), square(13, 0, 23, 10)), 3.0);
}

TEST(PolygonDistance, DiagonalCorners) {
    EXPECT_DOUBLE_EQ(edgeDistance(square(0, 0, 10, 10), square(13, 13, 20, 20)), std::sqrt(18.0));
}

TEST(PolygonDistance, SharedEdgeIsZero) {
    EXPECT_EQ(edgeDistance(square(0, 0, 10, 10), square(10, 0, 20, 10)), 0.0);
}

TEST(PolygonDistance, SharedVertexIsZero) {
    EXPECT_EQ(edgeDistance(square(0, 0, 10, 10), square(10, 10, 20, 20)), 0.0);
}

TEST(PolygonDistance, ContainedIsZero) {
    EXPECT_EQ(edgeDistance(square(0, 0, 20, 20), square(5, 5, 10, 10)), 0.0);
    EXPECT_EQ(edgeDistance(square(5, 5, 10, 10), square(0, 0, 20, 20)), 0.0);
}

TEST(PolygonDistance, CrossingIsZero) {
    EXPECT_EQ(edgeDistance(square(0, 0, 10, 10), square(5, 5, 15, 15)), 0.0);
}

TEST(PolygonDistance, SpikeThroughASideIsZero) {
    // The spike enters by the right side and leaves by the left one: no vertex of either
    // polygon is inside the other, so only the segment intersection sees it.
    EXPECT_EQ(edgeDistance(square(0, 0, 10, 10), outline({{12, 4}, {12, 6}, {-2, 5}})), 0.0);
}

TEST(PolygonDistance, InsideAHoleMeasuresToTheHole) {
    const Polygon ring = withHole(squareRing(0, 0, 30, 30), squareRing(10, 10, 20, 20));
    EXPECT_DOUBLE_EQ(edgeDistance(ring, square(13, 13, 17, 17)), 3.0);
    // Touching the hole's edge from inside the hole.
    EXPECT_EQ(edgeDistance(ring, square(10, 13, 17, 17)), 0.0);
}

TEST(PolygonDistance, VertexJustOutsideADiagonalEdge) {
    // (6,6) is outside x + y = 10 by 2 / sqrt(2).
    const Polygon triangle = outline({{0, 0}, {10, 0}, {0, 10}});
    EXPECT_DOUBLE_EQ(edgeDistance(triangle, square(6, 6, 16, 16)), std::sqrt(2.0));
    // (5,5) lies on it, between two vertices.
    EXPECT_EQ(edgeDistance(triangle, square(5, 5, 16, 16)), 0.0);
}

TEST(PolygonDistance, RayThroughAVertex) {
    // The line y = 10 meets the outline of this diamond at its corners (0,10) and (20,10) alone,
    // so the ray of a point on it passes through a vertex.
    const Polygon diamond = outline({{10, 0}, {20, 10}, {10, 20}, {0, 10}});
    // Inside: the square has both its corners on y = 10 inside, and their rays pass
    // through (20,10) once.
    EXPECT_EQ(edgeDistance(diamond, square(9, 10, 11, 12)), 0.0);
    EXPECT_EQ(edgeDistance(square(9, 10, 11, 12), diamond), 0.0);
    // Outside, to the left: the rays pass through both corners, and (0,10) is 3 from (-3,10).
    EXPECT_DOUBLE_EQ(edgeDistance(diamond, square(-6, 10, -3, 12)), 3.0);
    // Level with the top corner alone, (10,0): 5 from (5,0) to it, but (5,0) is nearer the side
    // x + y = 10, by 5 / sqrt(2).
    EXPECT_DOUBLE_EQ(edgeDistance(diamond, square(2, -3, 5, 0)), std::sqrt(12.5));
}

TEST(PolygonDistance, OrientationDoesNotMatter) {
    const auto reversed = [](std::vector<Point64> ring) {
        std::reverse(ring.begin(), ring.end());
        return ring;
    };
    const Polygon outer = outline(reversed(squareRing(0, 0, 20, 20)));
    EXPECT_EQ(edgeDistance(outer, square(5, 5, 10, 10)), 0.0);
    EXPECT_DOUBLE_EQ(edgeDistance(outer, square(23, 0, 30, 10)), 3.0);
    // Both rings reversed, and the hole alone.
    const Polygon inner = square(13, 13, 17, 17);
    const std::vector<Point64> hole = reversed(squareRing(10, 10, 20, 20));
    EXPECT_DOUBLE_EQ(edgeDistance(withHole(reversed(squareRing(0, 0, 30, 30)), hole), inner), 3.0);
    EXPECT_DOUBLE_EQ(edgeDistance(withHole(squareRing(0, 0, 30, 30), hole), inner), 3.0);
}

TEST(PolygonDistance, Symmetric) {
    const Polygon base = square(0, 0, 10, 10);
    const Polygon ring = withHole(squareRing(0, 0, 30, 30), squareRing(10, 10, 20, 20));
    const Polygon triangle = outline({{0, 0}, {10, 0}, {0, 10}});
    struct Scene {
        std::string name;
        Polygon a;
        Polygon b;
    };
    const std::vector<Scene> scenes = {
        {"separated", base, square(13, 0, 23, 10)},
        {"diagonal", base, square(13, 13, 20, 20)},
        {"shared edge", base, square(10, 0, 20, 10)},
        {"shared vertex", base, square(10, 10, 20, 20)},
        {"contained", square(0, 0, 20, 20), square(5, 5, 10, 10)},
        {"crossing", base, square(5, 5, 15, 15)},
        {"spike", base, outline({{12, 4}, {12, 6}, {-2, 5}})},
        {"in a hole", ring, square(13, 13, 17, 17)},
        {"outside a diagonal edge", triangle, square(6, 6, 16, 16)},
    };
    for (const Scene& scene : scenes) {
        EXPECT_EQ(edgeDistance(scene.a, scene.b), edgeDistance(scene.b, scene.a)) << scene.name;
    }
}

TEST(PolygonDistance, BoxDistance) {
    const Rect64 box{0, 0, 10, 10};
    EXPECT_EQ(boxDistance(box, Rect64{5, 5, 10, 10}), 0.0);
    EXPECT_EQ(boxDistance(box, Rect64{10, 0, 10, 10}), 0.0);
    EXPECT_EQ(boxDistance(box, Rect64{10, 10, 10, 10}), 0.0);
    EXPECT_DOUBLE_EQ(boxDistance(box, Rect64{13, 0, 10, 10}), 3.0);
    EXPECT_DOUBLE_EQ(boxDistance(Rect64{13, 0, 10, 10}, box), 3.0);
    EXPECT_DOUBLE_EQ(boxDistance(box, Rect64{0, 14, 10, 10}), 4.0);
    EXPECT_DOUBLE_EQ(boxDistance(box, Rect64{13, 13, 7, 7}), std::sqrt(18.0));
    EXPECT_DOUBLE_EQ(boxDistance(Rect64{13, 13, 7, 7}, box), std::sqrt(18.0));
}

TEST(PolygonDistance, CentroidOfMatchesMeasurementFinish) {
    double cx = 0.0;
    double cy = 0.0;
    // Odd sides: the centroid is not rounded.
    centroidOf(square(10, 20, 15, 27), cx, cy);
    EXPECT_EQ(cx, 12.5);
    EXPECT_EQ(cy, 23.5);
    // An L of two parts of area 200: 20 x 10 centred on (10, 5) and 10 x 20 centred on
    // (5, 20), so the centroid is (7.5, 12.5).
    centroidOf(outline({{0, 0}, {20, 0}, {20, 10}, {10, 10}, {10, 30}, {0, 30}}), cx, cy);
    EXPECT_DOUBLE_EQ(cx, 7.5);
    EXPECT_DOUBLE_EQ(cy, 12.5);
}
