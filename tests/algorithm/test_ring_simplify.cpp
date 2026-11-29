// Requirements: UR-SEG-4
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/geometry.hpp>

#include <algorithm/support/polygon_validity.hpp>
#include <detail/region_trace.hpp>
#include <detail/ring_simplify.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <random>
#include <string>
#include <utility>
#include <vector>

using namespace slideio::processor;
using slideio::processor::detail::simplifyPolygon;
using slideio::processor::testsupport::maxDeviation;
using slideio::processor::testsupport::polygonIsValid;

namespace {

using Ring = std::vector<Point64>;

Ring ringOf(const Polygon& polygon, int32_t index) {
    Ring ring(static_cast<size_t>(polygon.ringPointCount(index)));
    polygon.ringPoints(index, ring.data(), static_cast<int64_t>(ring.size()));
    return ring;
}

Polygon polygonOf(const std::vector<std::pair<Ring, bool>>& rings) {
    Polygon polygon;
    for (const auto& [points, isHole] : rings) {
        polygon.addRing(points.data(), static_cast<int64_t>(points.size()), isHole);
    }
    return polygon;
}

// (0,0), then steps of (1,0) and (0,1) to (size,size), closed through (0,size).
Polygon staircase(int64_t size) {
    Ring ring;
    for (int64_t k = 0; k < size; ++k) {
        ring.push_back({k, k});
        ring.push_back({k + 1, k});
    }
    ring.push_back({size, size});
    ring.push_back({0, size});
    return polygonOf({{ring, false}});
}

// A random 4-connected blob grown on a lattice, traced into a polygon whose
// rings are the traced ones (touch points appear twice; holes are possible).
Polygon randomBlob(uint32_t seed, int64_t side, int cells) {
    std::mt19937 rng(seed);
    std::vector<int32_t> labels(static_cast<size_t>(side * side), 0);
    std::vector<std::pair<int64_t, int64_t>> frontier{{side / 2, side / 2}};
    labels[static_cast<size_t>((side / 2) * side + side / 2)] = 1;
    std::vector<std::pair<int64_t, int64_t>> members = frontier;
    while (static_cast<int>(members.size()) < cells) {
        const auto [x, y] = members[rng() % members.size()];
        static const int dx[4] = {1, -1, 0, 0};
        static const int dy[4] = {0, 0, 1, -1};
        const int d = static_cast<int>(rng() % 4);
        const int64_t nx = x + dx[d];
        const int64_t ny = y + dy[d];
        if (nx < 1 || ny < 1 || nx >= side - 1 || ny >= side - 1 ||
            labels[static_cast<size_t>(ny * side + nx)] != 0) {
            continue;
        }
        labels[static_cast<size_t>(ny * side + nx)] = 1;
        members.emplace_back(nx, ny);
    }
    const detail::TracedRegions traced = detail::traceRegions(labels.data(), side, side, side, false);
    Polygon polygon;
    const detail::TracedRegion& region = traced.regions.front();
    for (int32_t k = 0; k < region.ringCount; ++k) {
        const detail::TracedRing& ring = traced.ring(0, k);
        polygon.addRing(traced.ringPoints(ring), ring.count, ring.isHole);
    }
    return polygon;
}

bool sameRings(const Polygon& a, const Polygon& b) {
    if (a.ringCount() != b.ringCount()) {
        return false;
    }
    for (int32_t r = 0; r < a.ringCount(); ++r) {
        if (a.ringIsHole(r) != b.ringIsHole(r)) {
            return false;
        }
        const Ring ra = ringOf(a, r);
        const Ring rb = ringOf(b, r);
        if (ra.size() != rb.size()) {
            return false;
        }
        for (size_t i = 0; i < ra.size(); ++i) {
            if (!(ra[i] == rb[i])) {
                return false;
            }
        }
    }
    return true;
}

bool firstVertexIsTopLeft(const Polygon& polygon) {
    for (int32_t r = 0; r < polygon.ringCount(); ++r) {
        const Ring ring = ringOf(polygon, r);
        for (const Point64& p : ring) {
            if (p.y < ring[0].y || (p.y == ring[0].y && p.x < ring[0].x)) {
                return false;
            }
        }
    }
    return true;
}

} // namespace

