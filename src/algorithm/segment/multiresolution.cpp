// Requirements: UR-SEG-9, UR-SEG-3, UR-SEG-4, UR-SEG-5, UR-SEG-7, UR-EXE-2, UR-QA-3, UR-ALG-6, UR-ALG-8
// InternalWatershed seeding is the "lattice flood": gradient first, then distance to the claiming seed's lattice
// point, markers nudged to the 3 x 3 gradient minimum when s >= 3, and no front claiming a pixel further than
// maximumMarkerSpacingPx (Chebyshev) from its seed's lattice point. A static surface of distance to the nearest
// lattice point was rejected because pixels beside an edge rise towards a point across it that floods nothing,
// and joined along the edge they carry the first front to touch them its whole length; an unbounded flood was
// rejected because on texture a front runs along connected low-gradient channels far from its seed. Bounded,
// fronts stay in balls of radius spacing, so a tile pixel's claim depends only on seeds within spacing of it and
// on their balls, all inside the halo of 2 * spacing + 2; and as seedScalePx <= spacing, every level pixel lies
// within spacing of a lattice point. A pixel the bounded flood still leaves unclaimed (its near seeds cut off by
// fronts that may not claim it) joins its nearest lattice point (Chebyshev, ties to the smaller key); the fallback
// keeps the assignment total and local, a pure function of the pixel's level coordinates, so no reach error exists.
#include <slideio/processor/algorithm/segment/segment.hpp>

#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/raster_mask.hpp>

#include "detail/bag.hpp"
#include "detail/builtin_factory.hpp"
#include "detail/builtin_operations.hpp"
#include "detail/flood.hpp"
#include "detail/measurement_finish.hpp"
#include "detail/region_emit.hpp"
#include "detail/region_label.hpp"
#include "detail/region_trace.hpp"
#include "detail/sample_codec.hpp"
#include "segment/detail/region_graph.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <memory>
#include <queue>
#include <string>
#include <utility>
#include <vector>

