// Requirements: UR-SEG-9, UR-SEG-3, UR-EXE-2, UR-QA-3, UR-ALG-6
#include <segment/detail/region_graph.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <random>
#include <utility>
#include <vector>

using namespace slideio::processor::detail;

namespace {

// One band, constant `value` over a 10 x 10 square whose top-left corner is (x, y):
// perimeter 40, as for a seed that touches no other pixel of its own.
void setSquare(RegionNode& node, int64_t value, int64_t x, int64_t y) {
    node.pixels = 100;
    node.sum[0] = 100 * value;
    node.sumOfSquares[0] = 100 * value * value;
    node.perimeter = 40;
    node.minX = x;
    node.minY = y;
    node.maxX = x + 9;
    node.maxY = y + 9;
}

RegionNode square(int64_t key, int64_t value, int64_t x, int64_t y) {
    RegionNode node;
    node.key = key;
    setSquare(node, value, x, y);
    return node;
}

GrowthWeights weights(double scale) {
    GrowthWeights w{};
    w.scale = scale;
    w.colourWeight = 0.9;
    w.compactnessWeight = 0.5;
    w.bandWeights[0] = 1.0;
    w.bands = 1;
    return w;
}

} // namespace

TEST(RegionGraph, FusionFactorByHand) {
    const RegionNode a = square(1, 50, 0, 0);
    const RegionNode b = square(2, 50, 10, 0);
    // h_color is 0 (one constant), h_smooth is 0 (the 20 x 10 union's perimeter is its bbox's).
    const double hCmpct = 200.0 * 60.0 / std::sqrt(200.0) - 2.0 * (100.0 * 40.0 / 10.0);
    EXPECT_NEAR(hCmpct, 48.528, 1e-3);
    EXPECT_NEAR(fusionFactor(a, b, 10, weights(20)), 0.1 * 0.5 * hCmpct, 1e-9);
    EXPECT_NEAR(fusionFactor(b, a, 10, weights(20)), 0.1 * 0.5 * hCmpct, 1e-9);

    // Values 200 and 30: the union's sigma is 85, so n3 sigma3 = 200 * 85 dominates.
    const RegionNode c = square(1, 200, 0, 0);
    const RegionNode d = square(2, 30, 10, 0);
    const double f = fusionFactor(c, d, 10, weights(20));
    EXPECT_GT(f, 400.0);
    EXPECT_NEAR(f, 0.9 * 200.0 * 85.0 + 0.1 * 0.5 * hCmpct, 1e-6);
}

TEST(RegionGraph, FusionFactorNormalisesBandWeights) {
    RegionNode a = square(1, 50, 0, 0);
    RegionNode b = square(2, 50, 10, 0);
    // Band 1 differs (200 against 30), band 0 does not.
    a.sum[1] = 100 * 200;
    a.sumOfSquares[1] = 100 * 200 * 200;
    b.sum[1] = 100 * 30;
    b.sumOfSquares[1] = 100 * 30 * 30;
    GrowthWeights w = weights(20);
    w.bands = 2;
    w.bandWeights[0] = 3.0;
    w.bandWeights[1] = 1.0;
    const double hCmpct = 200.0 * 60.0 / std::sqrt(200.0) - 2.0 * (100.0 * 40.0 / 10.0);
    EXPECT_NEAR(fusionFactor(a, b, 10, w), 0.9 * 0.25 * 200.0 * 85.0 + 0.1 * 0.5 * hCmpct, 1e-6);
}

