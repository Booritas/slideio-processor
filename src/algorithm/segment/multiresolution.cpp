// Requirements: UR-SEG-9, UR-SEG-3, UR-SEG-4, UR-SEG-5, UR-SEG-7, UR-EXE-2, UR-QA-3, UR-ALG-6, UR-ALG-8, UR-ALG-9, UR-SEG-11
// InternalWatershed seeding is the "lattice flood" (assignFromSeeds()): every lattice point inside the level is a
// seed, its marker nudged to the 3 x 3 gradient minimum when s >= 3; each seed computes on its own a minimax field
// over its ball, the pixels within R = min(maximumMarkerSpacingPx, 2 * s) (Chebyshev) of its lattice point; each
// pixel takes the seed of least (path cost: largest gradient, then gradient sum; distance to the seed's lattice
// point; key).
// - Locality: no seed's field depends on any other seed's (there is no blocking), so the assignment of a pixel p
//   depends only on seeds within R of p and on samples within 2R + 1 of p, inside the halo of 2 * spacing + 2 by
//   construction. A lattice point within 1 of the context's outer ring, whose 3 x 3 nudge is truncated, lies at
//   least 2 * spacing + 1 from the tile, so its ball (R <= spacing) holds no tile pixel nor a tile pixel's neighbour.
// - Totality: p's nearest lattice point lies within s / 2 <= R of it, and that seed's ball meets the level in a
//   rectangle, which is connected, so every pixel inside the level (away from the context's edge) is reached.
// - Work: the bound is 2 * s (capped by the spacing), so each pixel lies in at most (2R / s + 1)^2 <= 25 balls:
//   O(n log n) for n pixels, with that constant.
// Rejected: a static surface of distance to the nearest lattice point (pixels beside an edge rise towards a point
// across it that floods nothing, and joined along the edge they carry the first front to touch them its whole
// length); one shared flood, unbounded (on texture a front runs along low-gradient channels far from its seed) or
// bounded (a front that stops blocks another's path, so a pixel's seed depends on seeds beyond any finite halo).
#include <slideio/processor/algorithm/segment/segment.hpp>

#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/raster_mask.hpp>

#include "detail/bag.hpp"
#include "detail/builtin_factory.hpp"
#include "detail/builtin_operations.hpp"
#include "detail/common_parameters.hpp"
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
#include <cstring>
#include <iomanip>
#include <limits>
#include <locale>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_map>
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