namespace slideio::processor {

namespace detail {

// The values MultiresolutionParameters holds, one member per key of the bag.
struct MultiresolutionValues {
    double scale = 50.0;
    double colourWeight = 0.9;
    double compactnessWeight = 0.5;
    std::vector<double> bandWeights; // empty: every band weighs the same
    PartitionSource partition = PartitionSource::InternalWatershed;
    std::string auxiliaryName;
    int32_t seedScalePx = 0; // 0: derived when the run is validated
    int32_t maximumMarkerSpacingPx = 64;
    int64_t minimumRegionSizePx = 0; // 0: no check
    MeasurementSelection measurements = MeasurementSelection::standard();
    std::string targetLayer; // empty: the run's only bound layer
};

struct MultiresolutionParametersAccess {
    // Null for moved-from parameters.
    static const MultiresolutionValues* values(const MultiresolutionParameters& parameters) noexcept;
};

} // namespace detail

class MultiresolutionParameters::Impl : public detail::MultiresolutionValues {};

namespace detail {

const MultiresolutionValues* MultiresolutionParametersAccess::values(
    const MultiresolutionParameters& parameters) noexcept {
    return parameters.impl_.get();
}

} // namespace detail

namespace {

constexpr const char* kName = "segment.multiresolution";
constexpr const char* const kPartitionSpellings[] = {"InternalWatershed", "AuxiliaryRaster"};
// The largest spacing, as segment.watershed's Drop mode limits it: the halo,
// 2 * spacing + 2, then fits an int32 with room to spare.
constexpr int64_t kMaximumSpacingPx = 536870911;
static_assert(2 * kMaximumSpacingPx + 2 <= std::numeric_limits<int32_t>::max(), "the halo fits an int32");

// Placeholders Task 9 tunes against the allocation meter: the working set of
// one accumulate() or apply() call per halo'd pixel, and what does not scale
// with the tile.
constexpr int64_t kBytesPerPixel = 320;
constexpr int64_t kBytesPerTile = 16384;
// The state an instance holds beyond its seeds: the graph's containers.
constexpr int64_t kStateBytes = 4096;
// The state one seed adds to the region graph: its aggregates, its adjacency
// and the bookkeeping of growth. A placeholder Task 9 tunes.
constexpr int64_t kBytesPerSeed = 384;

[[noreturn]] void fail(const std::string& problem) {
    throw InvalidArgumentError((std::string(kName) + ": " + problem).c_str());
}

[[noreturn]] void internal(const std::string& problem) {
    throw InternalError((std::string(kName) + ": " + problem).c_str());
}

void checkNotMovedFrom(const void* impl) {
    if (impl == nullptr) {
        throw InvalidArgumentError("MultiresolutionParameters: the parameters were moved from");
    }
}

int64_t multiplySaturating(int64_t a, int64_t b) {
    if (a <= 0 || b <= 0) {
        return 0;
    }
    if (a > std::numeric_limits<int64_t>::max() / b) {
        return std::numeric_limits<int64_t>::max();
    }
    return a * b;
}

// ceil(sqrt(a)) for a > 0, exactly: q * q >= a > (q - 1) * (q - 1). The
// squares stay within uint64_t, since q is at most 3037000500.
int64_t ceilSqrt(int64_t a) {
    auto q = static_cast<uint64_t>(std::ceil(std::sqrt(static_cast<double>(a))));
    const auto target = static_cast<uint64_t>(a);
    while (q > 1 && (q - 1) * (q - 1) >= target) {
        --q;
    }
    while (q * q < target) {
        ++q;
    }
    return static_cast<int64_t>(q);
}

// The seeds a lattice of spacing @p scale places in @p pixels level pixels,
// whatever their shape: (ceil(sqrt(pixels)) / scale + 2)^2, the + 2 covering
// partial cells on either side. Saturates; 0 for no pixels.
int64_t seedsIn(int64_t pixels, int32_t scale) {
    if (pixels <= 0) {
        return 0;
    }
    const int64_t s = scale < 1 ? 1 : scale;
    const int64_t side = ceilSqrt(pixels) / s + 2;
    return multiplySaturating(side, side);
}

// Floods @p gradient (width x height, index y * width + x; -1 is background,
// never flooded) from the pixels of @p seeds marked with their own index; the
// rest hold detail::kUnreached. Afterwards each reached pixel holds its seed
// pixel's index. @p latticePoint gives a seed pixel's lattice point, as a
// (column, row) pair in the same coordinates; a marker may lie beside it. No
// pixel further than @p bound (Chebyshev) from a seed's lattice point is
// offered that seed, so each front stays within that ball.
//
// A seeded flood in the order of the surface -g - 1 - d / (s + 1): pixels
// flood by gradient g, ascending. Among the offers for one pixel the one
// through the lower gradient wins, then the nearer seed: d (Chebyshev), then
// the squared Euclidean distance; then the smaller seed index. Pixel and seed
// indices order pixels as level coordinates do, so the order does not depend
// on where the context lies.
// - An offer's gradient is the lower of the offering pixel's and the
//   pixel's own: a pixel on an edge joins the side of its flat neighbour,
//   as a watershed pixel joins its neighbour of highest precedence, while a
//   marker on an edge (or on the level's border, where samples beyond read
//   0) still grows into the flat side next to it.
// - d is measured to the lattice point of the seed offering the pixel, not
//   to the nearest lattice point: a pixel whose nearest lattice point lies
//   across an edge, or beyond the level, would otherwise rise towards a point
//   that floods nothing, and such pixels, joined along a straight edge, would
//   carry the first front to reach them along the whole edge. Measured to
//   the lattice point rather than to the marker, and with Chebyshev ties
//   (where one axis dominates for both seeds) broken by the Euclidean
//   distance, the cells of a flat area are the lattice's own squares.
// Each flooded pixel offers its side neighbours its seed; a pixel takes the
// first offer to leave the queue.
template <typename LatticePoint>
void floodFromSeeds(const std::vector<int32_t>& gradient, std::vector<int32_t>& seeds, int64_t width,
                    int64_t height, LatticePoint latticePoint, int64_t bound) {
    // How good an offer is, best first: via, then the distances.
    struct Rank {
        int32_t via; // the lower of the offering pixel's gradient and the pixel's
        int32_t chebyshev;
        int64_t squared;
        bool operator<(const Rank& other) const {
            if (via != other.via) {
                return via < other.via;
            }
            if (chebyshev != other.chebyshev) {
                return chebyshev < other.chebyshev;
            }
            return squared < other.squared;
        }
    };
    struct Offer {
        int32_t g;
        int32_t pixel;
        int32_t seed;
        Rank rank;
    };
    const auto later = [](const Offer& a, const Offer& b) {
        if (a.g != b.g) {
            return a.g > b.g;
        }
        if (a.rank < b.rank || b.rank < a.rank) {
            return b.rank < a.rank;
        }
        if (a.pixel != b.pixel) {
            return a.pixel > b.pixel;
        }
        return a.seed > b.seed;
    };
    std::priority_queue<Offer, std::vector<Offer>, decltype(later)> queue(later);
    // The best offer each pixel has had so far: a worse one is not queued.
    std::vector<Rank> best(seeds.size(), Rank{std::numeric_limits<int32_t>::max(),
                                              std::numeric_limits<int32_t>::max(),
                                              std::numeric_limits<int64_t>::max()});
    const auto offerNeighbours = [&](int64_t i) {
        const int32_t seed = seeds[static_cast<size_t>(i)];
        // A marker on the background ring offers through the pixel's own gradient.
        const int32_t from = gradient[static_cast<size_t>(i)] < 0 ? std::numeric_limits<int32_t>::max()
                                                                   : gradient[static_cast<size_t>(i)];
        const std::pair<int64_t, int64_t> point = latticePoint(seed);
        const auto offer = [&](int64_t n) {
            const auto at = static_cast<size_t>(n);
            if (seeds[at] != detail::kUnreached || gradient[at] < 0) {
                return;
            }
            const int64_t dx = std::abs(n % width - point.first);
            const int64_t dy = std::abs(n / width - point.second);
            if (dx > bound || dy > bound) {
                return;
            }
            const Rank rank{std::min(from, gradient[at]), static_cast<int32_t>(std::max(dx, dy)), dx * dx + dy * dy};
            if (best[at] < rank) {
                return;
            }
            best[at] = rank;
            queue.push(Offer{gradient[at], static_cast<int32_t>(n), seed, rank});
        };
        const int64_t x = i % width;
        const int64_t y = i / width;
        if (y > 0) {
            offer(i - width);
        }
        if (x > 0) {
            offer(i - 1);
        }
        if (x + 1 < width) {
            offer(i + 1);
        }
        if (y + 1 < height) {
            offer(i + width);
        }
    };
    for (size_t i = 0; i < seeds.size(); ++i) {
        if (seeds[i] >= 0) {
            offerNeighbours(static_cast<int64_t>(i));
        }
    }
    while (!queue.empty()) {
        const Offer top = queue.top();
        queue.pop();
        if (seeds[static_cast<size_t>(top.pixel)] != detail::kUnreached) {
            continue;
        }
        seeds[static_cast<size_t>(top.pixel)] = top.seed;
        offerNeighbours(top.pixel);
    }
}

class MultiresolutionOperation : public Operation {
public:
    explicit MultiresolutionOperation(const detail::MultiresolutionValues& p)
        : values_(p), plan_(p.measurements, 0.0, 0.0, true) {
        parameters_.setDouble("scale", p.scale)
            .setDouble("colourWeight", p.colourWeight)
            .setDouble("compactnessWeight", p.compactnessWeight)
            .setString("partitionSource", kPartitionSpellings[static_cast<int32_t>(p.partition)])
            .setString("auxiliaryName", p.auxiliaryName.c_str())
            .setInt("seedScalePx", p.seedScalePx)
            .setInt("maximumMarkerSpacingPx", p.maximumMarkerSpacingPx)
            .setInt("minimumRegionSizePx", p.minimumRegionSizePx)
            .setString("measurements", detail::formatMeasurementSelection(p.measurements).c_str());
        if (!p.bandWeights.empty()) {
            parameters_.setDoubleArray("bandWeights", p.bandWeights.data(),
                                       static_cast<int32_t>(p.bandWeights.size()));
        }
        if (!p.targetLayer.empty()) {
            parameters_.setString("targetLayer", p.targetLayer.c_str());
        }
    }