TEST(RegionGraph, CombineAddsAndUnites) {
    RegionGraph first;
    setSquare(first.node(7), 10, 0, 0);
    setSquare(first.node(9), 20, 10, 0);
    first.addShared(7, 9, 4);

    RegionGraph second;
    // Node 9 continues in the second tile: 50 more pixels below the first part.
    RegionNode& nine = second.node(9);
    nine.pixels = 50;
    nine.sum[0] = 50 * 20;
    nine.sumOfSquares[0] = 50 * 400;
    nine.perimeter = 25;
    nine.minX = 12;
    nine.minY = 10;
    nine.maxX = 21;
    nine.maxY = 14;
    setSquare(second.node(11), 30, 20, 0);
    second.addShared(9, 7, 6);
    second.addShared(11, 9, 3);
    const RegionGraph secondCopy = second;

    first.combine(second);
    EXPECT_EQ(first.nodeCount(), 3);
    EXPECT_EQ(first.edgeCount(), 2);
    const RegionNode& combined = first.node(9);
    EXPECT_EQ(combined.pixels, 150);
    EXPECT_EQ(combined.sum[0], 150 * 20);
    EXPECT_EQ(combined.sumOfSquares[0], 150 * 400);
    EXPECT_EQ(combined.perimeter, 65);
    EXPECT_EQ(combined.minX, 10);
    EXPECT_EQ(combined.minY, 0);
    EXPECT_EQ(combined.maxX, 21);
    EXPECT_EQ(combined.maxY, 14);
    EXPECT_EQ(first.shared(7, 9), 10);
    EXPECT_EQ(first.shared(9, 11), 3);
    EXPECT_EQ(first.shared(7, 11), 0);
    // Node 7, absent from the second graph, is kept as it was; node 11 is copied.
    EXPECT_EQ(first.node(7).pixels, 100);
    EXPECT_EQ(first.node(11).sum[0], 100 * 30);

    // The other order gives the same graph.
    RegionGraph other = secondCopy;
    RegionGraph firstAgain;
    setSquare(firstAgain.node(7), 10, 0, 0);
    setSquare(firstAgain.node(9), 20, 10, 0);
    firstAgain.addShared(7, 9, 4);
    other.combine(firstAgain);
    EXPECT_EQ(other.nodeCount(), 3);
    EXPECT_EQ(other.edgeCount(), 2);
    EXPECT_EQ(other.node(9).pixels, 150);
    EXPECT_EQ(other.node(9).perimeter, 65);
    EXPECT_EQ(other.node(9).minX, 10);
    EXPECT_EQ(other.node(9).minY, 0);
    EXPECT_EQ(other.node(9).maxX, 21);
    EXPECT_EQ(other.node(9).maxY, 14);
    EXPECT_EQ(other.shared(9, 7), 10);
    EXPECT_EQ(other.shared(9, 11), 3);
}

TEST(RegionGraph, DropEmptyNodesDropsTheirEdges) {
    RegionGraph graph;
    setSquare(graph.node(1), 10, 0, 0);
    graph.node(2); // created, never given pixels
    setSquare(graph.node(3), 10, 10, 0);
    graph.addShared(1, 2, 5);
    graph.addShared(2, 3, 5);
    graph.addShared(1, 3, 5);
    graph.dropEmptyNodes();
    EXPECT_EQ(graph.nodeCount(), 2);
    EXPECT_EQ(graph.edgeCount(), 1);
    EXPECT_EQ(graph.shared(1, 3), 5);
}

TEST(RegionGraph, GrowMergesMutualBestPairsOnly) {
    // A path A - B - C of 10 x 10 squares. A (10) and B (20) differ much more than
    // B (20) and C (21): A's best is B, but B's best is C, so only B and C merge
    // in the first iteration; A then merges with the BC region in the second.
    RegionGraph graph;
    setSquare(graph.node(1), 10, 0, 0);
    setSquare(graph.node(2), 20, 10, 0);
    setSquare(graph.node(3), 21, 20, 0);
    graph.addShared(1, 2, 10);
    graph.addShared(2, 3, 10);
    const GrowthWeights w = weights(40);
    const double fab = fusionFactor(graph.node(1), graph.node(2), 10, w);
    const double fbc = fusionFactor(graph.node(2), graph.node(3), 10, w);
    ASSERT_LT(fbc, fab);
    ASSERT_LT(fab, w.scale * w.scale);

    const RegionGraph::Growth growth = graph.grow(w);
    EXPECT_EQ(growth.merges, 2);
    EXPECT_EQ(growth.regions, 1);
    const std::vector<std::pair<int64_t, int64_t>> expected{{1, 1}, {2, 1}, {3, 1}};
    EXPECT_EQ(graph.mapping(), expected);
    const RegionNode& region = graph.region(1);
    EXPECT_EQ(region.key, 1);
    EXPECT_EQ(region.pixels, 300);
    EXPECT_EQ(region.sum[0], 100 * (10 + 20 + 21));
    EXPECT_EQ(region.perimeter, 80);
    EXPECT_EQ(region.minX, 0);
    EXPECT_EQ(region.maxX, 29);

    // At a scale between f(B,C) and f(A,B), only B and C merge: A stays alone.
    RegionGraph again;
    setSquare(again.node(1), 10, 0, 0);
    setSquare(again.node(2), 20, 10, 0);
    setSquare(again.node(3), 21, 20, 0);
    again.addShared(1, 2, 10);
    again.addShared(2, 3, 10);
    const RegionGraph::Growth partial = again.grow(weights(std::sqrt(fbc) + 1.0));
    EXPECT_EQ(partial.merges, 1);
    EXPECT_EQ(partial.regions, 2);
    const std::vector<std::pair<int64_t, int64_t>> expectedPartial{{1, 1}, {2, 2}, {3, 2}};
    EXPECT_EQ(again.mapping(), expectedPartial);
}

