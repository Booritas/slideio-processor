// Requirements: UR-SPA-4
// The geometry of the rule object.overlap: the pixels of a polygon as runs per row, their
// number, and the intersection and union of two such sets; and the cache of them.
#include "workspace/support/random_shapes.hpp"

#include <workspace/rules/detail/pixel_runs.hpp>
#include <workspace/rules/detail/pixels_cache.hpp>

#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/core/ids.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

using namespace slideio::processor;
using detail::intersectInto;
using detail::intersectionArea;
using detail::membershipRuns;
using detail::PixelRun;
using detail::RowRuns;
using detail::runsArea;
using detail::unionInto;
using testing_support::Outline;
using testing_support::RandomShapes;
using testing_support::rectangle;
using testing_support::Shape;

namespace {

void addRing(Polygon& polygon, const Outline& points, bool isHole) {
    polygon.addRing(points.data(), static_cast<int64_t>(points.size()), isHole);
}

// The shape with its first ring outer and the others holes, moved by (dx, dy).
Polygon polygonOf(const Shape& shape, int64_t dx = 0, int64_t dy = 0) {
    Polygon polygon;
    for (size_t ring = 0; ring < shape.size(); ++ring) {
        Outline points = shape[ring];
        for (Point64& p : points) p = {p.x + dx, p.y + dy};
        addRing(polygon, points, ring > 0);
    }
    return polygon;
}

// The shape moved so that its box starts at (x, y).
Polygon movedTo(const Shape& shape, int64_t x, int64_t y) {
    const Rect64 box = polygonOf(shape).boundingBox();
    return polygonOf(shape, x - box.x, y - box.y);
}

Rect64 grown(const Rect64& box, int64_t by) {
    return {box.x - by, box.y - by, box.width + 2 * by, box.height + 2 * by};
}

bool holds(const RowRuns& runs, int64_t x, int64_t y) {
    if (y < runs.y0 || y >= runs.y0 + static_cast<int64_t>(runs.rows.size())) return false;
    const std::vector<PixelRun>& row = runs.rows[static_cast<size_t>(y - runs.y0)];
    return std::any_of(row.begin(), row.end(), [x](const PixelRun& r) { return x >= r.x0 && x < r.x1; });
}

// True when no run is empty and each starts past the end of the one before it.
bool wellFormed(const RowRuns& runs) {
    for (const std::vector<PixelRun>& row : runs.rows) {
        for (size_t i = 0; i < row.size(); ++i) {
            if (row[i].x0 >= row[i].x1 || (i > 0 && row[i].x0 <= row[i - 1].x1)) return false;
        }
    }
    return true;
}

// The pixels of `window` that `inside` accepts.
template <typename Inside>
int64_t countPixels(const Rect64& window, Inside inside) {
    int64_t count = 0;
    for (int64_t y = window.y; y < window.bottom(); ++y) {
        for (int64_t x = window.x; x < window.right(); ++x) count += inside(x, y) ? 1 : 0;
    }
    return count;
}

// The runs hold the pixels of `window` that `inside` accepts, and no others.
template <typename Inside>
void expectPixels(const RowRuns& runs, const Rect64& window, Inside inside) {
    EXPECT_TRUE(wellFormed(runs));
    EXPECT_EQ(countPixels(window, [&](int64_t x, int64_t y) { return holds(runs, x, y) != inside(x, y); }), 0)
        << "pixels differ";
    // Equal counts as well: no run reaches outside the window.
    EXPECT_EQ(runsArea(runs), countPixels(window, inside));
}

// The runs of each row as pairs (x0, x1), which EXPECT_EQ compares and prints.
using Rows = std::vector<std::vector<std::pair<int64_t, int64_t>>>;
Rows rowsOf(const RowRuns& runs) {
    Rows out;
    for (const std::vector<PixelRun>& row : runs.rows) {
        out.emplace_back();
        for (const PixelRun& run : row) out.back().emplace_back(run.x0, run.x1);
    }
    return out;
}

void expectMatchesContains(const Polygon& polygon, const Rect64& window) {
    const RowRuns runs = membershipRuns(polygon, window);
    EXPECT_EQ(runs.y0, window.y);
    EXPECT_EQ(static_cast<int64_t>(runs.rows.size()), window.height);
    expectPixels(runs, window, [&](int64_t x, int64_t y) { return polygon.contains({x, y}); });
}

}  // namespace