    const char* name() const override { return kName; }
    ChannelArity arity() const override { return ChannelArity::Joint; }
    // The colour term sums over the bands, so one accumulator type serves them all.
    bool requiresUniformTypes() const override { return true; }
    // The integer types whose sums of squares stay exact in int64_t aggregates.
    DataTypeSet supportedTypes() const override {
        return DataTypeSet().add(DataType::Byte).add(DataType::Int8).add(DataType::UInt16).add(DataType::Int16);
    }
    // InternalWatershed: a tile pixel's seed depends on markers within the
    // spacing, flooded over a gradient that reads one pixel further; the one
    // more keeps the pixels just beyond in view. AuxiliaryRaster: the partition
    // is given, and a seed's perimeter and shared boundaries need the side
    // neighbours only.
    Halo halo() const override {
        return Halo::uniform(values_.partition == PartitionSource::AuxiliaryRaster
                                 ? 1
                                 : 2 * values_.maximumMarkerSpacingPx + 2);
    }
    DataType outputType(DataType) const override { return DataType::Int32; }
    int32_t outputPlaneCount(int32_t inputPlaneCount) const override {
        if (inputPlaneCount < 1 || inputPlaneCount > 1 + detail::kMaxMeasuredPlanes) {
            fail("takes one to four planes");
        }
        if (!values_.bandWeights.empty() && static_cast<int64_t>(values_.bandWeights.size()) != inputPlaneCount) {
            fail("parameter 'bandWeights' must have one weight per input plane");
        }
        return 1;
    }
    const OperationParameters& parameters() const override { return parameters_; }
    bool producesObjects() const override { return true; }
    bool objectsAreEightConnected() const override { return false; }
    bool finishObject(ObjectRecord& record, const ObjectFinishContext& context) const override {
        return plan_.finish(record, context);
    }
    int64_t workingSetBytesPerLevelPixel() const override { return kBytesPerPixel; }
    int64_t workingSetBytesPerTile() const override { return kBytesPerTile; }

    bool needsGlobalContext() const override { return true; }
    int64_t accumulatedStateBytes(int32_t) const override { return kStateBytes; }
    // The region graph holds one node per seed. A supplied partition is let
    // through at up to twice the lattice's density, so it declares twice.
    int64_t accumulatedStateBytesOver(int64_t levelPixels, int32_t) const override {
        const int64_t perSeed =
            values_.partition == PartitionSource::AuxiliaryRaster ? 2 * kBytesPerSeed : kBytesPerSeed;
        return multiplySaturating(seedsIn(levelPixels, values_.seedScalePx), perSeed);
    }

