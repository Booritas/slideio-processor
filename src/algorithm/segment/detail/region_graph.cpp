// Requirements: UR-SEG-9, UR-SEG-3, UR-SEG-4, UR-SEG-5, UR-SEG-7, UR-EXE-2, UR-QA-3, UR-ALG-6, UR-ALG-8
#include "region_graph.hpp"

#include <slideio/processor/core/error.hpp>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <string>

namespace slideio::processor::detail {

namespace {

constexpr int64_t kInt64Max = std::numeric_limits<int64_t>::max();
constexpr int64_t kInt64Min = std::numeric_limits<int64_t>::min();

/// a + b, saturating at the int64_t limits in both directions.
int64_t addSat(int64_t a, int64_t b) noexcept {
    if (b > 0 && a > kInt64Max - b) {
        return kInt64Max;
    }
    if (b < 0 && a < kInt64Min - b) {
        return kInt64Min;
    }
    return a + b;
}

/// Adds `from` into `into`: aggregates add (saturating), boxes unite. The key stays.
void addInto(RegionNode& into, const RegionNode& from) noexcept {
    into.pixels = addSat(into.pixels, from.pixels);
    for (int32_t c = 0; c < kMaxBands; ++c) {
        into.sum[c] = addSat(into.sum[c], from.sum[c]);
        into.sumOfSquares[c] = addSat(into.sumOfSquares[c], from.sumOfSquares[c]);
    }
    into.perimeter = addSat(into.perimeter, from.perimeter);
    into.minX = std::min(into.minX, from.minX);
    into.minY = std::min(into.minY, from.minY);
    into.maxX = std::max(into.maxX, from.maxX);
    into.maxY = std::max(into.maxY, from.maxY);
}

/// The region of a and b merged along `shared` pixel edges: aggregates add, boxes
/// unite, perimeter l1 + l2 - 2 shared (never below 0). The smaller key is kept.
RegionNode merged(const RegionNode& a, const RegionNode& b, int64_t shared) noexcept {
    RegionNode m = a;
    addInto(m, b);
    m.key = std::min(a.key, b.key);
    const int64_t twice = shared > kInt64Max / 2 ? kInt64Max : 2 * std::max<int64_t>(shared, 0);
    m.perimeter = std::max<int64_t>(0, addSat(addSat(a.perimeter, b.perimeter), -twice));
    return m;
}

/// n sigma_c: n times the standard deviation of band c; 0 for no pixels.
double weightedSigma(const RegionNode& r, int32_t c) {
    if (r.pixels <= 0) {
        return 0.0;
    }
    const double n = static_cast<double>(r.pixels);
    const double mean = static_cast<double>(r.sum[c]) / n;
    const double variance = static_cast<double>(r.sumOfSquares[c]) / n - mean * mean;
    return n * std::sqrt(std::max(0.0, variance));
}

/// n l / sqrt(n); 0 for no pixels.
double compactnessTerm(const RegionNode& r) {
    if (r.pixels <= 0) {
        return 0.0;
    }
    const double n = static_cast<double>(r.pixels);
    return n * static_cast<double>(r.perimeter) / std::sqrt(n);
}

/// n l / b with b = 2(w + h) of the inclusive box; 0 for no pixels or an empty box.
double smoothnessTerm(const RegionNode& r) {
    if (r.pixels <= 0 || r.minX > r.maxX || r.minY > r.maxY) {
        return 0.0;
    }
    const double width = static_cast<double>(r.maxX) - static_cast<double>(r.minX) + 1.0;
    const double height = static_cast<double>(r.maxY) - static_cast<double>(r.minY) + 1.0;
    return static_cast<double>(r.pixels) * static_cast<double>(r.perimeter) / (2.0 * (width + height));
}

uint64_t packEdge(int32_t a, int32_t b) noexcept {
    const int32_t lo = std::min(a, b);
    const int32_t hi = std::max(a, b);
    return (static_cast<uint64_t>(static_cast<uint32_t>(lo)) << 32) | static_cast<uint32_t>(hi);
}

int32_t edgeFirst(uint64_t packed) noexcept { return static_cast<int32_t>(packed >> 32); }
int32_t edgeSecond(uint64_t packed) noexcept { return static_cast<int32_t>(packed & 0xffffffffu); }

/// An estimate of an unordered_map's heap: its bucket array, and per entry a heap
/// node holding the value and two pointers (the next link and a cached hash or
/// allocator overhead, depending on the standard library).
template <typename Map>
int64_t mapBytes(const Map& map) {
    const auto entry = static_cast<int64_t>(sizeof(typename Map::value_type) + 2 * sizeof(void*));
    return static_cast<int64_t>(map.size()) * entry +
           static_cast<int64_t>(map.bucket_count()) * static_cast<int64_t>(sizeof(void*));
}

} // namespace

double fusionFactor(const RegionNode& a, const RegionNode& b, int64_t shared, const GrowthWeights& w) {
    const RegionNode m = merged(a, b, shared);
    const int32_t bands = std::clamp<int32_t>(w.bands, 1, kMaxBands);
    double weightSum = 0.0;
    for (int32_t c = 0; c < bands; ++c) {
        weightSum += w.bandWeights[c];
    }
    double hColor = 0.0;
    if (weightSum > 0.0) {
        for (int32_t c = 0; c < bands; ++c) {
            const double parts = weightedSigma(a, c) + weightedSigma(b, c);
            hColor += w.bandWeights[c] / weightSum * (weightedSigma(m, c) - parts);
        }
    }
    const double hCmpct = compactnessTerm(m) - (compactnessTerm(a) + compactnessTerm(b));
    const double hSmooth = smoothnessTerm(m) - (smoothnessTerm(a) + smoothnessTerm(b));
    const double hShape = w.compactnessWeight * hCmpct + (1.0 - w.compactnessWeight) * hSmooth;
    return w.colourWeight * hColor + (1.0 - w.colourWeight) * hShape;
}

void RegionGraph::requireAccumulating(const char* member) const {
    if (grown_) {
        throw InternalError((std::string("RegionGraph::") + member + ": the graph has already grown").c_str());
    }
}

int32_t RegionGraph::indexOf(int64_t key) {
    const auto found = index_.find(key);
    if (found != index_.end()) {
        return found->second;
    }
    if (nodes_.size() >= static_cast<size_t>(std::numeric_limits<int32_t>::max())) {
        throw InternalError("RegionGraph: more nodes than an int32_t index holds");
    }
    const auto index = static_cast<int32_t>(nodes_.size());
    RegionNode node;
    node.key = key;
    nodes_.push_back(node);
    index_.emplace(key, index);
    return index;
}

RegionNode& RegionGraph::node(int64_t key) {
    requireAccumulating("node");
    return nodes_[static_cast<size_t>(indexOf(key))];
}

void RegionGraph::addShared(int64_t a, int64_t b, int64_t shared) {
    requireAccumulating("addShared");
    if (a == b) {
        throw InternalError("RegionGraph::addShared: an edge needs two distinct nodes");
    }
    const int32_t ia = indexOf(a);
    const int32_t ib = indexOf(b);
    int64_t& length = edges_[packEdge(ia, ib)];
    length = addSat(length, shared);
}

int64_t RegionGraph::shared(int64_t a, int64_t b) const {
    const auto fa = index_.find(a);
    const auto fb = index_.find(b);
    if (fa == index_.end() || fb == index_.end() || a == b) {
        return 0;
    }
    if (!grown_) {
        const auto edge = edges_.find(packEdge(fa->second, fb->second));
        return edge == edges_.end() ? 0 : edge->second;
    }
    const int32_t lo = std::min(fa->second, fb->second);
    const int32_t hi = std::max(fa->second, fb->second);
    for (const Edge& edge : growthEdges_) {
        if (edge.a == lo && edge.b == hi) {
            return edge.shared;
        }
    }
    return 0;
}

void RegionGraph::combine(const RegionGraph& other) {
    requireAccumulating("combine");
    other.requireAccumulating("combine");
    if (&other == this) {
        const RegionGraph copy = other;
        combine(copy);
        return;
    }
    for (const RegionNode& from : other.nodes_) {
        addInto(nodes_[static_cast<size_t>(indexOf(from.key))], from);
    }
    for (const auto& edge : other.edges_) {
        const int64_t a = other.nodes_[static_cast<size_t>(edgeFirst(edge.first))].key;
        const int64_t b = other.nodes_[static_cast<size_t>(edgeSecond(edge.first))].key;
        addShared(a, b, edge.second);
    }
}

int64_t RegionGraph::nodeCount() const { return static_cast<int64_t>(nodes_.size()); }

int64_t RegionGraph::edgeCount() const {
    return static_cast<int64_t>(grown_ ? growthEdges_.size() : edges_.size());
}

void RegionGraph::dropEmptyNodes() {
    requireAccumulating("dropEmptyNodes");
    std::vector<int32_t> remap(nodes_.size(), -1);
    std::vector<RegionNode> kept;
    kept.reserve(nodes_.size());
    for (size_t i = 0; i < nodes_.size(); ++i) {
        if (nodes_[i].pixels > 0) {
            remap[i] = static_cast<int32_t>(kept.size());
            kept.push_back(nodes_[i]);
        }
    }
    if (kept.size() == nodes_.size()) {
        return;
    }
    std::unordered_map<uint64_t, int64_t> edges;
    for (const auto& edge : edges_) {
        const int32_t a = remap[static_cast<size_t>(edgeFirst(edge.first))];
        const int32_t b = remap[static_cast<size_t>(edgeSecond(edge.first))];
        if (a >= 0 && b >= 0) {
            edges.emplace(packEdge(a, b), edge.second);
        }
    }
    nodes_ = std::move(kept);
    edges_ = std::move(edges);
    index_.clear();
    for (size_t i = 0; i < nodes_.size(); ++i) {
        index_.emplace(nodes_[i].key, static_cast<int32_t>(i));
    }
}

RegionGraph::Growth RegionGraph::grow(const GrowthWeights& w) {
    requireAccumulating("grow");
    grown_ = true;
    const size_t n = nodes_.size();

    // Order the nodes by key: from here on a smaller index is a smaller key, so the
    // tie-break and the surviving key do not depend on the order of insertion.
    std::vector<int32_t> byKey(n);
    std::iota(byKey.begin(), byKey.end(), 0);
    std::sort(byKey.begin(), byKey.end(), [this](int32_t l, int32_t r) {
        return nodes_[static_cast<size_t>(l)].key < nodes_[static_cast<size_t>(r)].key;
    });
    std::vector<int32_t> remap(n);
    std::vector<RegionNode> sorted;
    sorted.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        remap[static_cast<size_t>(byKey[i])] = static_cast<int32_t>(i);
        sorted.push_back(nodes_[static_cast<size_t>(byKey[i])]);
    }
    nodes_ = std::move(sorted);
    for (auto& entry : index_) {
        entry.second = remap[static_cast<size_t>(entry.second)];
    }
    growthEdges_.clear();
    growthEdges_.reserve(edges_.size());
    for (const auto& edge : edges_) {
        const int32_t a = remap[static_cast<size_t>(edgeFirst(edge.first))];
        const int32_t b = remap[static_cast<size_t>(edgeSecond(edge.first))];
        growthEdges_.push_back(Edge{std::min(a, b), std::max(a, b), edge.second});
    }
    std::unordered_map<uint64_t, int64_t>().swap(edges_);
    const auto byEnds = [](const Edge& l, const Edge& r) { return l.a != r.a ? l.a < r.a : l.b < r.b; };
    std::sort(growthEdges_.begin(), growthEdges_.end(), byEnds);