TEST(RingSimplify, ZeroToleranceIsIdentity) {
    EXPECT_TRUE(sameRings(simplifyPolygon(staircase(40), 0.0), staircase(40)));
    const Polygon blob = randomBlob(12345, 40, 300);
    EXPECT_TRUE(sameRings(simplifyPolygon(blob, 0.0), blob));
    EXPECT_TRUE(sameRings(simplifyPolygon(blob, -1.0), blob));
}

TEST(RingSimplify, StaircaseCollapsesAtToleranceOne) {
    const Polygon in = staircase(40);
    const Polygon out = simplifyPolygon(in, 1.0);
    ASSERT_EQ(out.ringCount(), 1);
    EXPECT_EQ(ringOf(out, 0).size(), 3u);
    EXPECT_LE(maxDeviation(in, out), 1.0);
}

TEST(RingSimplify, SubsetInCyclicOrder) {
    const Polygon blob = randomBlob(12345, 40, 300);
    for (const Polygon& in : {staircase(40), blob}) {
        const Polygon out = simplifyPolygon(in, 2.0);
        ASSERT_EQ(out.ringCount(), in.ringCount());
        // maxDeviation is finite only for an ordered subset of the input.
        EXPECT_TRUE(std::isfinite(maxDeviation(in, out)));
        for (int32_t r = 0; r < in.ringCount(); ++r) {
            EXPECT_LE(ringOf(out, r).size(), ringOf(in, r).size());
            EXPECT_EQ(out.ringIsHole(r), in.ringIsHole(r));
        }
    }
}

TEST(RingSimplify, ErrorBoundHolds) {
    const Polygon blob = randomBlob(12345, 40, 300);
    for (double tolerance : {0.5, 1.0, 2.0, 4.0}) {
        const Polygon out = simplifyPolygon(blob, tolerance);
        EXPECT_LE(maxDeviation(blob, out), tolerance) << "tolerance " << tolerance;
    }
}

TEST(RingSimplify, AnchorKept) {
    const Polygon blob = randomBlob(12345, 40, 300);
    for (const Polygon& in : {staircase(40), blob}) {
        for (double tolerance : {0.5, 2.0, 8.0}) {
            const Polygon out = simplifyPolygon(in, tolerance);
            EXPECT_TRUE(out.anchor() == in.anchor());
            EXPECT_TRUE(firstVertexIsTopLeft(out));
        }
    }
}

TEST(RingSimplify, NonFiniteToleranceThrows) {
    const Polygon in = staircase(4);
    EXPECT_THROW(simplifyPolygon(in, std::numeric_limits<double>::quiet_NaN()), InvalidArgumentError);
    EXPECT_THROW(simplifyPolygon(in, std::numeric_limits<double>::infinity()), InvalidArgumentError);
}

TEST(PolygonValidity, DetectsCrossing) {
    const Polygon bowTie = polygonOf({{{{0, 0}, {4, 4}, {4, 0}, {0, 4}}, false}});
    std::string why;
    EXPECT_FALSE(polygonIsValid(bowTie, &why));
    EXPECT_FALSE(why.empty());
}

TEST(PolygonValidity, DetectsHoleOutside) {
    const Polygon polygon = polygonOf({{{{0, 0}, {4, 0}, {4, 4}, {0, 4}}, false},
                                       {{{10, 10}, {12, 10}, {12, 12}, {10, 12}}, true}});
    EXPECT_FALSE(polygonIsValid(polygon, nullptr));
}

TEST(PolygonValidity, AcceptsVertexContact) {
    // A ring that touches itself at (2,2), and a hole touching its outer ring.
    const Polygon touching = polygonOf({{{{0, 0}, {4, 0}, {2, 2}, {4, 4}, {0, 4}, {2, 2}}, false}});
    std::string why;
    EXPECT_TRUE(polygonIsValid(touching, &why)) << why;
    const Polygon holed = polygonOf({{{{0, 0}, {8, 0}, {8, 8}, {0, 8}}, false},
                                     {{{0, 4}, {4, 2}, {4, 6}}, true}});
    EXPECT_TRUE(polygonIsValid(holed, &why)) << why;
    EXPECT_TRUE(polygonIsValid(randomBlob(12345, 40, 300), &why)) << why;
}