    // The first pass: each pixel of the tile inside the level (and admitted by
    // the run's restriction, when there is one) adds itself to its seed's
    // node, and each pair of such side neighbours of different seeds one pixel
    // edge to their shared boundary, counted for the tile pixel's right and
    // lower neighbour only, so every edge is counted by one tile. A seed seen
    // only in the halo enters the graph empty, as an edge's end, and a seed
    // owning no admitted pixel is dropped before growth: a restricted run
    // segments the restriction alone.
    void accumulate(const OperationContext& context) override {
        const Seeding seeding = seedTile(context);
        const BlockView& in = context.input();
        const int32_t planes = in.planeCount();
        if (bands_ != 0 && bands_ != planes) {
            internal("the tiles do not have the same planes");
        }
        bands_ = planes;
        const Rect64 tile = context.tileRectAtLevel();
        const Rect64 halo = context.haloRectAtLevel();
        const Rect64 level = context.levelRectAtLevel();
        const int64_t width = halo.width;
        const RasterMask* admitted = context.mask();
        // A pixel outside the level, or outside the run's restriction, has no seed.
        const auto seedOf = [&](int64_t lx, int64_t ly) -> int32_t {
            if (!level.contains(Point64{lx, ly}) || (admitted != nullptr && !admitted->test(Point64{lx, ly}))) {
                return -1;
            }
            return seeding.seedOfPixel[static_cast<size_t>((ly - halo.y) * width + lx - halo.x)];
        };
        for (int64_t ly = tile.y; ly < tile.y + tile.height; ++ly) {
            for (int64_t lx = tile.x; lx < tile.x + tile.width; ++lx) {
                const int32_t seed = seedOf(lx, ly);
                if (seed < 0) {
                    continue;
                }
                const int64_t key = seeding.keyOfSeed[static_cast<size_t>(seed)];
                {
                    detail::RegionNode& node = graph_.node(key);
                    ++node.pixels;
                    for (int32_t c = 0; c < planes; ++c) {
                        const int64_t value = sampleAt(in, c, lx - halo.x, ly - halo.y);
                        node.sum[c] += value;
                        node.sumOfSquares[c] += value * value;
                    }
                    node.minX = std::min(node.minX, lx);
                    node.minY = std::min(node.minY, ly);
                    node.maxX = std::max(node.maxX, lx);
                    node.maxY = std::max(node.maxY, ly);
                    // Outside the level, or another seed's (or none).
                    node.perimeter += (seedOf(lx - 1, ly) != seed ? 1 : 0) + (seedOf(lx + 1, ly) != seed ? 1 : 0) +
                                      (seedOf(lx, ly - 1) != seed ? 1 : 0) + (seedOf(lx, ly + 1) != seed ? 1 : 0);
                }
                // The node reference is not used past here: addShared may move it.
                for (const int32_t neighbour : {seedOf(lx + 1, ly), seedOf(lx, ly + 1)}) {
                    if (neighbour >= 0 && neighbour != seed) {
                        graph_.addShared(key, seeding.keyOfSeed[static_cast<size_t>(neighbour)], 1);
                    }
                }
            }
        }
    }

    void combine(const Operation& other) override {
        const auto* o = dynamic_cast<const MultiresolutionOperation*>(&other);
        if (o == nullptr) {
            internal("cannot combine with an operation of another kind");
        }
        if (bands_ != 0 && o->bands_ != 0 && bands_ != o->bands_) {
            internal("the tiles do not have the same planes");
        }
        if (bands_ == 0) {
            bands_ = o->bands_;
        }
        graph_.combine(o->graph_);
    }

    // Grows the seeds into regions and keeps only which region each seed
    // joined; the graph is freed.
    void finalizeAccumulation() override {
        graph_.dropEmptyNodes();
        detail::GrowthWeights weights{};
        weights.scale = values_.scale;
        weights.colourWeight = values_.colourWeight;
        weights.compactnessWeight = values_.compactnessWeight;
        // No tile accumulated: no node either, and the band count is moot.
        weights.bands = bands_ == 0 ? 1 : bands_;
        for (int32_t c = 0; c < detail::kMaxBands; ++c) {
            if (values_.bandWeights.empty()) {
                weights.bandWeights[c] = 1.0;
            } else {
                weights.bandWeights[c] =
                    static_cast<size_t>(c) < values_.bandWeights.size() ? values_.bandWeights[static_cast<size_t>(c)]
                                                                        : 0.0;
            }
        }
        const int64_t edges = graph_.edgeCount();
        const detail::RegionGraph::Growth growth = graph_.grow(weights);
        if (values_.partition == PartitionSource::InternalWatershed && edges > 0 && growth.merges == 0) {
            fail("no seeds merged: scale is finer than seedScalePx can express; raise scale or lower seedScalePx");
        }
        mapping_ = graph_.mapping();
        graph_ = detail::RegionGraph();
        finalized_ = true;
    }