    parent_.resize(n);
    std::iota(parent_.begin(), parent_.end(), 0);

    struct Best {
        double factor = 0.0;
        int32_t partner = -1;
        int64_t shared = 0;
    };
    std::vector<Best> best(n);
    const auto offer = [](Best& b, double factor, int32_t partner, int64_t shared) {
        if (b.partner < 0 || factor < b.factor || (factor == b.factor && partner < b.partner)) {
            b = Best{factor, partner, shared};
        }
    };
    const double threshold = w.scale * w.scale;

    // The fixed point. Every edge joins two regions (roots of parent_), so each
    // iteration's factors are those of the current regions. A merged pair's
    // larger index points to its smaller one, which stays a root within the
    // iteration, as each region merges with at most its one mutual best.
    Growth growth;
    for (;;) {
        std::fill(best.begin(), best.end(), Best{});
        for (const Edge& edge : growthEdges_) {
            const double factor = fusionFactor(nodes_[static_cast<size_t>(edge.a)],
                                               nodes_[static_cast<size_t>(edge.b)], edge.shared, w);
            offer(best[static_cast<size_t>(edge.a)], factor, edge.b, edge.shared);
            offer(best[static_cast<size_t>(edge.b)], factor, edge.a, edge.shared);
        }
        int64_t merges = 0;
        for (size_t a = 0; a < n; ++a) {
            const Best& mine = best[a];
            if (mine.partner <= static_cast<int32_t>(a) || !(mine.factor < threshold)) {
                continue;
            }
            const auto b = static_cast<size_t>(mine.partner);
            if (best[b].partner != static_cast<int32_t>(a)) {
                continue;
            }
            nodes_[a] = merged(nodes_[a], nodes_[b], mine.shared);
            parent_[b] = static_cast<int32_t>(a);
            ++merges;
        }
        if (merges == 0) {
            break;
        }
        growth.merges += merges;
        // Rebuild the edges on the regions: a merged node's edges move to its
        // partner, the pair's own edge disappears and parallel edges are summed.
        for (Edge& edge : growthEdges_) {
            const int32_t a = parent_[static_cast<size_t>(edge.a)];
            const int32_t b = parent_[static_cast<size_t>(edge.b)];
            edge.a = std::min(a, b);
            edge.b = std::max(a, b);
        }
        growthEdges_.erase(std::remove_if(growthEdges_.begin(), growthEdges_.end(),
                                          [](const Edge& edge) { return edge.a == edge.b; }),
                           growthEdges_.end());
        std::sort(growthEdges_.begin(), growthEdges_.end(), byEnds);
        size_t out = 0;
        for (size_t i = 0; i < growthEdges_.size(); ++i) {
            if (out > 0 && growthEdges_[out - 1].a == growthEdges_[i].a && growthEdges_[out - 1].b == growthEdges_[i].b) {
                growthEdges_[out - 1].shared = addSat(growthEdges_[out - 1].shared, growthEdges_[i].shared);
            } else {
                growthEdges_[out++] = growthEdges_[i];
            }
        }
        growthEdges_.resize(out);
    }