// The working set of one accumulate() or apply() call, per halo'd pixel. Both
// passes seed the context in two phases.
// - Seeding, freed before labelling. The lattice: the gradient (4), the int32
//   copies of up to four bands (16, freed once the gradient is taken), then,
//   while flooding, the lattice seeds (32) and their keys (8) at a seed scale
//   of 1, where every pixel is a seed, each pixel's seed (4) and best cost
//   (16): 64. The ball's scratch block, (2R + 1)^2 costs of 16 bytes with
//   R <= the spacing, fits within the halo'd rect (side 4 * spacing + 5 at
//   least), so at most 16 more, and the heap, its improvements within one
//   ball, likewise. A supplied partition: each pixel's seed (4), the keys
//   (8, 16 under doubling) and the key index, an unordered_map entry of up
//   to 64 bytes with its buckets at one seed per pixel: under 100.
// - Labelling, tracing and emission, as segment.watershed (see its figure),
//   with the seeding's result kept: each pixel's seed and the seeds' keys
//   and region keys (20; 28 under doubling); the union-find parents (4); the
//   traced arrays and join keys (120); and, the regions being as small as one
//   pixel each, one IntensityPartial (48) per region and measured plane. Every
//   band is measured, up to four, not segment.watershed's three: 192. In all
//   20 + 4 + 120 + 192 = 336 per tile pixel (344 under doubling).
// 352 covers that. The meter, which sees the core library's allocations too,
// measures at most 330 per halo'd pixel (335 per tile pixel, MSVC) on the
// adversarial inputs of test_working_set_segment.cpp, at the most planes, four:
// the supplied partition of one-pixel cells, a 257-pixel tile; the lattice at
// seed scale 1 reaches 305 per halo'd pixel (334 per tile pixel) on the same
// cells. On the shared pattern, four Byte or UInt16 planes measure at most 71
// per halo'd pixel at seed scale 2 and 25 at 8; three planes at 8, under 25.
// accumulate() measures the seeding alone against this figure; the region
// graph it builds is the tile instance's accumulated state, declared below.
constexpr int64_t kBytesPerPixel = 352;
// What PlaneMean adds when selected: one IntensityPartial (48) per region and
// input plane, up to four, beside the bands' own, every pixel its own region at
// worst: 192 per pixel, so 336 + 192 = 528 (536 under doubling), under
// 352 + 192 = 544. The partials are held once, in the emission's array; the
// records and the finishing sink's copy carry up to four more names, one object
// at a time, within kBytesPerTile. The meter measures at most 520 per halo'd
// pixel (MSVC) on the adversarial inputs with "Area,PlaneMean": the supplied
// partition of one-pixel cells, a 257-pixel tile, four planes, apply().
constexpr int64_t kPlaneMeanBytesPerPixel = 192;
// What does not scale with the tile: one object being emitted, its record and
// the finishing sink's copy, as for segment.watershed, plus the small arrays
// of a tile with few seeds. The meter measures a whole call on a 6 x 6 tile
// with four planes (324 halo'd pixels for the lattice, 64 supplied) at most
// 11983 bytes, the graph accumulate() builds included: that bounds the part
// that does not scale, and its residual over the per-pixel figure is negative.
// 16384, the shared segmenters' figure, is that rounded up (37% margin).
constexpr int64_t kBytesPerTile = 16384;
// The state an instance holds beyond its seeds: the operation itself, its
// parameter bag and measurement plan, the graph's empty containers and the
// mapping's header. The meter measures 2076 bytes for an empty instance
// (MSVC); 4096 leaves room for another standard library's layouts.
constexpr int64_t kStateBytes = 4096;
// The state one seed adds to the region graph: its RegionNode (120; 180 when
// the node vector has just grown by half, MSVC, or 240 by doubling), its
// index entry (an unordered_map node of 32 with its share of the buckets, up
// to 64), and its share of the edges. The seeds' adjacency through shared
// pixel sides is planar, so a graph holds at most 3 edges per node, each an
// unordered_map node of 32 with its buckets, up to 64: 192. In all at most
// 180 + 64 + 192 = 436 under MSVC, and 240 + 64 + 192 = 496 under libstdc++'s
// and libc++'s doubling. The meter measures, over the exact lattice of a
// 1028 x 1028 level combined from 16 tiles of 257 pixels on texture, 347
// bytes per seed at seed scale 2, 362 at 8 and 392 at 32 (the coarser cells
// have more neighbours each, and the containers' fixed bytes weigh more).
// 512 covers the doubling bound with a 3% margin, the MSVC bound with 17% and
// the measured 392 with 30%; the margin also absorbs seedsIn()'s shape
// blindness, which counts fewer seeds over the sum of many tiles' halo'd
// areas than their lattices hold. AuxiliaryRaster declares twice per lattice
// seed. A supplied partition whose keys appear in disconnected places need not
// be planar, up to two edges per pixel, so accumulate() refuses a tile whose
// edges exceed 3 per declared seed, the planar bound this figure assumes.
constexpr int64_t kBytesPerSeed = 512;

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