    // The second pass: the same seeding, each seed's pixels labelled with its
    // region's key, the regions traced and emitted with that key as the join
    // key, so the parts tiles emit of one region are joined. Pixels the run's
    // restriction does not admit are background, as accumulate() left them
    // out of the regions.
    void apply(OperationContext& context) override {
        if (!finalized_) {
            internal("apply() before finalizeAccumulation()");
        }
        BlockView& out = context.output();
        const Rect64 tile = context.tileRectAtLevel();
        if (out.planeCount() != 1 || out.planeType(0) != DataType::Int32 || out.width() != tile.width ||
            out.height() != tile.height || out.planeRowStrideBytes(0) % 4 != 0) {
            internal("the output is not one Int32 plane of the tile");
        }
        const Seeding seeding = seedTile(context);
        const Rect64 halo = context.haloRectAtLevel();
        const Rect64 level = context.levelRectAtLevel();
        // Each seed's region key; -1 for a seed absent from the mapping, which
        // owned no pixel of the run's region: its pixels are background.
        std::vector<int64_t> regionOfSeed(seeding.keyOfSeed.size(), -1);
        for (size_t k = 0; k < regionOfSeed.size(); ++k) {
            const int64_t key = seeding.keyOfSeed[k];
            const auto found = std::lower_bound(
                mapping_.begin(), mapping_.end(), key,
                [](const std::pair<int64_t, int64_t>& entry, int64_t value) { return entry.first < value; });
            if (found != mapping_.end() && found->first == key) {
                regionOfSeed[k] = found->second;
            }
        }
        const RasterMask* admitted = context.mask();
        const auto regionAt = [&](int64_t x, int64_t y) -> int64_t {
            const Point64 at{tile.x + x, tile.y + y};
            if (!level.contains(at) || (admitted != nullptr && !admitted->test(at))) {
                return -1;
            }
            const int32_t seed =
                seeding.seedOfPixel[static_cast<size_t>((at.y - halo.y) * halo.width + at.x - halo.x)];
            return seed < 0 ? -1 : regionOfSeed[static_cast<size_t>(seed)];
        };
        auto* labels = static_cast<int32_t*>(out.planeData(0));
        const int64_t stride = out.planeRowStrideBytes(0) / 4;
        detail::labelRegions(
            labels, stride, tile.width, tile.height, false, tile.width * tile.height, kName,
            [&](int64_t x, int64_t y) { return regionAt(x, y) >= 0; },
            [&](int64_t x, int64_t y, int64_t nx, int64_t ny) { return regionAt(x, y) == regionAt(nx, ny); });
        const detail::TracedRegions traced = detail::traceRegions(labels, tile.width, tile.height, stride, false);
        // A region's first outer ring starts at the top-left corner of its
        // first pixel, so that pixel gives its key.
        std::vector<int64_t> keys(traced.regions.size());
        for (size_t r = 0; r < keys.size(); ++r) {
            const Point64 first = *traced.ringPoints(traced.ring(static_cast<int32_t>(r), 0));
            if (labels[first.y * stride + first.x] != traced.regions[r].label) {
                internal("a traced ring does not start at its region");
            }
            keys[r] = regionAt(first.x, first.y);
        }
        detail::emitRegions(context, labels, stride, traced, detail::measuredPlanes(context, 0, kName), 0,
                            keys.data());
    }

private:
    // The lattice seeds' partition of one halo'd context: each pixel's seed,
    // an index into keyOfSeed, or -1 for none.
    struct Seeding {
        std::vector<int32_t> seedOfPixel;
        std::vector<int64_t> keyOfSeed;
    };

    // Sample (x, y) of plane @p plane of @p in; every supported type fits.
    static int64_t sampleAt(const BlockView& in, int32_t plane, int64_t x, int64_t y) {
        const auto* row = static_cast<const uint8_t*>(in.planeData(plane)) + y * in.planeRowStrideBytes(plane);
        return detail::readSample(row, x, in.planeType(plane)).s;
    }