    // Flatten: every parent is a smaller index, so ascending order resolves a node
    // after the node it points to.
    for (size_t i = 0; i < n; ++i) {
        parent_[i] = parent_[static_cast<size_t>(parent_[i])];
        growth.regions += parent_[i] == static_cast<int32_t>(i) ? 1 : 0;
    }
    return growth;
}

std::vector<std::pair<int64_t, int64_t>> RegionGraph::mapping() const {
    std::vector<std::pair<int64_t, int64_t>> result;
    result.reserve(nodes_.size());
    for (size_t i = 0; i < nodes_.size(); ++i) {
        const int64_t key = nodes_[i].key;
        result.emplace_back(key, grown_ ? nodes_[static_cast<size_t>(parent_[i])].key : key);
    }
    if (!grown_) {
        std::sort(result.begin(), result.end());
    }
    return result;
}

const RegionNode& RegionGraph::region(int64_t regionKey) const {
    const auto found = index_.find(regionKey);
    if (found == index_.end() ||
        (grown_ && parent_[static_cast<size_t>(found->second)] != found->second)) {
        throw InternalError("RegionGraph::region: the key names no region");
    }
    return nodes_[static_cast<size_t>(found->second)];
}

int64_t RegionGraph::bytesHeld() const {
    return static_cast<int64_t>(nodes_.capacity() * sizeof(RegionNode) + growthEdges_.capacity() * sizeof(Edge) +
                                parent_.capacity() * sizeof(int32_t)) +
           mapBytes(index_) + mapBytes(edges_);
}

} // namespace slideio::processor::detail