TEST(RegionGraph, GrowIsOrderIndependent) {
    // A 3 x 2 lattice; equal values make ties, which the smaller key breaks.
    const int64_t keys[6] = {10, 20, 30, 40, 50, 60};
    const int64_t values[6] = {5, 5, 5, 6, 5, 9};
    struct Edge {
        int a;
        int b;
    };
    const std::vector<Edge> edges{{0, 1}, {1, 2}, {3, 4}, {4, 5}, {0, 3}, {1, 4}, {2, 5}};
    auto build = [&](const std::vector<int>& nodeOrder, const std::vector<int>& edgeOrder, bool swap) {
        RegionGraph graph;
        for (int i : nodeOrder) {
            setSquare(graph.node(keys[i]), values[i], (i % 3) * 10, (i / 3) * 10);
        }
        for (int e : edgeOrder) {
            const Edge& edge = edges[static_cast<size_t>(e)];
            if (swap) {
                graph.addShared(keys[edge.b], keys[edge.a], 10);
            } else {
                graph.addShared(keys[edge.a], keys[edge.b], 10);
            }
        }
        graph.grow(weights(12));
        return graph.mapping();
    };
    const auto first = build({0, 1, 2, 3, 4, 5}, {0, 1, 2, 3, 4, 5, 6}, false);
    const auto second = build({5, 4, 3, 2, 1, 0}, {6, 5, 4, 3, 2, 1, 0}, true);
    const auto third = build({3, 0, 5, 1, 4, 2}, {2, 6, 0, 4, 1, 5, 3}, false);
    EXPECT_EQ(first, second);
    EXPECT_EQ(first, third);
    // Something merged and something did not.
    int64_t moved = 0;
    for (const auto& entry : first) {
        moved += entry.first != entry.second ? 1 : 0;
    }
    EXPECT_GT(moved, 0);
    EXPECT_LT(moved, 5);
}

TEST(RegionGraph, GrowStopsAtScale) {
    RegionGraph graph;
    setSquare(graph.node(1), 200, 0, 0);
    setSquare(graph.node(2), 30, 10, 0);
    graph.addShared(1, 2, 10);
    const GrowthWeights w = weights(20);
    ASSERT_GE(fusionFactor(graph.node(1), graph.node(2), 10, w), w.scale * w.scale);
    const RegionGraph::Growth growth = graph.grow(w);
    EXPECT_EQ(growth.merges, 0);
    EXPECT_EQ(growth.regions, 2);
    const std::vector<std::pair<int64_t, int64_t>> expected{{1, 1}, {2, 2}};
    EXPECT_EQ(graph.mapping(), expected);
}