// @p value with up to 15 significant digits in the classic locale (1e-06, 50,
// 0.1): std::to_string's fixed six decimals would print a small scale as 0.
std::string doubleText(double value) {
    std::ostringstream text;
    text.imbue(std::locale::classic());
    text << std::setprecision(15) << value;
    return text.str();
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

int64_t addSaturating(int64_t a, int64_t b) {
    return a > std::numeric_limits<int64_t>::max() - b ? std::numeric_limits<int64_t>::max() : a + b;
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

// The minimum region the seed scale bounds: the finest region holds at least
// one seed's cell. Names both values (design §6).
void checkMinimumRegion(int64_t minimumRegionSizePx, int64_t seedScalePx) {
    if (minimumRegionSizePx > 0 && seedScalePx > 0 && minimumRegionSizePx < seedScalePx) {
        fail("minimumRegionSizePx " + std::to_string(minimumRegionSizePx) + " is below seedScalePx " +
             std::to_string(seedScalePx) + ": the seed scale bounds the finest region");
    }
}

// One lattice seed of a context, in context coordinates: its marker and its
// lattice point. Its index among the context's seeds orders it as its key does.
struct LatticeSeed {
    int64_t markerX;
    int64_t markerY;
    int64_t pointX;
    int64_t pointY;
};

// The cost of a path from a seed's marker: the largest gradient entered after
// the marker, then the sum of the gradients entered. Ordered by the largest,
// then the sum.
struct PathCost {
    int32_t largest;
    int64_t sum;
    bool operator<(const PathCost& other) const {
        return largest != other.largest ? largest < other.largest : sum < other.sum;
    }
    bool operator==(const PathCost& other) const { return largest == other.largest && sum == other.sum; }
};

// Assigns each pixel of the context (width x height, index y * width + x) to
// a seed of @p seeds, writing the seed's index into @p seedOfPixel (-1 for a
// pixel no seed reaches). @p gradient is -1 for background (the context's
// outer ring and beyond the level), which no seed enters.
//
// Each seed computes, on its own, a field over its ball: the pixels within
// @p radius (Chebyshev) of its lattice point. A pixel's cost is the PathCost
// of a 4-connected path from the marker inside the ball: a label-correcting
// search from the marker (cost {0, 0}) settles each pixel at a fixed point of
// the (largest gradient, gradient sum) order. It is deterministic and
// independent of the context, and need not be the minimum over all paths.
// Each pixel takes the seed of least (cost, Chebyshev distance to the lattice
// point, squared Euclidean distance, key).
// - No seed's field depends on another's: there is no blocking, so a pixel's
//   seed depends only on the seeds whose ball holds it and on the gradient in
//   those balls. A seed's field is computed the same way from the same ball
//   in every context, so it does not depend on the context either.
// - The largest gradient is the watershed's minimax: a seed reaches a pixel
//   cheaply only if no edge lies between. The sum breaks its ties: a pixel on
//   an edge, or where four blocks meet, that both sides reach over the same
//   largest gradient joins the side that reaches it through flat pixels, not
//   along the edge; without it the nearer seed across the edge would take it.
//   Extending a path does not preserve this order in every case, so the search
//   re-expands a pixel whose cost falls after it was expanded: it settles
//   where no cost falls further, the same from the same ball every time.
// - Distances are to the lattice point, not the marker, so the cells of a
//   flat area are the lattice's own squares, Chebyshev ties (where one axis
//   dominates for both seeds) broken by the Euclidean distance.
// The scratch block of the ball and the heap are allocated once and reused.
void assignFromSeeds(const std::vector<int32_t>& gradient, int64_t width, int64_t height,
                     const std::vector<LatticeSeed>& seeds, int64_t radius, std::vector<int32_t>& seedOfPixel) {
    const PathCost unreached{std::numeric_limits<int32_t>::max(), std::numeric_limits<int64_t>::max()};
    const size_t pixels = static_cast<size_t>(width * height);
    seedOfPixel.assign(pixels, -1);
    // The cost of each pixel's best candidate so far.
    std::vector<PathCost> best(pixels, unreached);
    const size_t side = static_cast<size_t>(2 * radius + 1);
    std::vector<PathCost> cost(side * side);
    // (cost, ball index), a min-heap.
    std::vector<std::pair<PathCost, int32_t>> heap;
    const auto later = [](const std::pair<PathCost, int32_t>& a, const std::pair<PathCost, int32_t>& b) {
        if (a.first < b.first || b.first < a.first) {
            return b.first < a.first;
        }
        return a.second > b.second;
    };
    const auto distances = [width](size_t pixel, const LatticeSeed& candidate) {
        const int64_t dx = std::abs(static_cast<int64_t>(pixel) % width - candidate.pointX);
        const int64_t dy = std::abs(static_cast<int64_t>(pixel) / width - candidate.pointY);
        return std::pair<int64_t, int64_t>(std::max(dx, dy), dx * dx + dy * dy);
    };
    for (size_t k = 0; k < seeds.size(); ++k) {
        const LatticeSeed& seed = seeds[k];
        // The ball, clipped to the context.
        const int64_t x0 = std::max<int64_t>(seed.pointX - radius, 0);
        const int64_t y0 = std::max<int64_t>(seed.pointY - radius, 0);
        const int64_t x1 = std::min(seed.pointX + radius, width - 1);
        const int64_t y1 = std::min(seed.pointY + radius, height - 1);
        if (seed.markerX < x0 || seed.markerX > x1 || seed.markerY < y0 || seed.markerY > y1) {
            continue;
        }
        const int64_t ballWidth = x1 - x0 + 1;
        const int64_t ballHeight = y1 - y0 + 1;
        std::fill(cost.begin(), cost.begin() + ballWidth * ballHeight, unreached);
        const auto at = [&](int64_t local) {
            return static_cast<size_t>((y0 + local / ballWidth) * width + x0 + local % ballWidth);
        };
        const int64_t start = (seed.markerY - y0) * ballWidth + seed.markerX - x0;
        cost[static_cast<size_t>(start)] = PathCost{0, 0};
        heap.clear();
        heap.emplace_back(PathCost{0, 0}, static_cast<int32_t>(start));
        while (!heap.empty()) {
            std::pop_heap(heap.begin(), heap.end(), later);
            const std::pair<PathCost, int32_t> top = heap.back();
            heap.pop_back();
            if (!(top.first == cost[static_cast<size_t>(top.second)])) {
                continue;
            }
            const int64_t x = top.second % ballWidth;
            const int64_t y = top.second / ballWidth;
            const auto relax = [&](int64_t n) {
                const int32_t g = gradient[at(n)];
                if (g < 0) {
                    return;
                }
                const PathCost reached{std::max(top.first.largest, g), top.first.sum + g};
                if (reached < cost[static_cast<size_t>(n)]) {
                    cost[static_cast<size_t>(n)] = reached;
                    heap.emplace_back(reached, static_cast<int32_t>(n));
                    std::push_heap(heap.begin(), heap.end(), later);
                }
            };
            if (y > 0) {
                relax(top.second - ballWidth);
            }
            if (x > 0) {
                relax(top.second - 1);
            }
            if (x + 1 < ballWidth) {
                relax(top.second + 1);
            }
            if (y + 1 < ballHeight) {
                relax(top.second + ballWidth);
            }
        }
        // Each reached pixel's candidacy.
        for (int64_t local = 0; local < ballWidth * ballHeight; ++local) {
            const PathCost c = cost[static_cast<size_t>(local)];
            if (c == unreached) {
                continue;
            }
            const size_t i = at(local);
            const int32_t current = seedOfPixel[i];
            bool better = current < 0 || c < best[i];
            if (!better && c == best[i]) {
                // Seeds come in key order: on equal distances the current, smaller key stands.
                better = distances(i, seed) < distances(i, seeds[static_cast<size_t>(current)]);
            }
            if (better) {
                seedOfPixel[i] = static_cast<int32_t>(k);
                best[i] = c;
            }
        }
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
    int64_t workingSetBytesPerLevelPixel() const override {
        return kBytesPerPixel + (plan_.planeMean() ? kPlaneMeanBytesPerPixel : 0);
    }
    int64_t workingSetBytesPerTile() const override { return kBytesPerTile; }

    bool needsGlobalContext() const override { return true; }
    int64_t accumulatedStateBytes(int32_t) const override { return kStateBytes; }
    // The region graph holds one node per seed. A supplied partition is let
    // through at up to twice the lattice's density, so it declares twice.
    int64_t accumulatedStateBytesOver(int64_t levelPixels, int32_t) const override {
        return stateBytesOver(levelPixels, values_.seedScalePx);
    }

    // The seed scale against the state budget the ceiling leaves, by validate()'s
    // own check: the run instance over every halo'd tile and one more tile instance
    // over the largest. A derived scale (0) becomes the finest that fits, found by
    // bisection since the figure does not grow with the scale, and is written to the
    // bag, so an operation created from parameters() resolves nothing further. A
    // given scale is checked, never changed. The halo does not depend on the scale.
    void resolveForRun(const RunResolution& r) override {
        const int64_t fixed = 2 * accumulatedStateBytes(r.planeCount);
        const auto bytesAt = [&](int32_t scale) {
            return addSaturating(fixed, addSaturating(stateBytesOver(r.haloedPixels, scale),
                                                      stateBytesOver(r.largestHaloedTileArea, scale)));
        };
        if (values_.seedScalePx == 0) {
            int32_t high = values_.maximumMarkerSpacingPx;
            if (bytesAt(high) > r.stateBudgetBytes) {
                fail("no seedScalePx up to maximumMarkerSpacingPx fits the accumulated-state budget of " +
                     std::to_string(r.stateBudgetBytes) +
                     " bytes; raise the memory ceiling or maximumMarkerSpacingPx");
            }
            int32_t low = 1; // the smallest fitting scale lies in [low, high]
            while (low < high) {
                const int32_t middle = low + (high - low) / 2;
                if (bytesAt(middle) <= r.stateBudgetBytes) {
                    high = middle;
                } else {
                    low = middle + 1;
                }
            }
            values_.seedScalePx = high;
            parameters_.setInt("seedScalePx", high);
        } else {
            const int64_t bytes = bytesAt(values_.seedScalePx);
            if (bytes > r.stateBudgetBytes) {
                fail("seedScalePx " + std::to_string(values_.seedScalePx) + " needs " + std::to_string(bytes) +
                     " bytes of accumulated state, above the budget of " + std::to_string(r.stateBudgetBytes) +
                     " bytes left by the memory ceiling");
            }
        }
        checkMinimumRegion(values_.minimumRegionSizePx, values_.seedScalePx);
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
        // A supplied partition may hold at most twice the seeds a lattice of
        // spacing seedScalePx can place in the halo'd rect, whatever its shape:
        // (ceil(w / s) + 1) * (ceil(h / s) + 1), so a thin edge tile is judged
        // by the cells it crosses, not by its area. That never exceeds the
        // seeds the largest tile's square rect holds, which the twice-the-lattice
        // figure of accumulatedStateBytesOver() covers; seedsIn() stays the
        // memory declaration.
        if (values_.partition == PartitionSource::AuxiliaryRaster) {
            const auto realised = static_cast<int64_t>(seeding.keyOfSeed.size());
            const int64_t declared = declaredSeeds(context.haloRectAtLevel());
            if (realised > declared) {
                fail("the partition is finer than seedScalePx declares: " + std::to_string(realised) +
                     " seeds where at most " + std::to_string(declared) + " were declared in one tile");
            }
        }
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
        // The edges this call adds, for the supplied partition's edge budget.
        const int64_t edgesBefore = graph_.edgeCount();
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
        // kBytesPerSeed covers a planar graph, 3 edges per seed. A supplied
        // partition whose keys recur in scattered places can hold up to two edges
        // per pixel, so its edges are held to 3 per seed the density check above
        // declares for the halo'd rect.
        if (values_.partition == PartitionSource::AuxiliaryRaster) {
            const int64_t edges = graph_.edgeCount() - edgesBefore;
            const int64_t bound = multiplySaturating(3, declaredSeeds(halo));
            if (edges > bound) {
                fail("the partition is denser than seedScalePx declares: " + std::to_string(edges) +
                     " edges where at most " + std::to_string(bound) + " were declared in one tile");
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
            // Names both values, as UR-SEG-9 requires of this rejection.
            fail("no seeds merged at scale " + doubleText(values_.scale) + " with seedScalePx " +
                 std::to_string(values_.seedScalePx) +
                 ": scale is finer than seedScalePx can express; raise scale or lower seedScalePx");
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
                            keys.data(), plan_.planeMean() ? &context.input() : nullptr, nullptr, nullptr,
                            plan_.integratedScale(context.levelScale()));
    }

private:
    // The region graph's bytes over @p levelPixels at seed scale @p scale.
    int64_t stateBytesOver(int64_t levelPixels, int32_t scale) const {
        const int64_t perSeed =
            values_.partition == PartitionSource::AuxiliaryRaster ? 2 * kBytesPerSeed : kBytesPerSeed;
        return multiplySaturating(seedsIn(levelPixels, scale), perSeed);
    }

    // The seeds' partition of one halo'd context: each pixel's seed, an index
    // into keyOfSeed, or -1 for none.
    struct Seeding {
        std::vector<int32_t> seedOfPixel;
        std::vector<int64_t> keyOfSeed;
    };

    // Sample (x, y) of plane @p plane of @p in; every supported type fits.
    static int64_t sampleAt(const BlockView& in, int32_t plane, int64_t x, int64_t y) {
        const auto* row = static_cast<const uint8_t*>(in.planeData(plane)) + y * in.planeRowStrideBytes(plane);
        return detail::readSample(row, x, in.planeType(plane)).s;
    }

    // The seeds a supplied partition may hold in the halo'd rect @p rect: twice
    // the lattice's (ceil(w / s) + 1) * (ceil(h / s) + 1). Saturates.
    int64_t declaredSeeds(const Rect64& rect) const {
        const int64_t s = values_.seedScalePx;
        return multiplySaturating(2,
                                  multiplySaturating((rect.width + s - 1) / s + 1, (rect.height + s - 1) / s + 1));
    }

    // The seeding both passes share, so they see the same partition.
    // InternalWatershed: a marker at every lattice point inside the level,
    // flooded over the gradient by assignFromSeeds(). AuxiliaryRaster: the
    // bound raster's values, by seedsFromRaster().
    Seeding seedTile(const OperationContext& context) const {
        if (values_.partition != PartitionSource::InternalWatershed &&
            values_.partition != PartitionSource::AuxiliaryRaster) {
            internal("the partition source is unknown");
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
        if (values_.partition == PartitionSource::AuxiliaryRaster) {
            return seedsFromRaster(context);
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
        seeding.keyOfSeed.resize(static_cast<size_t>(columns * rows));
        std::vector<LatticeSeed> seeds(static_cast<size_t>(columns * rows));
        // A lattice point's marker moves to the pixel of least gradient in its
        // 3 x 3 neighbourhood inside the level (the point itself on a tie, then
        // the first in row order), as SLIC moves its seeds: a marker left on an
        // edge's corner would have edge pixels on every side and reach nothing
        // cheaply. With a seed scale below 3 the neighbourhoods would overlap, so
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
                seeds[static_cast<size_t>(j * columns + k)] =
                    LatticeSeed{mx - halo.x, my - halo.y, lx - halo.x, ly - halo.y};
            }
        }
        // The balls' radius: at most the spacing, so the declared halo holds
        // every ball that reaches a tile pixel, and at least the seed scale, so
        // every pixel lies in the ball of its nearest lattice point.
        const int64_t radius = std::min<int64_t>(values_.maximumMarkerSpacingPx, 2 * s);
        assignFromSeeds(gradient, width, height, seeds, radius, seeding.seedOfPixel);
        return seeding;
    }

    // The supplied partition of one halo'd context: a pixel's seed key is its
    // value in the bound Int64 raster; -1, and every pixel outside the level,
    // is no seed. The seeds are indexed in the order their keys are first met
    // in row order. No flood: the partition is taken as it is.
    Seeding seedsFromRaster(const OperationContext& context) const {
        const Rect64 halo = context.haloRectAtLevel();
        const Rect64 level = context.levelRectAtLevel();
        const BlockView* anchors = context.auxiliary(values_.auxiliaryName.c_str());
        if (anchors == nullptr) {
            fail("parameter 'auxiliaryName' names no bound raster");
        }
        if (anchors->planeCount() != 1 || anchors->planeType(0) != DataType::Int64) {
            fail("parameter 'auxiliaryName' names a raster that is not one Int64 plane");
        }
        if (anchors->width() != halo.width || anchors->height() != halo.height) {
            internal("the auxiliary raster does not cover the halo rect");
        }
        const int64_t width = halo.width;
        Seeding seeding;
        seeding.seedOfPixel.assign(static_cast<size_t>(width * halo.height), -1);
        std::unordered_map<int64_t, int32_t> indexOfKey;
        const auto* data = static_cast<const uint8_t*>(anchors->planeData(0));
        const int64_t stride = anchors->planeRowStrideBytes(0);
        for (int64_t y = 0; y < halo.height; ++y) {
            for (int64_t x = 0; x < width; ++x) {
                if (!level.contains(Point64{halo.x + x, halo.y + y})) {
                    continue;
                }
                int64_t key = 0;
                std::memcpy(&key, data + y * stride + x * static_cast<int64_t>(sizeof(int64_t)), sizeof(key));
                if (key == -1) {
                    continue;
                }
                // At most one seed per pixel, and the pixels fit an int32.
                const auto inserted =
                    indexOfKey.emplace(key, static_cast<int32_t>(seeding.keyOfSeed.size()));
                if (inserted.second) {
                    seeding.keyOfSeed.push_back(key);
                }
                seeding.seedOfPixel[static_cast<size_t>(y * width + x)] = inserted.first->second;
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
    checkMinimumRegion(p->minimumRegionSizePx, p->seedScalePx);
    return std::make_shared<MultiresolutionOperation>(*p);
}

namespace detail {

OperationFactoryPtr makeMultiresolutionFactory() {
    return std::make_shared<BuiltinFactory>(
        BuiltinDescription{
            "Segments the image into regions grown by merging the neighbours that add least heterogeneity.",
            {ParameterDescriptor::real("scale")
                 .defaultReal(50.0)
                 .minimum(0.0, true)
                 .description("Two regions merge while their merge cost is below the square of the scale, so a "
                              "larger scale gives larger regions"),
             ParameterDescriptor::real("colourWeight")
                 .defaultReal(0.9)
                 .minimum(0.0)
                 .maximum(1.0)
                 .description("Weight of colour in the merge cost; shape takes the rest"),
             ParameterDescriptor::real("compactnessWeight")
                 .defaultReal(0.5)
                 .minimum(0.0)
                 .maximum(1.0)
                 .description("Weight of compactness in the shape term; smoothness takes the rest"),
             ParameterDescriptor::realArray("bandWeights")
                 .description("Weight of each input plane in the colour term, one per plane, each at least 0 and "
                              "their sum above 0; absent: equal weights"),
             ParameterDescriptor::enumeration("partitionSource", kPartitionSpellings, 2)
                 .defaultText("InternalWatershed")
                 .description("Where the initial partition comes from: a watershed of the gradient, or the raster "
                              "auxiliaryName names; AuxiliaryRaster needs auxiliaryName and a seedScalePx above 0"),
             ParameterDescriptor::rasterBinding("auxiliaryName")
                 .defaultText("")
                 .description("The raster the initial partition is read from; required, not empty, with "
                              "partitionSource AuxiliaryRaster and unused otherwise"),
             ParameterDescriptor::integer("seedScalePx")
                 .defaultInt(0)
                 .minimum(0)
                 .unit("px")
                 .description("Size of one region of the initial partition, not above maximumMarkerSpacingPx nor "
                              "above a minimumRegionSizePx other than 0; 0: derived from the memory ceiling, refused "
                              "with partitionSource AuxiliaryRaster"),
             ParameterDescriptor::integer("maximumMarkerSpacingPx")
                 .defaultInt(64)
                 .minimum(1)
                 .maximum(static_cast<double>(kMaximumSpacingPx))
                 .unit("px")
                 .description("Largest reach of a seed of the initial partition; not below seedScalePx"),
             ParameterDescriptor::integer("minimumRegionSizePx")
                 .defaultInt(0)
                 .minimum(0)
                 .unit("px")
                 .description("Finest region size to be resolved, checked and not enforced on the regions; 0: no "
                              "check, otherwise at least seedScalePx, given or derived"),
             measurementsParameter(formatMeasurementSelection(MeasurementSelection::standard()).c_str()),
             targetLayerParameter()}},
        &multiresolutionFromParameters,
        "Baatz M, Schäpe A. Multiresolution segmentation: an optimization approach for high quality multi-scale "
        "image segmentation. Angewandte Geographische Informationsverarbeitung XII, 2000:12–23; the published "
        "fusion factor applied to a supplied partition on a synthetic mosaic of known regions, region count and "
        "per-region area exact",
        "two streaming passes at the analysis level, O(n log n) per halo'd tile for the flood when no pixel is "
        "re-expanded; growth O(E log E) per iteration over the seed graph's E edges, the node count falling "
        "geometrically");
}

} // namespace detail

} // namespace slideio::processor
