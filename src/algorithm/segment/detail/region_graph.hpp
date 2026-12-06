// Requirements: UR-SEG-9, UR-SEG-3, UR-SEG-4, UR-SEG-5, UR-SEG-7, UR-EXE-2, UR-QA-3, UR-ALG-6, UR-ALG-8
#pragma once

#include <cstdint>
#include <limits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace slideio::processor::detail {

/// The most bands segment.multiresolution's homogeneity criterion reads.
constexpr int32_t kMaxBands = 4;

/// The exact aggregates of one seed region, or of a region merged from seeds.
/// Every field is an integer, so aggregates gathered tile by tile add up to the
/// same values in any order; sums saturate at the int64_t limits.
struct RegionNode {
    /// The seed key; after growth, the region's smallest seed key.
    int64_t key = 0;
    /// n: the region's pixel count.
    int64_t pixels = 0;
    /// Sigma_c: the sum of band c over the region's pixels.
    int64_t sum[kMaxBands] = {};
    /// Sigma^2_c: the sum of the squares of band c over the region's pixels.
    int64_t sumOfSquares[kMaxBands] = {};
    /// l: the pixel edges of the region facing another seed or the level's edge.
    int64_t perimeter = 0;
    /// Left column of the bounding box in level pixels, inclusive; minX > maxX means empty.
    int64_t minX = std::numeric_limits<int64_t>::max();
    /// Top row of the bounding box in level pixels, inclusive.
    int64_t minY = std::numeric_limits<int64_t>::max();
    /// Right column of the bounding box in level pixels, inclusive.
    int64_t maxX = std::numeric_limits<int64_t>::min();
    /// Bottom row of the bounding box in level pixels, inclusive.
    int64_t maxY = std::numeric_limits<int64_t>::min();
};

/// The parameters of the fusion factor and of growth's stopping rule.
struct GrowthWeights {
    /// Growth merges a pair only while its fusion factor is below scale^2.
    double scale;
    /// w_colour: the weight of spectral homogeneity against shape, in [0, 1].
    double colourWeight;
    /// w_cmpct: the weight of compactness against smoothness within shape, in [0, 1].
    double compactnessWeight;
    /// w_c of each band; the first `bands` are normalised to sum 1. The caller
    /// guarantees a positive sum.
    double bandWeights[kMaxBands];
    /// How many bands the nodes hold, 1..kMaxBands.
    int32_t bands;
};

/// The fusion factor of merging a and b, which share `shared` pixel edges
/// (Baatz & Schaepe 2000; feasibility note section 2), with 3 the merged region:
/// h_color = sum_c w_c (n3 sigma3c - n1 sigma1c - n2 sigma2c), with
/// sigma = sqrt(max(0, Sigma^2/n - (Sigma/n)^2)); h_cmpct = n3 l3/sqrt(n3) -
/// n1 l1/sqrt(n1) - n2 l2/sqrt(n2); h_smooth = n3 l3/b3 - n1 l1/b1 - n2 l2/b2, with
/// l3 = l1 + l2 - 2 shared and b the inclusive bounding box's perimeter 2(w + h);
/// f = w_colour h_color + (1 - w_colour)(w_cmpct h_cmpct + (1 - w_cmpct) h_smooth).
/// Band weights are normalised to sum 1. A node with no pixels or an empty box
/// contributes 0 to a term instead of dividing by 0. Symmetric bit for bit:
/// fusionFactor(a, b, s, w) == fusionFactor(b, a, s, w), as the two nodes' terms
/// are added before they are subtracted.
double fusionFactor(const RegionNode& a, const RegionNode& b, int64_t shared, const GrowthWeights& w);

/// The region adjacency graph of segment.multiresolution: one node of exact
/// aggregates per seed and the shared boundary length of every adjacent pair,
/// accumulated per tile, combined across tiles, then grown by local mutual best
/// fitting. Accumulation (node, addShared, combine, dropEmptyNodes) precedes one
/// grow(); after it the graph is read only through mapping(), region(),
/// nodeCount(), edgeCount() and bytesHeld(), and the accumulating members throw
/// InternalError.
class RegionGraph {
public:
    /// The outcome of grow().
    struct Growth {
        /// How many pairwise merges growth made.
        int64_t merges = 0;
        /// How many regions remain.
        int64_t regions = 0;
    };

    /// The node of `key`, created empty first if absent; the caller adds its pixels.
    /// The reference is valid until the next node(), addShared() or combine().
    RegionNode& node(int64_t key);
    /// Adds `shared` to the edge between a and b (a != b; unordered), creating the
    /// nodes empty if absent.
    void addShared(int64_t a, int64_t b, int64_t shared);
    /// The shared length of the edge between a and b; 0 if there is none.
    int64_t shared(int64_t a, int64_t b) const;
    /// Adds `other` into this graph: nodes of one key add field by field (sums
    /// saturating) and their boxes unite, a node absent here is copied, edges add.
    /// Exactly associative and commutative.
    void combine(const RegionGraph& other);
    /// The number of nodes; after grow(), of seeds (merged or not).
    int64_t nodeCount() const;
    /// The number of edges; after grow(), of edges between the final regions.
    int64_t edgeCount() const;
    /// Drops the nodes with no pixels and their edges.
    void dropEmptyNodes();
    /// Local mutual best fitting to a fixed point. The nodes are first ordered by
    /// key, so every index order is the key order and nothing depends on the order
    /// of insertion. Each iteration computes, from the current regions' edges,
    /// every region's best partner: its neighbour of least fusion factor, ties to
    /// the smaller key. The pairs whose members are each other's best and whose
    /// factor is below scale^2 merge, the merged region keeping the smaller key,
    /// perimeter l1 + l2 - 2 shared. The edges are then rebuilt on the regions,
    /// parallel edges summed, and the next iteration starts; the loop ends after
    /// the first iteration that merges nothing. Every iteration with a merge
    /// lowers the region count, so the loop ends after at most nodeCount()
    /// iterations. Call once, after dropEmptyNodes().
    Growth grow(const GrowthWeights& w);
    /// Every original key with its region's key, sorted by original key. Before
    /// grow(), every key maps to itself.
    std::vector<std::pair<int64_t, int64_t>> mapping() const;
    /// The aggregates of the region of key `regionKey`: after grow(), a region's
    /// smallest seed key; before it, any node's key. Throws InternalError for a key
    /// that names no region.
    const RegionNode& region(int64_t regionKey) const;
    /// The bytes the containers hold: the node, growth-edge and union-find vectors'
    /// capacities times their element sizes, plus, per unordered_map, the bucket
    /// array and an estimate of each entry's heap node (its value and two
    /// pointers). Growth's transient per-iteration vectors are not counted. A
    /// measurement aid for the accumulated-state test, not an exact heap figure.
    int64_t bytesHeld() const;

private:
    /// An edge between node indices a < b, used during growth.
    struct Edge {
        int32_t a;
        int32_t b;
        int64_t shared;
    };

    /// The index of `key`, creating an empty node if absent.
    int32_t indexOf(int64_t key);
    /// Throws InternalError if grow() has run.
    void requireAccumulating(const char* member) const;

    std::vector<RegionNode> nodes_;
    std::unordered_map<int64_t, int32_t> index_;
    /// Packed (indexA << 32 | indexB), indexA < indexB, to the shared length.
    std::unordered_map<uint64_t, int64_t> edges_;
    std::vector<Edge> growthEdges_;
    /// After grow(), every node index's region index (flattened).
    std::vector<int32_t> parent_;
    bool grown_ = false;
};

} // namespace slideio::processor::detail