TEST(PixelRuns, ARectangleByHand) {
    const RowRuns runs = membershipRuns(polygonOf({rectangle(2, 3, 7, 9)}), {0, 0, 10, 10});
    EXPECT_EQ(runs.y0, 0);
    ASSERT_EQ(runs.rows.size(), 10u);
    for (size_t y = 0; y < runs.rows.size(); ++y) {
        SCOPED_TRACE(y);
        if (y < 3 || y > 8) {
            EXPECT_TRUE(runs.rows[y].empty());
            continue;
        }
        ASSERT_EQ(runs.rows[y].size(), 1u);
        EXPECT_EQ(runs.rows[y][0].x0, 2);
        EXPECT_EQ(runs.rows[y][0].x1, 7);
    }
    EXPECT_EQ(runsArea(runs), 30);
}

// The hypotenuse passes through the centres of the pixels with x + y = 9. They are out of the
// triangle, whose right side it is, and in its complement, whose left side it is.
TEST(PixelRuns, ARightTriangleMatchesContains) {
    const Rect64 window{0, 0, 10, 10};
    const Polygon triangle = polygonOf({Outline{{0, 0}, {10, 0}, {0, 10}}});
    EXPECT_EQ(runsArea(membershipRuns(triangle, window)), 45);
    expectMatchesContains(triangle, window);

    const Polygon complement = polygonOf({Outline{{10, 0}, {10, 10}, {0, 10}}});
    EXPECT_EQ(runsArea(membershipRuns(complement, window)), 55);
    expectMatchesContains(complement, window);
    EXPECT_EQ(intersectionArea(membershipRuns(triangle, window), membershipRuns(complement, window)), 0);
}

TEST(PixelRuns, RandomPolygonsMatchContains) {
    RandomShapes random;
    const std::vector<Shape> shapes = random.regions(200);
    for (size_t i = 0; i < shapes.size(); ++i) {
        SCOPED_TRACE(i);
        const Polygon polygon = polygonOf(shapes[i]);
        expectMatchesContains(polygon, grown(polygon.boundingBox(), 2));
    }
}

// Under the even-odd rule the overlap of two outer rings is a hole: 100 + 100 - 2 * 25.
TEST(PixelRuns, OverlappingOuterRingsCountOnce) {
    Polygon polygon;
    addRing(polygon, rectangle(0, 0, 10, 10), false);
    addRing(polygon, rectangle(5, 5, 15, 15), false);
    const Rect64 window = polygon.boundingBox();
    EXPECT_EQ(runsArea(membershipRuns(polygon, window)), 150);
    expectMatchesContains(polygon, window);
}

TEST(PixelRuns, IntersectionOfTwoRunSetsMatchesBruteForce) {
    RandomShapes random;
    const std::vector<Shape> shapes = random.regions(20);
    RowRuns both;  // kept from pair to pair: what it held must go
    for (size_t i = 0; i + 1 < shapes.size(); i += 2) {
        SCOPED_TRACE(i);
        const Polygon a = movedTo(shapes[i], 0, 0);
        const Polygon b = movedTo(shapes[i + 1], 40, -30);
        const RowRuns runsA = membershipRuns(a, a.boundingBox());
        const RowRuns runsB = membershipRuns(b, b.boundingBox());
        const auto inBoth = [&](int64_t x, int64_t y) { return a.contains({x, y}) && b.contains({x, y}); };
        const int64_t expected = countPixels(a.boundingBox(), inBoth);
        EXPECT_GT(expected, 0);
        EXPECT_EQ(intersectionArea(runsA, runsB), expected);
        EXPECT_EQ(intersectionArea(runsB, runsA), expected);

        intersectInto(runsA, runsB, both);
        EXPECT_EQ(both.y0, runsA.y0);
        EXPECT_EQ(both.rows.size(), runsA.rows.size());
        expectPixels(both, a.boundingBox(), inBoth);
    }
}