namespace {

// The test's own mutual best fitting over a lattice of 10 x 10 cells: every
// iteration recomputes every region's aggregates, shared lengths and factors from
// the cells, merges the mutual best pairs below scale^2, and repeats until nothing
// merges. A region is named by its smallest cell key. Only fusionFactor, checked by
// hand above, comes from the module. Returns cell key -> region key.
std::map<int64_t, int64_t> naiveGrowth(int side, const std::vector<int64_t>& values, const GrowthWeights& w) {
    const int cells = side * side;
    auto keyOf = [](int cell) { return static_cast<int64_t>(cell) + 1; };
    std::vector<int64_t> label(static_cast<size_t>(cells));
    for (int c = 0; c < cells; ++c) {
        label[static_cast<size_t>(c)] = keyOf(c);
    }
    for (;;) {
        std::map<int64_t, RegionNode> regions;
        for (int c = 0; c < cells; ++c) {
            const int64_t own = label[static_cast<size_t>(c)];
            const int64_t x = (c % side) * 10;
            const int64_t y = (c / side) * 10;
            const int64_t v = values[static_cast<size_t>(c)];
            auto found = regions.find(own);
            if (found == regions.end()) {
                RegionNode r = square(own, v, x, y);
                r.perimeter = 0;
                regions[own] = r;
                continue;
            }
            RegionNode& r = found->second;
            r.pixels += 100;
            r.sum[0] += 100 * v;
            r.sumOfSquares[0] += 100 * v * v;
            r.minX = std::min(r.minX, x);
            r.minY = std::min(r.minY, y);
            r.maxX = std::max(r.maxX, x + 9);
            r.maxY = std::max(r.maxY, y + 9);
        }
        // Perimeter: cell sides facing another region or the lattice's edge.
        // shared[{a, b}] is the length of a's sides facing b.
        std::map<std::pair<int64_t, int64_t>, int64_t> shared;
        for (int c = 0; c < cells; ++c) {
            const int cx = c % side;
            const int cy = c / side;
            const int64_t own = label[static_cast<size_t>(c)];
            const int nx[4] = {cx - 1, cx + 1, cx, cx};
            const int ny[4] = {cy, cy, cy - 1, cy + 1};
            for (int k = 0; k < 4; ++k) {
                if (nx[k] < 0 || ny[k] < 0 || nx[k] >= side || ny[k] >= side) {
                    regions[own].perimeter += 10;
                    continue;
                }
                const int64_t other = label[static_cast<size_t>(ny[k] * side + nx[k])];
                if (other != own) {
                    regions[own].perimeter += 10;
                    shared[{own, other}] += 10;
                }
            }
        }
        // Best partner of every region: least factor, ties to the smaller key.
        std::map<int64_t, std::pair<double, int64_t>> best;
        for (const auto& entry : shared) {
            const int64_t a = entry.first.first;
            const int64_t b = entry.first.second;
            const double f = fusionFactor(regions[a], regions[b], entry.second, w);
            auto it = best.find(a);
            if (it == best.end() || f < it->second.first || (f == it->second.first && b < it->second.second)) {
                best[a] = {f, b};
            }
        }
        std::map<int64_t, int64_t> rename;
        for (const auto& entry : best) {
            const int64_t a = entry.first;
            const int64_t b = entry.second.second;
            if (a < b && best[b].second == a && entry.second.first < w.scale * w.scale) {
                rename[b] = a;
            }
        }
        if (rename.empty()) {
            break;
        }
        for (int64_t& l : label) {
            auto it = rename.find(l);
            if (it != rename.end()) {
                l = it->second;
            }
        }
    }
    std::map<int64_t, int64_t> result;
    for (int c = 0; c < cells; ++c) {
        result[keyOf(c)] = label[static_cast<size_t>(c)];
    }
    return result;
}

} // namespace

TEST(RegionGraph, BruteForceReference) {
    const int side = 5;
    std::mt19937 generator(20261206u);
    std::vector<int64_t> values(static_cast<size_t>(side * side));
    for (int64_t& v : values) {
        v = static_cast<int64_t>(generator() % 8u); // portable, unlike a distribution
    }
    for (const double scale : {5.0, 20.0, 1000.0}) {
        SCOPED_TRACE(scale);
        RegionGraph graph;
        for (int c = 0; c < side * side; ++c) {
            setSquare(graph.node(c + 1), values[static_cast<size_t>(c)], (c % side) * 10, (c / side) * 10);
        }
        for (int c = 0; c < side * side; ++c) {
            const int cx = c % side;
            const int cy = c / side;
            if (cx + 1 < side) {
                graph.addShared(c + 1, c + 2, 10);
            }
            if (cy + 1 < side) {
                graph.addShared(c + 1, c + 1 + side, 10);
            }
        }
        const RegionGraph::Growth growth = graph.grow(weights(scale));
        const std::map<int64_t, int64_t> reference = naiveGrowth(side, values, weights(scale));
        const auto mapping = graph.mapping();
        ASSERT_EQ(mapping.size(), reference.size());
        int64_t regions = 0;
        for (const auto& entry : mapping) {
            EXPECT_EQ(entry.second, reference.at(entry.first)) << "cell key " << entry.first;
            regions += entry.first == entry.second ? 1 : 0;
        }
        EXPECT_EQ(growth.regions, regions);
        EXPECT_EQ(growth.merges, side * side - regions);
        // The three scales are chosen to exercise few, some and all merges.
        if (scale == 5.0) {
            EXPECT_GT(regions, 10);
        } else if (scale == 1000.0) {
            EXPECT_EQ(regions, 1);
        } else {
            EXPECT_GT(regions, 1);
            EXPECT_LT(regions, side * side);
        }
    }
}

TEST(RegionGraph, BytesHeldGrowsWithTheGraph) {
    RegionGraph graph;
    const int64_t empty = graph.bytesHeld();
    for (int64_t k = 1; k <= 100; ++k) {
        setSquare(graph.node(k), k % 7, (k % 10) * 10, (k / 10) * 10);
        if (k > 1) {
            graph.addShared(k - 1, k, 10);
        }
    }
    EXPECT_GT(graph.bytesHeld(), empty + 100 * static_cast<int64_t>(sizeof(RegionNode)));
}