    // The seeding both passes share, so they see the same partition: a
    // marker at every lattice point inside the level, flooded over the
    // gradient by floodFromSeeds(), then the fallback for unclaimed pixels.
    Seeding seedTile(const OperationContext& context) const {
        if (values_.partition != PartitionSource::InternalWatershed) {
            internal("only the InternalWatershed partition is implemented");
        }
        if (values_.seedScalePx < 1) {
            internal("the seed scale was not resolved before the run");
        }
        const BlockView& in = context.input();
        const Rect64 halo = context.haloRectAtLevel();
        const Rect64 level = context.levelRectAtLevel();
        const int32_t planes = in.planeCount();
        if (planes < 1 || planes > detail::kMaxBands) {
            internal("the input does not hold one to four planes");
        }
        if (in.width() != halo.width || in.height() != halo.height) {
            internal("the input does not cover the halo rect");
        }
        if (level.isEmpty()) {
            internal("the context does not know the level");
        }
        const int64_t width = halo.width;
        const int64_t height = halo.height;
        // Seeds are pixel indices within the context, held as int32.
        if (width * height >= std::numeric_limits<int32_t>::max()) {
            fail("the tile has too many pixels to label");
        }
        const int64_t s = values_.seedScalePx;
        const auto inLevel = [&](int64_t x, int64_t y) { return level.contains(Point64{halo.x + x, halo.y + y}); };

        // The gradient: g = sum over the planes of |v(x+1) - v(x-1)| + |v(y+1) -
        // v(y-1)|; -1 (background, never flooded) on the outer ring, where a
        // neighbour is missing, and beyond the level.
        std::vector<int32_t> gradient(static_cast<size_t>(width * height), -1);
        {
            std::vector<std::vector<int32_t>> samples(static_cast<size_t>(planes));
            for (int32_t c = 0; c < planes; ++c) {
                std::vector<int32_t>& plane = samples[static_cast<size_t>(c)];
                plane.resize(static_cast<size_t>(width * height));
                for (int64_t y = 0; y < height; ++y) {
                    for (int64_t x = 0; x < width; ++x) {
                        plane[static_cast<size_t>(y * width + x)] = static_cast<int32_t>(sampleAt(in, c, x, y));
                    }
                }
            }
            const size_t w = static_cast<size_t>(width);
            for (int64_t y = 1; y + 1 < height; ++y) {
                for (int64_t x = 1; x + 1 < width; ++x) {
                    if (!inLevel(x, y)) {
                        continue;
                    }
                    const size_t i = static_cast<size_t>(y * width + x);
                    int64_t g = 0;
                    for (const std::vector<int32_t>& plane : samples) {
                        g += std::abs(static_cast<int64_t>(plane[i + 1]) - plane[i - 1]) +
                             std::abs(static_cast<int64_t>(plane[i + w]) - plane[i - w]);
                    }
                    // At most 4 planes * 2 * 65535: an int32 holds it.
                    gradient[i] = static_cast<int32_t>(g);
                }
            }
        }

        // The lattice points inside both the context and the level: columns
        // firstX, firstX + s, ... (columns of them), rows likewise.
        const auto firstOf = [s](int64_t from) { return (from + s - 1) / s * s; };
        const int64_t firstX = firstOf(std::max(halo.x, level.x));
        const int64_t firstY = firstOf(std::max(halo.y, level.y));
        const int64_t endX = std::min(halo.x + width, level.x + level.width);
        const int64_t endY = std::min(halo.y + height, level.y + level.height);
        const int64_t columns = endX > firstX ? (endX - firstX + s - 1) / s : 0;
        const int64_t rows = endY > firstY ? (endY - firstY + s - 1) / s : 0;

        Seeding seeding;
        seeding.seedOfPixel.assign(static_cast<size_t>(width * height), detail::kUnreached);
        seeding.keyOfSeed.resize(static_cast<size_t>(columns * rows));
        // A lattice point's marker moves to the pixel of least gradient in its
        // 3 x 3 neighbourhood inside the level (the point itself on a tie, then
        // the first in row order), as SLIC moves its seeds: a marker left on an
        // edge's corner would have edge pixels on every side and flood only
        // itself. With a seed scale below 3 the neighbourhoods would overlap, so
        // the markers stay. The seed keeps its lattice point's key.
        const int64_t reach = s >= 3 ? 1 : 0;
        const auto gradientAt = [&](int64_t lx, int64_t ly) -> int32_t {
            const int64_t x = lx - halo.x;
            const int64_t y = ly - halo.y;
            if (x < 0 || y < 0 || x >= width || y >= height) {
                return -1;
            }
            return gradient[static_cast<size_t>(y * width + x)];
        };
        for (int64_t j = 0; j < rows; ++j) {
            for (int64_t k = 0; k < columns; ++k) {
                const int64_t lx = firstX + k * s;
                const int64_t ly = firstY + j * s;
                seeding.keyOfSeed[static_cast<size_t>(j * columns + k)] = (ly << 32) | lx;
                int64_t mx = lx;
                int64_t my = ly;
                int32_t least = gradientAt(lx, ly);
                for (int64_t dy = -reach; dy <= reach; ++dy) {
                    for (int64_t dx = -reach; dx <= reach; ++dx) {
                        const int32_t g = gradientAt(lx + dx, ly + dy);
                        if (g >= 0 && (least < 0 || g < least)) {
                            least = g;
                            mx = lx + dx;
                            my = ly + dy;
                        }
                    }
                }
                const int64_t i = (my - halo.y) * width + mx - halo.x;
                seeding.seedOfPixel[static_cast<size_t>(i)] = static_cast<int32_t>(i);
            }
        }
        // The lattice point of a marker, in context coordinates.
        const auto latticePoint = [&](int64_t marker) {
            const int64_t lx = halo.x + marker % width;
            const int64_t ly = halo.y + marker / width;
            return std::pair<int64_t, int64_t>((lx - firstX + reach) / s * s + firstX - halo.x,
                                               (ly - firstY + reach) / s * s + firstY - halo.y);
        };
        const int64_t spacing = values_.maximumMarkerSpacingPx;
        floodFromSeeds(gradient, seeding.seedOfPixel, width, height, latticePoint, spacing);

        // Each pixel's seed pixel becomes that seed's index in keyOfSeed: a
        // marker lies within `reach` of its lattice point, and the lattice
        // points are at least 3 apart when it moved.
        for (int32_t& seed : seeding.seedOfPixel) {
            if (seed >= 0) {
                const int64_t lx = halo.x + seed % width;
                const int64_t ly = halo.y + seed / width;
                seed = static_cast<int32_t>((ly - firstY + reach) / s * columns + (lx - firstX + reach) / s);
            }
        }

        // The fallback: a pixel inside the level the bounded flood left
        // unclaimed (its near seeds' fronts cut off by fronts that may not
        // claim it) joins the lattice point nearest to it (Chebyshev; ties to
        // the smaller key), a function of its level coordinates alone. Within
        // the distance of the nearest lattice point lie at most two lattice
        // columns, the one at or left of the pixel and the next, and likewise
        // two rows, so the nearest is among those four. It lies within s / 2 of
        // the pixel; only a pixel at the very edge of the context can find it
        // beyond the context, and that pixel stays unclaimed, far from the tile.
        for (int64_t y = 0; y < height; ++y) {
            for (int64_t x = 0; x < width; ++x) {
                int32_t& seed = seeding.seedOfPixel[static_cast<size_t>(y * width + x)];
                const int64_t lx = halo.x + x;
                const int64_t ly = halo.y + y;
                if (seed >= 0 || !level.contains(Point64{lx, ly})) {
                    continue;
                }
                int64_t bestDistance = std::numeric_limits<int64_t>::max();
                int64_t bestX = 0;
                int64_t bestY = 0;
                // Rows, then columns, ascending: the first of equal distance has the smaller key.
                for (const int64_t py : {ly / s * s, ly / s * s + s}) {
                    for (const int64_t px : {lx / s * s, lx / s * s + s}) {
                        if (!level.contains(Point64{px, py})) {
                            continue;
                        }
                        const int64_t distance = std::max(std::abs(px - lx), std::abs(py - ly));
                        if (distance < bestDistance) {
                            bestDistance = distance;
                            bestX = px;
                            bestY = py;
                        }
                    }
                }
                if (bestX >= firstX && bestX < endX && bestY >= firstY && bestY < endY) {
                    seed = static_cast<int32_t>((bestY - firstY) / s * columns + (bestX - firstX) / s);
                }
            }
        }
        return seeding;
    }