TEST(PixelRuns, UnionMergesRuns) {
    RandomShapes random;
    const std::vector<Shape> shapes = random.regions(3);
    // The second starts above the first, the third ends below both, so the window grows each way.
    const std::vector<Polygon> polygons = {movedTo(shapes[0], 0, 0), movedTo(shapes[1], 50, -70),
                                           movedTo(shapes[2], -60, 250)};
    RowRuns all;
    Rect64 window{0, 0, 0, 0};
    for (const Polygon& polygon : polygons) {
        unionInto(all, membershipRuns(polygon, polygon.boundingBox()));
        window = window.united(polygon.boundingBox());
    }
    EXPECT_EQ(all.y0, window.y);
    EXPECT_EQ(static_cast<int64_t>(all.rows.size()), window.height);
    expectPixels(all, window, [&](int64_t x, int64_t y) {
        return std::any_of(polygons.begin(), polygons.end(), [&](const Polygon& p) { return p.contains({x, y}); });
    });

    // Runs that touch become one.
    RowRuns touching = membershipRuns(polygonOf({rectangle(0, 0, 5, 1)}), {0, 0, 5, 1});
    unionInto(touching, membershipRuns(polygonOf({rectangle(5, 0, 9, 1)}), {5, 0, 4, 1}));
    ASSERT_EQ(touching.rows.size(), 1u);
    ASSERT_EQ(touching.rows[0].size(), 1u);
    EXPECT_EQ(touching.rows[0][0].x0, 0);
    EXPECT_EQ(touching.rows[0][0].x1, 9);
}

TEST(PixelRuns, UnionBridgesTwoRuns) {
    RowRuns runs{4, {{{0, 3}, {6, 9}}}};
    unionInto(runs, RowRuns{4, {{{2, 7}}}});
    EXPECT_EQ(runs.y0, 4);
    EXPECT_EQ(rowsOf(runs), (Rows{{{0, 9}}}));
}

TEST(PixelRuns, UnionKeepsTheEmptyRowsBetween) {
    // Rows 2 and 3, and row 6: rows 4 and 5 hold nothing, whichever set comes first.
    const RowRuns upper{2, {{{0, 3}}, {{1, 4}, {6, 8}}}};
    const RowRuns lower{6, {{{2, 5}}}};
    const Rows expected{{{0, 3}}, {{1, 4}, {6, 8}}, {}, {}, {{2, 5}}};
    RowRuns down = upper;
    unionInto(down, lower);
    EXPECT_EQ(down.y0, 2);
    EXPECT_EQ(rowsOf(down), expected);
    RowRuns up = lower;
    unionInto(up, upper);
    EXPECT_EQ(up.y0, 2);
    EXPECT_EQ(rowsOf(up), expected);
}

TEST(PixelRuns, AWindowClipsTheRows) {
    RandomShapes random;
    const Polygon star = polygonOf(random.regions(1).front());
    const Rect64 box = star.boundingBox();
    const int64_t halfWidth = box.width / 2;
    const int64_t halfHeight = box.height / 2;
    const std::vector<Rect64> halves = {{box.x, box.y, halfWidth, box.height},
                                        {box.x + halfWidth, box.y, box.width - halfWidth, box.height},
                                        {box.x, box.y, box.width, halfHeight},
                                        {box.x, box.y + halfHeight, box.width, box.height - halfHeight}};
    for (size_t i = 0; i < halves.size(); ++i) {
        SCOPED_TRACE(i);
        EXPECT_GT(runsArea(membershipRuns(star, halves[i])), 0);
        expectMatchesContains(star, halves[i]);
    }
}

