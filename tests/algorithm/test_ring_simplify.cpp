// Requirements: UR-SEG-4, UR-SEG-10
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/geometry.hpp>

#include <algorithm/support/polygon_validity.hpp>
#include <detail/region_trace.hpp>
#include <detail/ring_simplify.hpp>
#include <pipeline/detail/fragment_merge.hpp>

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
using slideio::processor::detail::normaliseRings;
using slideio::processor::detail::ringsAreNormalised;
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

// The polygon traced from the pixels of a width x height buffer where
// inside(x, y) holds; the caller makes them one connected region.
template <class Inside>
Polygon tracedPolygon(int64_t width, int64_t height, Inside inside, bool eightConnected = false) {
    std::vector<int32_t> labels(static_cast<size_t>(width * height), 0);
    for (int64_t y = 0; y < height; ++y) {
        for (int64_t x = 0; x < width; ++x) {
            labels[static_cast<size_t>(y * width + x)] = inside(x, y) ? 1 : 0;
        }
    }
    const detail::TracedRegions traced = detail::traceRegions(labels.data(), width, height, width, eightConnected);
    Polygon polygon;
    const detail::TracedRegion& region = traced.regions.front();
    for (int32_t k = 0; k < region.ringCount; ++k) {
        const detail::TracedRing& ring = traced.ring(0, k);
        polygon.addRing(traced.ringPoints(ring), ring.count, ring.isHole);
    }
    return polygon;
}

Ring reversed(Ring ring) {
    std::reverse(ring.begin(), ring.end());
    return ring;
}

Ring shifted(const Ring& ring, int64_t dx, int64_t dy) {
    Ring out;
    for (const Point64& p : ring) {
        out.push_back({p.x + dx, p.y + dy});
    }
    return out;
}