TEST(PolygonValidity, DetectsCrossingThroughSharedVertex) {
    // One ring visits (4,4) twice, once going SW to NE and once SE to NW: an X.
    const Polygon polygon = polygonOf({{{{0, 2}, {4, 4}, {8, 8}, {8, 0}, {4, 4}, {0, 8}}, false}});
    std::string why;
    EXPECT_FALSE(polygonIsValid(polygon, &why));
    EXPECT_NE(why.find("cross"), std::string::npos) << why;
}

TEST(PolygonValidity, DetectsRingPassingThroughVertexToOtherSide) {
    // B has vertices on A's bottom and top edges and passes from outside to
    // inside at the first and from inside to outside at the second.
    const Polygon polygon = polygonOf({{{{0, 0}, {10, 0}, {10, 10}, {0, 10}}, false},
                                       {{{2, -5}, {5, 0}, {8, 5}, {5, 10}, {2, 15}, {-3, 15}, {-3, -5}}, false}});
    std::string why;
    EXPECT_FALSE(polygonIsValid(polygon, &why));
    EXPECT_NE(why.find("cross"), std::string::npos) << why;
}

TEST(PolygonValidity, AcceptsTouchesFromOwnSides) {
    // A diamond inside a square, touching two of its edges at vertices.
    const Polygon inside = polygonOf({{{{0, 0}, {10, 0}, {10, 10}, {0, 10}}, false},
                                      {{{5, 0}, {8, 5}, {5, 10}, {2, 5}}, false}});
    std::string why;
    EXPECT_TRUE(polygonIsValid(inside, &why)) << why;
    // Two squares sharing a corner.
    const Polygon corner = polygonOf({{{{0, 0}, {4, 0}, {4, 4}, {0, 4}}, false},
                                      {{{4, 4}, {8, 4}, {8, 8}, {4, 8}}, false}});
    EXPECT_TRUE(polygonIsValid(corner, &why)) << why;
}

TEST(RingSimplify, RepeatedCoordinatesSurvive) {
    // A ring touching itself at (20,20); at tolerance 25 plain Douglas-Peucker
    // would drop both visits (each is 20 from the chord that replaces it).
    const Polygon touching = polygonOf({{{{0, 0}, {40, 0}, {20, 20}, {40, 40}, {0, 40}, {20, 20}}, false}});
    const Polygon touchOut = simplifyPolygon(touching, 25.0);
    ASSERT_EQ(touchOut.ringCount(), 1);
    const Ring touchRing = ringOf(touchOut, 0);
    EXPECT_EQ(std::count(touchRing.begin(), touchRing.end(), Point64{20, 20}), 2);
    std::string why;
    EXPECT_TRUE(polygonIsValid(touchOut, &why)) << why;

    // A hole touching its outer ring at (0,20), a vertex of both and collinear
    // on the outer ring, so only the repeated-coordinate rule keeps it.
    const Polygon holed = polygonOf({{{{0, 0}, {40, 0}, {40, 40}, {0, 40}, {0, 20}}, false},
                                     {{{0, 20}, {10, 10}, {20, 20}, {10, 30}}, true}});
    EXPECT_TRUE(polygonIsValid(holed, &why)) << "input: " << why;
    for (double tolerance : {3.0, 25.0}) {
        const Polygon out = simplifyPolygon(holed, tolerance);
        ASSERT_EQ(out.ringCount(), 2);
        for (int32_t r = 0; r < 2; ++r) {
            const Ring ring = ringOf(out, r);
            EXPECT_NE(std::find(ring.begin(), ring.end(), Point64{0, 20}), ring.end());
        }
        // At 25 the plain simplifier cuts the outer corner across the hole (the
        // crossing checks of a later task prevent that), so only 3 is judged.
        if (tolerance == 3.0) {
            EXPECT_TRUE(polygonIsValid(out, &why)) << why;
        }
    }
}