    detail::MultiresolutionValues values_;
    detail::MeasurementPlan plan_;
    OperationParameters parameters_;
    // The bands the tiles carried; 0 before any tile.
    int32_t bands_ = 0;
    // Accumulation's state, freed once grown.
    detail::RegionGraph graph_;
    // After finalizeAccumulation(): each seed key with its region key, sorted
    // by seed key.
    std::vector<std::pair<int64_t, int64_t>> mapping_;
    bool finalized_ = false;
};

int32_t int32Parameter(detail::BagReader& bag, const char* key, int32_t fallback) {
    const int64_t value = bag.getInt(key, fallback);
    if (value < std::numeric_limits<int32_t>::min() || value > std::numeric_limits<int32_t>::max()) {
        bag.throwBadValue(key, "is out of range");
    }
    return static_cast<int32_t>(value);
}

OperationPtr multiresolutionFromParameters(const OperationParameters& parameters) {
    detail::BagReader bag(kName, parameters);
    MultiresolutionParameters p;
    p.scale(bag.getDouble("scale", 50.0));
    p.colourWeight(bag.getDouble("colourWeight", 0.9));
    p.compactnessWeight(bag.getDouble("compactnessWeight", 0.5));
    std::vector<double> weights;
    if (bag.getDoubleArray("bandWeights", weights)) {
        if (weights.size() > static_cast<size_t>(std::numeric_limits<int32_t>::max())) {
            bag.throwBadValue("bandWeights", "has too many elements");
        }
        p.bandWeights(weights.data(), static_cast<int32_t>(weights.size()));
    }
    p.partitionSource(
        bag.getEnum("partitionSource", PartitionSource::InternalWatershed, kPartitionSpellings, 2));
    p.auxiliaryName(bag.getString("auxiliaryName", ""));
    p.seedScalePx(int32Parameter(bag, "seedScalePx", 0));
    p.maximumMarkerSpacingPx(int32Parameter(bag, "maximumMarkerSpacingPx", 64));
    p.minimumRegionSizePx(bag.getInt("minimumRegionSizePx", 0));
    const char* measurements = bag.getString("measurements", nullptr);
    if (measurements != nullptr) {
        MeasurementSelection selection;
        if (!detail::parseMeasurementSelection(measurements, selection)) {
            bag.throwBadValue("measurements", "is not a comma-separated list of MeasurementKind spellings");
        }
        p.measurements(selection);
    }
    p.targetLayer(bag.getString("targetLayer", ""));
    bag.finish();
    return makeMultiresolutionSegmentation(p);
}

} // namespace

MultiresolutionParameters::MultiresolutionParameters() : impl_(std::make_unique<Impl>()) {}

MultiresolutionParameters::MultiresolutionParameters(const MultiresolutionParameters& other)
    : impl_(other.impl_ ? std::make_unique<Impl>(*other.impl_) : nullptr) {}

MultiresolutionParameters::MultiresolutionParameters(MultiresolutionParameters&& other) noexcept = default;

MultiresolutionParameters& MultiresolutionParameters::operator=(const MultiresolutionParameters& other) {
    if (this != &other) {
        std::unique_ptr<Impl> copy = other.impl_ ? std::make_unique<Impl>(*other.impl_) : nullptr;
        impl_ = std::move(copy);
    }
    return *this;
}

MultiresolutionParameters& MultiresolutionParameters::operator=(MultiresolutionParameters&& other) noexcept = default;

MultiresolutionParameters::~MultiresolutionParameters() = default;

MultiresolutionParameters& MultiresolutionParameters::scale(double scale) {
    checkNotMovedFrom(impl_.get());
    impl_->scale = scale;
    return *this;
}

MultiresolutionParameters& MultiresolutionParameters::colourWeight(double weight) {
    checkNotMovedFrom(impl_.get());
    impl_->colourWeight = weight;
    return *this;
}

MultiresolutionParameters& MultiresolutionParameters::compactnessWeight(double weight) {
    checkNotMovedFrom(impl_.get());
    impl_->compactnessWeight = weight;
    return *this;
}

MultiresolutionParameters& MultiresolutionParameters::bandWeights(const double* weights, int32_t count) {
    checkNotMovedFrom(impl_.get());
    if (count < 0) {
        throw InvalidArgumentError("MultiresolutionParameters: parameter 'count' must not be negative");
    }
    if (weights == nullptr && count > 0) {
        throw InvalidArgumentError("MultiresolutionParameters: parameter 'weights' must not be null");
    }
    std::vector<double> copy(weights, weights + count);
    impl_->bandWeights = std::move(copy);
    return *this;
}

MultiresolutionParameters& MultiresolutionParameters::partitionSource(PartitionSource source) {
    checkNotMovedFrom(impl_.get());
    impl_->partition = source;
    return *this;
}

MultiresolutionParameters& MultiresolutionParameters::auxiliaryName(const char* bindingName) {
    checkNotMovedFrom(impl_.get());
    if (bindingName == nullptr) {
        throw InvalidArgumentError("MultiresolutionParameters: parameter 'auxiliaryName' must not be null");
    }
    impl_->auxiliaryName = bindingName;
    return *this;
}

MultiresolutionParameters& MultiresolutionParameters::seedScalePx(int32_t scalePx) {
    checkNotMovedFrom(impl_.get());
    impl_->seedScalePx = scalePx;
    return *this;
}

MultiresolutionParameters& MultiresolutionParameters::maximumMarkerSpacingPx(int32_t spacingPx) {
    checkNotMovedFrom(impl_.get());
    impl_->maximumMarkerSpacingPx = spacingPx;
    return *this;
}

MultiresolutionParameters& MultiresolutionParameters::minimumRegionSizePx(int64_t sizePx) {
    checkNotMovedFrom(impl_.get());
    impl_->minimumRegionSizePx = sizePx;
    return *this;
}

MultiresolutionParameters& MultiresolutionParameters::measurements(const MeasurementSelection& selection) {
    checkNotMovedFrom(impl_.get());
    impl_->measurements = selection;
    return *this;
}

MultiresolutionParameters& MultiresolutionParameters::targetLayer(const char* layerName) {
    checkNotMovedFrom(impl_.get());
    if (layerName == nullptr) {
        throw InvalidArgumentError("MultiresolutionParameters: parameter 'targetLayer' must not be null");
    }
    impl_->targetLayer = layerName;
    return *this;
}

OperationPtr makeMultiresolutionSegmentation(const MultiresolutionParameters& parameters) {
    const detail::MultiresolutionValues* p = detail::MultiresolutionParametersAccess::values(parameters);
    if (p == nullptr) {
        fail("parameter 'parameters' was moved from");
    }
    if (!std::isfinite(p->scale) || p->scale <= 0.0) {
        fail("parameter 'scale' must be finite and above 0");
    }
    // Written so that NaN fails too.
    if (!(p->colourWeight >= 0.0 && p->colourWeight <= 1.0)) {
        fail("parameter 'colourWeight' must be from 0 to 1");
    }
    if (!(p->compactnessWeight >= 0.0 && p->compactnessWeight <= 1.0)) {
        fail("parameter 'compactnessWeight' must be from 0 to 1");
    }
    if (!p->bandWeights.empty()) {
        double sum = 0.0;
        for (const double weight : p->bandWeights) {
            if (!std::isfinite(weight) || weight < 0.0) {
                fail("parameter 'bandWeights' must hold finite weights of at least 0");
            }
            sum += weight;
        }
        if (!(sum > 0.0) || !std::isfinite(sum)) {
            fail("parameter 'bandWeights' must have a finite sum above 0");
        }
    }
    if (p->partition != PartitionSource::InternalWatershed && p->partition != PartitionSource::AuxiliaryRaster) {
        fail("parameter 'partitionSource' is not a PartitionSource");
    }
    if (p->partition == PartitionSource::AuxiliaryRaster && p->auxiliaryName.empty()) {
        fail("parameter 'auxiliaryName' must not be empty with AuxiliaryRaster");
    }
    if (p->maximumMarkerSpacingPx < 1 || p->maximumMarkerSpacingPx > kMaximumSpacingPx) {
        fail("parameter 'maximumMarkerSpacingPx' must be from 1 to 536870911");
    }
    if (p->seedScalePx < 0) {
        fail("parameter 'seedScalePx' must not be negative");
    }
    if (p->seedScalePx == 0 && p->partition == PartitionSource::AuxiliaryRaster) {
        fail("parameter 'seedScalePx' must be given with AuxiliaryRaster: nothing derives it before the partition "
             "is read");
    }
    if (p->seedScalePx > p->maximumMarkerSpacingPx) {
        fail("parameter 'seedScalePx' must not exceed maximumMarkerSpacingPx");
    }
    if (p->minimumRegionSizePx < 0) {
        fail("parameter 'minimumRegionSizePx' must not be negative");
    }
    // A derived seed scale is checked when the run resolves it.
    if (p->minimumRegionSizePx > 0 && p->seedScalePx > 0 && p->minimumRegionSizePx < p->seedScalePx) {
        fail("minimumRegionSizePx " +
             std::to_string(p->minimumRegionSizePx) + " is below seedScalePx " + std::to_string(p->seedScalePx) +
             ": the seed scale bounds the finest region");
    }
    return std::make_shared<MultiresolutionOperation>(*p);
}

namespace detail {

OperationFactoryPtr makeMultiresolutionFactory() {
    return std::make_shared<BuiltinFactory>(
        &multiresolutionFromParameters,
        "Baatz M, Schäpe A. Multiresolution segmentation: an optimization approach for high quality multi-scale "
        "image segmentation. Angewandte Geographische Informationsverarbeitung XII, 2000:12–23; the published "
        "fusion factor applied to a supplied partition on a synthetic mosaic of known regions, region count and "
        "per-region area exact",
        "two streaming passes at the analysis level, O(n log n) per halo'd tile for the flood; growth O(E log E) "
        "per iteration over the seed graph's E edges, the node count falling geometrically");
}

} // namespace detail

} // namespace slideio::processor