bool onRingBoundary(const Point64& p, const Ring& ring) {
    for (size_t i = 0; i < ring.size(); ++i) {
        const Point64& a = ring[i];
        const Point64& b = ring[(i + 1) % ring.size()];
        const int64_t cross = (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
        if (cross == 0 && std::min(a.x, b.x) <= p.x && p.x <= std::max(a.x, b.x) && std::min(a.y, b.y) <= p.y &&
            p.y <= std::max(a.y, b.y)) {
            return true;
        }
    }
    return false;
}

bool hasVertex(const Ring& ring, const Point64& p) {
    return std::find(ring.begin(), ring.end(), p) != ring.end();
}

Polygon normalised(Polygon polygon) {
    normaliseRings(polygon);
    return polygon;
}

// The square 0..100 whose top edge follows y = x^2 / 200, with a hole 2 px
// wide running 1 px below that edge from x = 20 to 80, stepping 1 px at a time.
// Where the edge steps down, the strip between them covers both rows, so it
// stays 4-connected.
Polygon narrowHoleNearOutline() {
    const auto top = [](int64_t x) { return x * x / 200; };
    return tracedPolygon(100, 100, [&](int64_t x, int64_t y) {
        if (y < top(x)) {
            return false;
        }
        const int64_t holeTop = top(x + 1) + 1;
        const bool hole = x >= 20 && x < 80 && (y == holeTop || y == holeTop + 1);
        return !hole;
    });
}

// The square 0..100 with two curved staircase holes 2 px wide, 1 px apart (2
// where they step, so the strip between them stays 4-connected).
Polygon twoCloseHoles() {
    const auto g = [](int64_t x) { return 10 + x * x / 200; };
    return tracedPolygon(100, 100, [&](int64_t x, int64_t y) {
        if (x < 20 || x >= 80) {
            return true;
        }
        const bool first = y == g(x) || y == g(x) + 1;
        const bool second = y == g(x + 1) + 3 || y == g(x + 1) + 4;
        return !(first || second);
    });
}

// Two staircase holes in a square sharing only the vertex (50,50).
Polygon holesTouchingAtAPoint() {
    const Ring outer{{0, 0}, {100, 0}, {100, 100}, {0, 100}};
    const Ring stairs = ringOf(staircase(30), 0);
    return polygonOf({{outer, false}, {reversed(shifted(stairs, 20, 20)), true}, {reversed(shifted(stairs, 50, 50)), true}});
}

// One outer ring through (30,30) twice: two staircase triangles meeting at a
// corner, as the seam merger links an 8-connected object.
Polygon ringTouchingItself() {
    Ring ring;
    for (int64_t k = 0; k < 60; ++k) {
        ring.push_back({k, k});
        ring.push_back({k + 1, k});
    }
    ring.push_back({60, 60});
    ring.push_back({30, 60});
    ring.push_back({30, 30});
    ring.push_back({0, 30});
    return polygonOf({{ring, false}});
}

// A 3 x 3 square with a 1 px notch in its bottom edge.
Polygon tinyNotchedSquare() {
    return polygonOf({{{{10, 10}, {13, 10}, {13, 13}, {12, 13}, {12, 12}, {11, 12}, {11, 13}, {10, 13}}, false}});
}

// A hole touching the outer ring's left edge at (10,30), with 1 px bumps on
// that edge either side: once they go, the contact lies between two kept
// vertices on one line.
Polygon collinearContact() {
    const Ring outer{{10, 10}, {50, 10}, {50, 50}, {10, 50}, {10, 36}, {9, 36},
                     {9, 34},  {10, 34}, {10, 30}, {10, 16}, {9, 16},  {9, 14}, {10, 14}};
    const Ring hole{{10, 30}, {20, 35}, {20, 25}};
    return polygonOf({{outer, false}, {hole, true}});
}

// A hole touching its outer ring at (0,20), a vertex of both and collinear on
// the outer ring.
Polygon holeTouchingOuter() {
    return polygonOf({{{{0, 0}, {40, 0}, {40, 40}, {0, 40}, {0, 20}}, false},
                      {{{0, 20}, {10, 10}, {20, 20}, {10, 30}}, true}});
}

// A ring touching itself at (20,20).
Polygon bowTieTouch() {
    return polygonOf({{{{0, 0}, {40, 0}, {20, 20}, {40, 40}, {0, 40}, {20, 20}}, false}});
}

// A random 4-connected blob with small holes punched in it, traced with either
// connectivity (by the seed's parity), then normalised, as an object reaches
// finishObject().
Polygon randomHoledBlob(uint32_t seed) {
    std::mt19937 rng(seed);
    const int64_t side = 30 + static_cast<int64_t>(rng() % 31);
    const int cells = static_cast<int>(side * side / 3 + rng() % static_cast<uint32_t>(side * side / 4));
    std::vector<char> on(static_cast<size_t>(side * side), 0);
    std::vector<std::pair<int64_t, int64_t>> members{{side / 2, side / 2}};
    on[static_cast<size_t>((side / 2) * side + side / 2)] = 1;
    while (static_cast<int>(members.size()) < cells) {
        const auto [x, y] = members[rng() % members.size()];
        static const int dx[4] = {1, -1, 0, 0};
        static const int dy[4] = {0, 0, 1, -1};
        const int d = static_cast<int>(rng() % 4);
        const int64_t nx = x + dx[d];
        const int64_t ny = y + dy[d];
        if (nx < 1 || ny < 1 || nx >= side - 1 || ny >= side - 1 || on[static_cast<size_t>(ny * side + nx)] != 0) {
            continue;
        }
        on[static_cast<size_t>(ny * side + nx)] = 1;
        members.emplace_back(nx, ny);
    }
    const int holes = static_cast<int>(rng() % 12);
    for (int h = 0; h < holes; ++h) {
        const auto [x, y] = members[rng() % members.size()];
        const int64_t w = 1 + static_cast<int64_t>(rng() % 3);
        const int64_t t = 1 + static_cast<int64_t>(rng() % 3);
        for (int64_t yy = y; yy < std::min(y + t, side - 1); ++yy) {
            for (int64_t xx = x; xx < std::min(x + w, side - 1); ++xx) {
                on[static_cast<size_t>(yy * side + xx)] = 0;
            }
        }
    }
    const bool eightConnected = (seed & 1u) != 0;
    return normalised(tracedPolygon(
        side, side, [&](int64_t x, int64_t y) { return on[static_cast<size_t>(y * side + x)] != 0; }, eightConnected));
}

std::vector<Polygon> allCases() {
    return {staircase(40),         randomBlob(12345, 40, 300), randomHoledBlob(20261129u), narrowHoleNearOutline(),
            twoCloseHoles(),       holesTouchingAtAPoint(),    ringTouchingItself(),       tinyNotchedSquare(),
            collinearContact(),    holeTouchingOuter(),        bowTieTouch()};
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

TEST(RingSimplify, CoordinatesOutOfRangeThrow) {
    constexpr int64_t kLimit = int64_t{1} << 31;
    const Polygon negative = polygonOf({{{{-1, 0}, {4, 0}, {4, 4}, {-1, 4}}, false}});
    EXPECT_THROW(simplifyPolygon(negative, 1.0), InvalidArgumentError);
    const Polygon tooFar = polygonOf({{{{kLimit - 4, 0}, {kLimit, 0}, {kLimit, 4}, {kLimit - 4, 4}}, false}});
    EXPECT_THROW(simplifyPolygon(tooFar, 1.0), InvalidArgumentError);
    const Polygon justInside =
        polygonOf({{{{kLimit - 5, 0}, {kLimit - 1, 0}, {kLimit - 1, 4}, {kLimit - 5, 4}}, false}});
    EXPECT_NO_THROW(simplifyPolygon(justInside, 1.0));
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
    // on the outer ring, so only the repeated-coordinate rule keeps it. The
    // normalising pass then drops it from the outer ring, where it has no
    // turn: it stays a vertex of the hole, lying on the outer ring's edge.
    const Polygon holed = holeTouchingOuter();
    EXPECT_TRUE(polygonIsValid(holed, &why)) << "input: " << why;
    for (double tolerance : {3.0, 25.0}) {
        const Polygon out = simplifyPolygon(holed, tolerance);
        ASSERT_EQ(out.ringCount(), 2);
        EXPECT_TRUE(onRingBoundary(Point64{0, 20}, ringOf(out, 0)));
        EXPECT_TRUE(hasVertex(ringOf(out, 1), Point64{0, 20}));
        EXPECT_TRUE(polygonIsValid(out, &why)) << "tolerance " << tolerance << ": " << why;
    }
}

TEST(RingSimplify, NarrowHoleNearOutlineDoesNotCross) {
    const Polygon in = narrowHoleNearOutline();
    std::string why;
    ASSERT_TRUE(polygonIsValid(in, &why)) << "input: " << why;
    ASSERT_EQ(in.ringCount(), 2);
    const Polygon out = simplifyPolygon(in, 4.0);
    EXPECT_TRUE(polygonIsValid(out, &why)) << why;
    EXPECT_EQ(out.ringCount(), in.ringCount());
}

TEST(RingSimplify, TwoCloseHolesDoNotCross) {
    const Polygon in = twoCloseHoles();
    std::string why;
    ASSERT_TRUE(polygonIsValid(in, &why)) << "input: " << why;
    ASSERT_EQ(in.ringCount(), 3);
    const Polygon out = simplifyPolygon(in, 4.0);
    EXPECT_TRUE(polygonIsValid(out, &why)) << why;
    EXPECT_EQ(out.ringCount(), in.ringCount());
}

TEST(RingSimplify, HolesTouchingAtAPointStayApart) {
    const Polygon in = holesTouchingAtAPoint();
    std::string why;
    ASSERT_TRUE(polygonIsValid(in, &why)) << "input: " << why;
    const Polygon out = simplifyPolygon(in, 8.0);
    EXPECT_TRUE(polygonIsValid(out, &why)) << why;
    ASSERT_EQ(out.ringCount(), 3);
    const Point64 shared{50, 50};
    const Ring a = ringOf(out, 1);
    const Ring b = ringOf(out, 2);
    EXPECT_TRUE((hasVertex(a, shared) && onRingBoundary(shared, b)) ||
                (hasVertex(b, shared) && onRingBoundary(shared, a)));
}

TEST(RingSimplify, RingTouchingItselfKeepsContact) {
    const Polygon in = ringTouchingItself();
    std::string why;
    ASSERT_TRUE(polygonIsValid(in, &why)) << "input: " << why;
    const Polygon out = simplifyPolygon(in, 4.0);
    EXPECT_TRUE(polygonIsValid(out, &why)) << why;
    // The first passage runs straight through (30,30) once its staircases are
    // gone, so the normalising pass drops it there; the second passage keeps it.
    const Ring ring = ringOf(out, 0);
    EXPECT_EQ(std::count(ring.begin(), ring.end(), Point64{30, 30}), 1);
    EXPECT_LT(ring.size(), ringOf(in, 0).size());
}

TEST(RingSimplify, TinyRingKeptAsTraced) {
    const Polygon in = tinyNotchedSquare();
    const Polygon out = simplifyPolygon(in, 64.0);
    EXPECT_TRUE(sameRings(out, normalised(in)));
}

TEST(RingSimplify, CollinearContactVertexNormalised) {
    const Polygon in = collinearContact();
    std::string why;
    ASSERT_TRUE(polygonIsValid(in, &why)) << "input: " << why;
    const Polygon out = simplifyPolygon(in, 4.0);
    EXPECT_TRUE(ringsAreNormalised(out));
    EXPECT_TRUE(polygonIsValid(out, &why)) << why;
    ASSERT_EQ(out.ringCount(), 2);
    // The contact has no turn left on the outer ring, so it left that ring and
    // lies on its edge; it is still a vertex of the hole.
    EXPECT_FALSE(hasVertex(ringOf(out, 0), Point64{10, 30}));
    EXPECT_TRUE(onRingBoundary(Point64{10, 30}, ringOf(out, 0)));
    EXPECT_TRUE(hasVertex(ringOf(out, 1), Point64{10, 30}));
}

TEST(RingSimplify, OutputIsNormalised) {
    const std::vector<Polygon> cases = allCases();
    for (size_t c = 0; c < cases.size(); ++c) {
        for (double tolerance : {0.5, 1.0, 3.0, 8.0, 25.0, 64.0}) {
            EXPECT_TRUE(ringsAreNormalised(simplifyPolygon(cases[c], tolerance)))
                << "case " << c << " tolerance " << tolerance;
        }
    }
}

TEST(RingSimplify, Deterministic) {
    const Polygon blob = randomHoledBlob(20261129u);
    ASSERT_GT(blob.ringCount(), 1);
    for (double tolerance : {1.0, 4.0}) {
        const Polygon first = simplifyPolygon(blob, tolerance);
        EXPECT_TRUE(sameRings(first, simplifyPolygon(blob, tolerance)));
        // The same blob with every ring starting elsewhere, not normalised.
        std::vector<std::pair<Ring, bool>> rings;
        for (int32_t r = 0; r < blob.ringCount(); ++r) {
            Ring ring = ringOf(blob, r);
            std::rotate(ring.begin(), ring.begin() + static_cast<std::ptrdiff_t>(ring.size() / 3), ring.end());
            rings.emplace_back(ring, blob.ringIsHole(r));
        }
        const Polygon rotated = polygonOf(rings);
        ASSERT_FALSE(ringsAreNormalised(rotated));
        EXPECT_TRUE(sameRings(first, simplifyPolygon(rotated, tolerance)));
    }
}

TEST(RingSimplify, AllContactHoleKeepsANonContactVertex) {
    // A hole touching its square outline at the middle of each side, with a
    // shallow bump between each pair of contacts: at a large tolerance plain
    // Douglas-Peucker keeps only the four contacts.
    const Ring outer{{0, 0}, {20, 0}, {40, 0}, {40, 20}, {40, 40}, {20, 40}, {0, 40}, {0, 20}};
    const Ring hole{{20, 0}, {31, 9}, {40, 20}, {31, 31}, {20, 40}, {9, 31}, {0, 20}, {9, 9}};
    const Polygon in = polygonOf({{outer, false}, {reversed(hole), true}});
    std::string why;
    ASSERT_TRUE(polygonIsValid(in, &why)) << "input: " << why;
    const std::vector<Point64> contacts{{20, 0}, {40, 20}, {20, 40}, {0, 20}};
    for (double tolerance : {4.0, 64.0}) {
        const Polygon out = simplifyPolygon(in, tolerance);
        EXPECT_TRUE(polygonIsValid(out, &why)) << "tolerance " << tolerance << ": " << why;
        EXPECT_LE(maxDeviation(normalised(in), out), tolerance);
        ASSERT_EQ(out.ringCount(), 2);
        const Ring outHole = ringOf(out, 1);
        EXPECT_TRUE(std::any_of(outHole.begin(), outHole.end(), [&](const Point64& p) {
            return std::find(contacts.begin(), contacts.end(), p) == contacts.end();
        })) << "tolerance " << tolerance;
        for (const Point64& c : contacts) {
            EXPECT_TRUE(hasVertex(outHole, c));
        }
    }
}

TEST(RingSimplify, VertexOnEdgeContactSurvives) {
    // The hole's vertex (0,30) lies inside the outer ring's left edge, which
    // has no vertex there. It is 1 px off the chord between its neighbours, so
    // at tolerance 4 plain Douglas-Peucker would drop it and open the contact.
    const Ring outer{{0, 0}, {60, 0}, {60, 60}, {0, 60}};
    const Polygon in = polygonOf({{outer, false}, {{{1, 10}, {30, 10}, {30, 50}, {1, 50}, {0, 30}}, true}});
    std::string why;
    ASSERT_TRUE(polygonIsValid(in, &why)) << "input: " << why;
    const Polygon out = simplifyPolygon(in, 4.0);
    EXPECT_TRUE(polygonIsValid(out, &why)) << why;
    ASSERT_EQ(out.ringCount(), 2);
    EXPECT_TRUE(hasVertex(ringOf(out, 1), Point64{0, 30}));
    EXPECT_TRUE(onRingBoundary(Point64{0, 30}, ringOf(out, 0)));
}

TEST(RingSimplify, RandomBlobsValid) {
    std::mt19937 seeds(20261129u);
    int withHoles = 0;
    for (int b = 0; b < 200; ++b) {
        const Polygon in = randomHoledBlob(seeds());
        withHoles += in.ringCount() > 1 ? 1 : 0;
        for (double tolerance : {0.5, 1.0, 2.0, 4.0, 8.0}) {
            const Polygon out = simplifyPolygon(in, tolerance);
            std::string why;
            ASSERT_TRUE(polygonIsValid(out, &why)) << "blob " << b << " tolerance " << tolerance << ": " << why;
            ASSERT_TRUE(ringsAreNormalised(out)) << "blob " << b << " tolerance " << tolerance;
            ASSERT_LE(maxDeviation(in, out), tolerance) << "blob " << b << " tolerance " << tolerance;
            ASSERT_TRUE(out.anchor() == in.anchor()) << "blob " << b << " tolerance " << tolerance;
        }
    }
    EXPECT_GT(withHoles, 100);
}