TEST(PixelRuns, RunsAtLargeCoordinates) {
    const int64_t at = (int64_t(1) << 31) - 20;
    const Polygon square = polygonOf({rectangle(at, at, at + 10, at + 10)});
    const RowRuns runs = membershipRuns(square, square.boundingBox());
    EXPECT_EQ(runs.y0, at);
    ASSERT_EQ(runs.rows.size(), 10u);
    for (const std::vector<PixelRun>& row : runs.rows) {
        ASSERT_EQ(row.size(), 1u);
        EXPECT_EQ(row[0].x0, at);
        EXPECT_EQ(row[0].x1, at + 10);
    }
    EXPECT_EQ(runsArea(runs), 100);

    // Past 2^53, where a double no longer tells neighbouring pixels apart.
    const int64_t start = (int64_t(1) << 60) + 1;
    const Polygon triangle = polygonOf({Outline{{start, start}, {start + 10, start}, {start, start + 10}}});
    EXPECT_EQ(runsArea(membershipRuns(triangle, triangle.boundingBox())), 45);
    expectMatchesContains(triangle, grown(triangle.boundingBox(), 2));
}

namespace {

// Asks the cache for a square of 10 x 10 at (x, 0), so 10 rows and 10 runs, and tells whether it
// was scanned for that.
bool scansSquare(detail::PixelsCache& cache, int64_t x, int64_t height = 10) {
    const Polygon square = polygonOf({rectangle(x, 0, x + 10, height)});
    const int64_t before = cache.scans();
    const detail::PixelsPtr pixels = cache.pixelsFor(ObjectId::fromAnchor(LayerId(1), {x, 0}), square);
    EXPECT_EQ(pixels->area, 10 * height);
    EXPECT_EQ(pixels->runs.rows.size(), static_cast<size_t>(height));
    EXPECT_EQ(runsArea(pixels->runs), 10 * height);
    return cache.scans() != before;
}

}  // namespace

TEST(PixelsCache, DropsTheOnesNotAskedForTheLongest) {
    detail::PixelsCache cache(60);  // three squares exactly
    EXPECT_TRUE(scansSquare(cache, 0));
    EXPECT_TRUE(scansSquare(cache, 100));
    EXPECT_TRUE(scansSquare(cache, 200));
    EXPECT_FALSE(scansSquare(cache, 0));
    EXPECT_TRUE(scansSquare(cache, 300));  // in place of the one at 100
    EXPECT_FALSE(scansSquare(cache, 0));
    EXPECT_FALSE(scansSquare(cache, 200));
    EXPECT_FALSE(scansSquare(cache, 300));
    EXPECT_TRUE(scansSquare(cache, 100));  // in place of the one at 0
    EXPECT_TRUE(scansSquare(cache, 0));
}

TEST(PixelsCache, OneLargeObjectTakesTheRoomOfSeveral) {
    detail::PixelsCache cache(60);
    for (const int64_t x : {0, 100, 200}) EXPECT_TRUE(scansSquare(cache, x));
    EXPECT_TRUE(scansSquare(cache, 300, 20));
    EXPECT_FALSE(scansSquare(cache, 200));
    EXPECT_FALSE(scansSquare(cache, 300, 20));
    EXPECT_TRUE(scansSquare(cache, 0));
}

TEST(PixelsCache, AnObjectBeyondTheBudgetIsNotKept) {
    detail::PixelsCache cache(60);
    EXPECT_TRUE(scansSquare(cache, 0));
    EXPECT_TRUE(scansSquare(cache, 100, 31));
    EXPECT_TRUE(scansSquare(cache, 100, 31));
    EXPECT_FALSE(scansSquare(cache, 0)) << "it went for one that is not kept";
    EXPECT_TRUE(scansSquare(cache, 200, 30)) << "one of just the budget";
    EXPECT_FALSE(scansSquare(cache, 200, 30));
}
