// Requirements: UR-SEG-12, UR-SEG-16, UR-SEG-17, UR-ALG-9
#include <slideio/processor/algorithm/segment/segment.hpp>

#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/data_type.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/measurement.hpp>
#include <slideio/processor/core/object_record.hpp>

#include "detail/anchor_pixel.hpp"
#include "detail/bag.hpp"
#include "detail/builtin_factory.hpp"
#include "detail/builtin_operations.hpp"
#include "detail/common_parameters.hpp"
#include "detail/exact_distance.hpp"
#include "detail/labelled_distance.hpp"
#include "detail/measurement_finish.hpp"
#include "detail/propagate_labels.hpp"
#include "detail/region_emit.hpp"
#include "detail/region_label.hpp"
#include "detail/region_trace.hpp"
#include "detail/sample_codec.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace slideio::processor {

namespace detail {

// The values ExpandCellsParameters holds.
struct ExpandCellsValues {
    std::string nuclei;
    int32_t radiusPx = 0;
    int32_t maximumNucleusSizePx = 0;
    std::string limit; // empty: no limit
    CellGrowth growth = CellGrowth::Distance;
    std::optional<double> intensityWeight; // absent: 0 with Propagation; refused with Distance
    std::optional<double> intensityCeiling; // absent: none, plus infinity; refused with Distance
    std::optional<int32_t> membraneWidthPx; // absent: no membrane compartment
    std::optional<int32_t> membranePlane; // absent: 0; refused without membraneWidthPx
    std::optional<double> membraneThreshold; // absent: no completeness; refused without membraneWidthPx
    bool containsEdges = true;
    MeasurementSelection measurements = MeasurementSelection::standard();
    std::string targetLayer; // empty: the run's only bound layer
};

struct ExpandCellsParametersAccess {
    // Null for moved-from parameters.
    static const ExpandCellsValues* values(const ExpandCellsParameters& parameters) noexcept;
};

} // namespace detail

class ExpandCellsParameters::Impl : public detail::ExpandCellsValues {};

namespace detail {

const ExpandCellsValues* ExpandCellsParametersAccess::values(const ExpandCellsParameters& parameters) noexcept {
    return parameters.impl_.get();
}

} // namespace detail

namespace {

constexpr const char* kName = "segment.expand_cells";
constexpr int64_t kMaximumSizePx = 4096;
// In the order of CellGrowth's enumerators.
constexpr const char* const kGrowthSpellings[] = {"Distance", "Propagation"};
constexpr const char* kBadGrowth = "must be Distance or Propagation";
constexpr const char* kBadIntensityWeight = "must be finite and not negative";
constexpr const char* kBadIntensityCeiling = "must be finite";
constexpr int32_t kMaximumMembraneWidthPx = 32;
constexpr const char* kBadMembraneWidth = "must be from 1 to 32";
constexpr const char* kBadMembranePlane = "must be from 0 to 2";
constexpr const char* kBadMembraneThreshold = "must be finite";
// The input planes are measured from plane 0, so at most kMaxMeasuredPlanes.
constexpr int32_t kMaximumPlanes = detail::kMaxMeasuredPlanes;
// The sectors of 10 degrees completeness splits the membrane into.
constexpr int32_t kSectors = 36;
constexpr double kPi = 3.14159265358979323846;
// An intensity ceiling no sample is above, which is what an absent one means.
constexpr double kNoCeiling = std::numeric_limits<double>::infinity();

// What one apply() call allocates beyond the input and output blocks, per
// pixel of the halo rect (the tile grown by 2 * maximumNucleusSizePx +
// 2 * radiusPx on every side), cells emitted included (the run's tile filter
// and finishing sink handle each inside apply()). Every halo
// pixel can be a nucleus of its own, so a component and a traced region of its
// own, and every tile pixel a cell. In bytes per pixel:
// - The nuclei's boxes, held throughout: per nucleus a hash-map node, its
//   anchor and box beside two links (48 under MSVC), and its buckets (16
//   each, up to two per node after growth): 80, 96 while they are rehashed.
// - Growth, freed before tracing but for the labels: the seed copy (8), the
//   blocked flags (1), the distance transform's vertical distances (2) and
//   nearest rows (4), the distances (4) and the labels (8): 27.
//   Propagation growth takes 46: the copy of plane 0 (8), the heap's entries
//   (16) and places (4), the closed flags (1), the seed copy (8), the blocked
//   flags (1) and the labels (8). That is above the 27 of Distance growth but
//   far below the 413 of tracing, so the declared figure stays 509.
// - Tracing and emission: as segment.watershed declares, 288, which holds the
//   traced arrays (112), the join keys (8), the visited flags and cursors (5),
//   one IntensityPartial per region and measured plane (144) and a per-pixel
//   int32 (4, here the component labels); beside it, per region, its chosen
//   flag (1), tag (8) and cell index (4), and per cell, at most one per tile
//   pixel, its two compartments' sums (2 x 56): 288 + 13 + 112 = 413, the
//   labels (8) freed before the cell indices and sums are taken.
// The peak is 96 + 413 = 509. The meter, which sees the core library's
// allocations too, measures at most 457 per halo'd pixel (MSVC) on the
// adversarial inputs of test_working_set_segment.cpp: every pixel a nucleus
// of its own, three measured planes, a 257-pixel tile (361 with one plane);
// 231 on one-pixel nuclei on a checkerboard, and under 46 on long thin cells.
// PlaneMean adds nothing: the compartment means come from the sums above.
// Nor does a membrane width, per pixel: the pass over one cell keeps its sums
// and sectors on the stack. Its disc offsets, held while the cells are emitted,
// depend on the width alone and are declared per tile
// (membraneOffsetsBytes()).
constexpr int64_t kBytesPerPixel = 96 + 288 + 1 + 8 + 4 + 2 * 56;
// What does not scale with the tile: one object being emitted, its record and
// the finishing sink's copy, as for segment.connected_components.
// A membrane width adds its disc offsets.
constexpr int64_t kBytesPerTile = 16384;

[[noreturn]] void fail(const std::string& problem) {
    throw InvalidArgumentError((std::string(kName) + ": " + problem).c_str());
}

[[noreturn]] void internal(const std::string& problem) {
    throw InternalError((std::string(kName) + ": " + problem).c_str());
}

int64_t loadInt64(const BlockView& view, int64_t x, int64_t y) {
    int64_t value = 0;
    std::memcpy(&value,
                static_cast<const uint8_t*>(view.planeData(0)) + y * view.planeRowStrideBytes(0) +
                    x * static_cast<int64_t>(sizeof(int64_t)),
                sizeof(value));
    return value;
}

// A nucleus as one tile's halo rect shows it: the bounding box of its pixels
// there, in halo-rect pixels.
struct NucleusBox {
    int32_t minX = std::numeric_limits<int32_t>::max();
    int32_t minY = std::numeric_limits<int32_t>::max();
    int32_t maxX = -1;
    int32_t maxY = -1;
    bool oversize = false;
};

// One compartment of one cell, its nucleus, cytoplasm or membrane: its pixels
// and, per input plane, the sum and the number of its samples, accumulated in
// double in row-major order over the halo rect as the standard measurements
// are: NaN samples skipped, infinite ones counted.
struct CompartmentSums {
    int64_t pixels = 0;
    double sum[kMaximumPlanes] = {};
    int64_t samples[kMaximumPlanes] = {};
};

// The membrane's samples of one plane by sector around the nucleus's centroid:
// per sector their sum and number. A fixed size, so nothing is allocated.
struct SectorSums {
    std::array<double, kSectors> sum{};
    std::array<int64_t, kSectors> samples{};

    // Adds sample @p v, NaN skipped, of the pixel (dx, dy) from the centroid.
    void add(double dx, double dy, double v) {
        if (std::isnan(v)) {
            return;
        }
        // atan2(0, 0) can be asked for, a concave nucleus's centroid lying on a
        // band pixel: it is 0, so that pixel has a sector too.
        const double turn = std::floor(kSectors * (std::atan2(dy, dx) + kPi) / (2.0 * kPi));
        const auto k = static_cast<size_t>(std::clamp(static_cast<int32_t>(turn), 0, kSectors - 1));
        sum[k] += v;
        ++samples[k];
    }

    // The share of the sectors with a sample whose mean is at least
    // @p threshold; absent when no sector has one.
    std::optional<double> completeness(double threshold) const {
        int32_t holding = 0;
        int32_t stained = 0;
        for (size_t k = 0; k < sum.size(); ++k) {
            if (samples[k] > 0) {
                ++holding;
                stained += sum[k] / static_cast<double>(samples[k]) >= threshold ? 1 : 0;
            }
        }
        if (holding == 0) {
            return std::nullopt;
        }
        return static_cast<double>(stained) / static_cast<double>(holding);
    }
};

// What the membrane pass over one cell finds: its pixels outside the nucleus,
// split into the membrane band and the cytoplasm inside it, and the band's
// completeness, absent without a threshold or a sample.
struct MembranePass {
    CompartmentSums membrane;
    CompartmentSums cytoplasm;
    std::optional<double> completeness;
};

// One pixel's offset from another, (dx, dy).
using PixelOffset = std::pair<int32_t, int32_t>;

// The most offsets membraneOffsets(width) holds: those of the square around the
// disc, (2 * width + 1)^2.
constexpr int64_t maximumMembraneOffsets(int32_t width) {
    const int64_t side = 2 * int64_t{width} + 1;
    return side * side;
}

// What membraneOffsets(width) allocates: 33800 bytes at the largest width, 32.
constexpr int64_t membraneOffsetsBytes(int32_t width) {
    return maximumMembraneOffsets(width) * static_cast<int64_t>(sizeof(PixelOffset));
}

// The offsets (dx, dy) other than (0, 0) with dx^2 + dy^2 <= width^2 + width,
// which for integers is (width + 1/2)^2: a pixel is membrane when one of them
// leads outside its cell. Reserved once, so that growing never holds two copies.
std::vector<PixelOffset> membraneOffsets(int32_t width) {
    std::vector<PixelOffset> offsets;
    offsets.reserve(static_cast<size_t>(maximumMembraneOffsets(width)));
    for (int32_t dy = -width; dy <= width; ++dy) {
        for (int32_t dx = -width; dx <= width; ++dx) {
            if ((dx != 0 || dy != 0) && dx * dx + dy * dy <= width * width + width) {
                offsets.emplace_back(dx, dy);
            }
        }
    }
    return offsets;
}

// Sets `<compartment>.plane.<plane>.mean` from @p sum over @p samples samples;
// nothing when there is no sample.
void setPlaneMean(MeasurementSet& set, const char* compartment, int32_t plane, double sum, int64_t samples) {
    if (samples > 0) {
        set.set((std::string(compartment) + ".plane." + std::to_string(plane) + ".mean").c_str(),
                sum / static_cast<double>(samples), MeasurementUnit::Intensity);
    }
}

// Sets `<compartment>.plane.<plane>.integrated`, @p sum over the level-0 pixel
// area of one level pixel, @p pixelArea; nothing when there is no sample.
void setPlaneIntegrated(MeasurementSet& set, const char* compartment, int32_t plane, double sum, int64_t samples,
                        double pixelArea) {
    if (samples > 0) {
        set.set((std::string(compartment) + ".plane." + std::to_string(plane) + ".integrated").c_str(),
                sum * pixelArea, MeasurementUnit::Intensity);
    }
}

class ExpandCellsOperation : public Operation {
public:
    explicit ExpandCellsOperation(const detail::ExpandCellsValues& p)
        : nuclei_(p.nuclei),
          radius_(p.radiusPx),
          size_(p.maximumNucleusSizePx),
          limit_(p.limit),
          growth_(p.growth),
          weight_(p.intensityWeight.value_or(0.0)),
          ceiling_(p.intensityCeiling.value_or(kNoCeiling)),
          membraneWidth_(p.membraneWidthPx.value_or(0)),
          membranePlane_(p.membranePlane.value_or(0)),
          membraneThreshold_(p.membraneThreshold),
          containsEdges_(p.containsEdges),
          plan_(p.measurements, 0.0, 0.0, true) {
        parameters_.setString("nuclei", p.nuclei.c_str())
            .setInt("radiusPx", p.radiusPx)
            .setInt("maximumNucleusSizePx", p.maximumNucleusSizePx)
            .setString("limit", p.limit.c_str())
            .setBool("containsEdges", p.containsEdges)
            .setString("measurements", detail::formatMeasurementSelection(p.measurements).c_str());
        if (!p.targetLayer.empty()) {
            parameters_.setString("targetLayer", p.targetLayer.c_str());
        }
        // Recorded only when they say something, so a Distance bag is what it
        // was before these keys existed.
        if (p.growth != CellGrowth::Distance) {
            parameters_.setString("growth", kGrowthSpellings[static_cast<int32_t>(p.growth)]);
        }
        if (p.intensityWeight) {
            parameters_.setDouble("intensityWeight", *p.intensityWeight);
        }
        if (p.intensityCeiling) {
            parameters_.setDouble("intensityCeiling", *p.intensityCeiling);
        }
        if (p.membraneWidthPx) {
            parameters_.setInt("membraneWidthPx", *p.membraneWidthPx);
        }
        if (p.membranePlane) {
            parameters_.setInt("membranePlane", *p.membranePlane);
        }
        if (membraneThreshold_) {
            parameters_.setDouble("membraneThreshold", *membraneThreshold_);
        }
    }

    const char* name() const override { return kName; }
    ChannelArity arity() const override { return ChannelArity::Joint; }
    bool requiresUniformTypes() const override { return true; }
    DataTypeSet supportedTypes() const override { return DataTypeSet::all(); }
    // A pixel of a cell this tile owns lies within size - 1 + radius of the
    // tile rect, and every seed pixel competing for it within radius more, so
    // within size - 1 + 2 * radius; size + 1 beyond that, a competitor that
    // leaves the halo shows a side longer than size, so every tile judges it
    // oversize alike. The same holds for Propagation growth: a path costs at
    // least its length, so one within the radius stays within it. A membrane
    // width adds nothing: a pixel carries a cell's label only within the radius
    // of the cell's own nucleus, so this halo decides whether any pixel is the
    // cell's, and a pixel beyond it never is.
    Halo halo() const override { return Halo::uniform(2 * size_ + 2 * radius_); }
    DataType outputType(DataType) const override { return DataType::Int32; }
    int32_t outputPlaneCount(int32_t inputPlaneCount) const override {
        if (inputPlaneCount < 1 || inputPlaneCount > kMaximumPlanes) {
            fail("takes one to three planes, each a measured channel; the input has " +
                 std::to_string(inputPlaneCount));
        }
        if (membranePlane_ >= inputPlaneCount) {
            fail("membranePlane " + std::to_string(membranePlane_) + " but the input has " +
                 std::to_string(inputPlaneCount) + " planes");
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
    int64_t workingSetBytesPerTile() const override {
        return kBytesPerTile + (membraneWidth_ > 0 ? membraneOffsetsBytes(membraneWidth_) : 0);
    }
    // Always named: the run admits each cell at its nucleus's anchor.
    const char* provenanceBinding() const override { return nuclei_.c_str(); }
    EmitEdge provenanceEdge() const override { return containsEdges_ ? EmitEdge::Contains : EmitEdge::NoEdge; }

    void apply(OperationContext& context) override {
        const BlockView& in = context.input();
        BlockView& out = context.output();
        const Rect64 tile = context.tileRectAtLevel();
        const Rect64 halo = context.haloRectAtLevel();
        if (in.planeCount() < 1) {
            internal("the input has no plane");
        }
        outputPlaneCount(in.planeCount());
        if (out.planeCount() != 1 || out.planeType(0) != DataType::Int32 || out.width() != tile.width ||
            out.height() != tile.height || out.planeRowStrideBytes(0) % 4 != 0) {
            internal("the output is not one Int32 plane of the tile");
        }
        if (in.width() != halo.width || in.height() != halo.height) {
            internal("the input does not cover the halo rect");
        }
        if (!(halo.intersected(tile) == tile)) {
            internal("the halo rect does not contain the tile");
        }
        // Everything a run could refuse is checked before anything is emitted.
        const BlockView& nuclei = boundNuclei(context);
        const BlockView* limit = limit_.empty() ? nullptr : &boundLimit(context);

        const int64_t width = halo.width;
        const int64_t height = halo.height;
        if (width * height >= std::numeric_limits<int32_t>::max()) {
            fail("the tile has too many pixels to label");
        }
        const auto pixels = static_cast<size_t>(width * height);
        const Rect64 level = context.levelRectAtLevel();
        const bool levelKnown = level.width > 0 && level.height > 0;
        // Whether halo-rect pixel (x, y) lies inside the level; an unknown
        // level holds every pixel.
        const auto insideLevel = [&](int64_t x, int64_t y) {
            const int64_t lx = halo.x + x;
            const int64_t ly = halo.y + y;
            return !levelKnown ||
                   (lx >= level.x && ly >= level.y && lx < level.x + level.width && ly < level.y + level.height);
        };
        // The nucleus at halo-rect pixel (x, y), or -1.
        const auto nucleusAt = [&](int64_t x, int64_t y) {
            return insideLevel(x, y) ? loadInt64(nuclei, x, y) : int64_t{-1};
        };

        // 1-2. Each nucleus's box within the halo rect.
        std::unordered_map<int64_t, NucleusBox> boxes;
        {
            int64_t last = -1;
            NucleusBox* box = nullptr;
            for (int64_t y = 0; y < height; ++y) {
                for (int64_t x = 0; x < width; ++x) {
                    const int64_t anchor = nucleusAt(x, y);
                    if (anchor == -1) {
                        continue;
                    }
                    if (box == nullptr || anchor != last) {
                        box = &boxes[anchor];
                        last = anchor;
                    }
                    box->minX = std::min(box->minX, static_cast<int32_t>(x));
                    box->minY = std::min(box->minY, static_cast<int32_t>(y));
                    box->maxX = std::max(box->maxX, static_cast<int32_t>(x));
                    box->maxY = std::max(box->maxY, static_cast<int32_t>(y));
                }
            }
        }

        // 3. Oversize nuclei grow nothing; each is counted by the tile that
        // would keep an object anchored at its anchor (admitsAnchor(): the
        // tile holds it, then the ROI exactly, then the mask), so the total
        // does not depend on the tile size and agrees with what the run keeps.
        const double scale = context.levelScale();
        const auto anchorPoint = [](int64_t anchor) {
            return Point64{anchor & ((int64_t(1) << 31) - 1), anchor >> 31};
        };
        // A nucleus's anchor pixel, the level pixel the run's filter and mask
        // judge its anchor by; false where none is (only at a scale so small
        // that its level ordinate would pass 2^62), and so held by no tile.
        const auto anchorLevelPixel = [&context](int64_t anchor, Point64& pixel) {
            return detail::anchorLevelPixel(anchor, context, pixel);
        };
        int64_t oversize = 0;
        for (auto& entry : boxes) {
            NucleusBox& box = entry.second;
            box.oversize = static_cast<int64_t>(box.maxX) - box.minX + 1 > size_ ||
                           static_cast<int64_t>(box.maxY) - box.minY + 1 > size_;
            if (box.oversize && context.admitsAnchor(anchorPoint(entry.first))) {
                ++oversize;
            }
        }
        if (oversize > 0) {
            context.countOversizeObjects(oversize);
        }

        // 4. The seeds, the eligible nuclei's pixels; the blocked pixels,
        // beyond the level, of an oversize nucleus or held at 0 by the limit.
        // Each pixel then belongs to the nearest seed within the radius, or
        // with Propagation growth to the one with the cheapest path of at most
        // the radius over plane 0; a seed pixel to its own nucleus, a blocked
        // one to none.
        std::vector<int64_t> labels(pixels);
        {
            std::vector<int64_t> seeds(pixels, -1);
            std::vector<uint8_t> blocked(pixels, 0);
            int64_t last = -1;
            bool lastOversize = false;
            for (int64_t y = 0; y < height; ++y) {
                const uint8_t* limitRow =
                    limit == nullptr ? nullptr
                                     : static_cast<const uint8_t*>(limit->planeData(0)) + y * limit->planeRowStrideBytes(0);
                for (int64_t x = 0; x < width; ++x) {
                    const size_t i = static_cast<size_t>(y * width + x);
                    if (!insideLevel(x, y)) {
                        blocked[i] = 1;
                        continue;
                    }
                    const int64_t anchor = loadInt64(nuclei, x, y);
                    if (anchor != -1) {
                        if (anchor != last) {
                            last = anchor;
                            lastOversize = boxes.at(anchor).oversize;
                        }
                        if (lastOversize) {
                            blocked[i] = 1;
                        } else {
                            seeds[i] = anchor;
                        }
                        continue;
                    }
                    if (limitRow != nullptr &&
                        !detail::isForegroundSample(
                            detail::sampleAsDouble(detail::readSample(limitRow, x, limit->planeType(0))))) {
                        blocked[i] = 1;
                    }
                }
            }
            if (growth_ == CellGrowth::Propagation) {
                std::vector<double> plane(pixels);
                for (int64_t y = 0; y < height; ++y) {
                    const auto* row = static_cast<const uint8_t*>(in.planeData(0)) + y * in.planeRowStrideBytes(0);
                    for (int64_t x = 0; x < width; ++x) {
                        plane[static_cast<size_t>(y * width + x)] =
                            detail::sampleAsDouble(detail::readSample(row, x, in.planeType(0)));
                    }
                }
                detail::propagateLabels(kName, seeds.data(), blocked.data(), plane.data(), width, height, weight_,
                                        ceiling_, radius_, labels.data());
            } else {
                std::vector<float> distance(pixels);
                detail::labelledDistance(kName, seeds.data(), width, width, height, radius_, distance.data(),
                                         labels.data());
            }
            for (size_t i = 0; i < pixels; ++i) {
                if (seeds[i] != -1) {
                    labels[i] = seeds[i];
                } else if (blocked[i] != 0) {
                    labels[i] = -1;
                }
            }
        }

        // 5. The 4-connected components of one label each.
        std::vector<int32_t> components(pixels);
        detail::labelRegions(
            components.data(), width, width, height, false, width * height, kName,
            [&](int64_t x, int64_t y) { return labels[static_cast<size_t>(y * width + x)] != -1; },
            [&](int64_t x, int64_t y, int64_t nx, int64_t ny) {
                return labels[static_cast<size_t>(y * width + x)] == labels[static_cast<size_t>(ny * width + nx)];
            });
        const detail::TracedRegions traced = detail::traceRegions(components.data(), width, height, width, false);

        // 5-6. A cell is the component holding its nucleus's anchor pixel, and
        // this tile's when its rect holds that pixel.
        const size_t regionCount = traced.regions.size();
        std::vector<uint8_t> chosen(regionCount, 0);
        std::vector<int64_t> tags(regionCount, -1);
        for (const auto& entry : boxes) {
            if (entry.second.oversize) {
                continue;
            }
            Point64 pixel{0, 0};
            if (!anchorLevelPixel(entry.first, pixel) || !tile.contains(pixel)) {
                continue;
            }
            const size_t i = static_cast<size_t>((pixel.y - halo.y) * width + (pixel.x - halo.x));
            if (labels[i] != entry.first) {
                continue;
            }
            const int32_t region = traced.regionOfLabel[static_cast<size_t>(components[i])];
            if (region < 0) {
                internal("a nucleus's anchor pixel lies in no traced region");
            }
            chosen[static_cast<size_t>(region)] = 1;
            tags[static_cast<size_t>(region)] = entry.first;
        }
        std::vector<int64_t>().swap(labels);

        // The cells' 1-based indices, in the order they are emitted.
        std::vector<int32_t> entries(regionCount, 0);
        int32_t emitted = 0;
        for (size_t r = 0; r < regionCount; ++r) {
            if (chosen[r] != 0) {
                entries[r] = ++emitted;
            }
        }

        // One pass over the cells' pixels sums each cell's compartments:
        // sums[2 * (entry - 1)] its nucleus, the pixels the nuclei raster gives
        // its nucleus's anchor, and the next the rest, its cytoplasm and any
        // membrane; over input plane p at (x, y) of the halo rect, in
        // row-major order.
        const int32_t planes = in.planeCount();
        const auto sampleAt = [&in](int32_t p, int64_t x, int64_t y) {
            const auto* row = static_cast<const uint8_t*>(in.planeData(p)) + y * in.planeRowStrideBytes(p);
            return detail::sampleAsDouble(detail::readSample(row, x, in.planeType(p)));
        };
        const auto addPixel = [&](CompartmentSums& own, int64_t x, int64_t y) {
            ++own.pixels;
            for (int32_t p = 0; p < planes; ++p) {
                const double v = sampleAt(p, x, y);
                if (!std::isnan(v)) {
                    own.sum[p] += v;
                    ++own.samples[p];
                }
            }
        };
        std::vector<CompartmentSums> sums(2 * static_cast<size_t>(emitted));
        // 8. The same pass writes the output plane: a tile pixel of a cell
        // holds its index, any other 0.
        auto* outBase = static_cast<uint8_t*>(out.planeData(0));
        const int64_t outStride = out.planeRowStrideBytes(0);
        for (int64_t y = 0; y < tile.height; ++y) {
            std::fill_n(reinterpret_cast<int32_t*>(outBase + y * outStride), static_cast<size_t>(tile.width), 0);
        }
        const int64_t offsetX = tile.x - halo.x;
        const int64_t offsetY = tile.y - halo.y;
        for (int64_t y = 0; y < height; ++y) {
            for (int64_t x = 0; x < width; ++x) {
                const int32_t component = components[static_cast<size_t>(y * width + x)];
                if (component == 0) {
                    continue;
                }
                const int32_t region = traced.regionOfLabel[static_cast<size_t>(component)];
                if (region < 0 || chosen[static_cast<size_t>(region)] == 0) {
                    continue;
                }
                const bool inNucleus = loadInt64(nuclei, x, y) == tags[static_cast<size_t>(region)];
                CompartmentSums& own =
                    sums[2 * static_cast<size_t>(entries[static_cast<size_t>(region)] - 1) + (inNucleus ? 0 : 1)];
                addPixel(own, x, y);
                const int64_t tx = x - offsetX;
                const int64_t ty = y - offsetY;
                if (tx >= 0 && ty >= 0 && tx < tile.width && ty < tile.height) {
                    reinterpret_cast<int32_t*>(outBase + ty * outStride)[tx] = entries[static_cast<size_t>(region)];
                }
            }
        }

        // With a membrane width, a second pass per cell splits the rest into
        // membrane and cytoplasm.
        const bool hasMembrane = membraneWidth_ > 0;
        const std::vector<PixelOffset> discOffsets =
            hasMembrane ? membraneOffsets(membraneWidth_) : std::vector<PixelOffset>();
        // Whether pixel (x, y) of the halo rect is one of region's; a pixel
        // beyond the rect is not.
        const auto inRegion = [&](int64_t x, int64_t y, int32_t region) {
            if (x < 0 || y < 0 || x >= width || y >= height) {
                return false;
            }
            const int32_t component = components[static_cast<size_t>(y * width + x)];
            return component != 0 && traced.regionOfLabel[static_cast<size_t>(component)] == region;
        };
        // Whether pixel (x, y) of region, outside its nucleus, is membrane.
        const auto isMembranePixel = [&](int64_t x, int64_t y, int32_t region) {
            for (const auto& offset : discOffsets) {
                if (!inRegion(x + offset.first, y + offset.second, region)) {
                    return true;
                }
            }
            return false;
        };
        // The pass over one cell: the box of its outer ring, whose vertices
        // are pixel corners, in row-major order.
        const auto measureMembrane = [&](int32_t region) {
            const detail::TracedRing& outer = traced.ring(region, 0);
            const Point64* points = traced.ringPoints(outer);
            int64_t minX = points[0].x;
            int64_t minY = points[0].y;
            int64_t maxX = minX;
            int64_t maxY = minY;
            for (int32_t i = 1; i < outer.count; ++i) {
                minX = std::min(minX, points[i].x);
                minY = std::min(minY, points[i].y);
                maxX = std::max(maxX, points[i].x);
                maxY = std::max(maxY, points[i].y);
            }
            const int64_t tag = tags[static_cast<size_t>(region)];
            // For completeness, the nucleus's centroid as an offset from its
            // anchor pixel, so the arithmetic is the same at every tile size.
            // A cell can lack nucleus pixels only when its anchor pixel is not
            // the nucleus's own; it then has no centroid and no completeness.
            int64_t anchorX = 0;
            int64_t anchorY = 0;
            double centroidX = 0.0;
            double centroidY = 0.0;
            bool hasCentroid = false;
            if (membraneThreshold_) {
                Point64 pixel{0, 0};
                if (!anchorLevelPixel(tag, pixel)) {
                    internal("a cell's nucleus has no anchor pixel");
                }
                anchorX = pixel.x - halo.x;
                anchorY = pixel.y - halo.y;
                int64_t count = 0;
                int64_t sumX = 0;
                int64_t sumY = 0;
                for (int64_t y = minY; y < maxY; ++y) {
                    for (int64_t x = minX; x < maxX; ++x) {
                        if (inRegion(x, y, region) && loadInt64(nuclei, x, y) == tag) {
                            ++count;
                            sumX += x - anchorX;
                            sumY += y - anchorY;
                        }
                    }
                }
                if (count > 0) {
                    centroidX = static_cast<double>(sumX) / static_cast<double>(count);
                    centroidY = static_cast<double>(sumY) / static_cast<double>(count);
                    hasCentroid = true;
                }
            }
            MembranePass pass;
            SectorSums sectors;
            for (int64_t y = minY; y < maxY; ++y) {
                for (int64_t x = minX; x < maxX; ++x) {
                    if (!inRegion(x, y, region) || loadInt64(nuclei, x, y) == tag) {
                        continue;
                    }
                    const bool inMembrane = isMembranePixel(x, y, region);
                    addPixel(inMembrane ? pass.membrane : pass.cytoplasm, x, y);
                    if (inMembrane && hasCentroid) {
                        sectors.add(static_cast<double>(x - anchorX) - centroidX,
                                    static_cast<double>(y - anchorY) - centroidY, sampleAt(membranePlane_, x, y));
                    }
                }
            }
            if (membraneThreshold_) {
                pass.completeness = sectors.completeness(*membraneThreshold_);
            }
            return pass;
        };

        // 7. The cells, whole, each tagged with its nucleus's anchor and
        // measured by compartment: areas in level-0 square pixels, the whole
        // cell's sums those of its nucleus plus those of the rest, so the same
        // to the bit with and without a membrane.
        const double pixelArea = scale * scale;
        const std::function<void(int32_t, ObjectRecord&)> decorate = [&](int32_t region, ObjectRecord& record) {
            const size_t first = 2 * static_cast<size_t>(entries[static_cast<size_t>(region)] - 1);
            const CompartmentSums& nucleus = sums[first];
            const CompartmentSums& rest = sums[first + 1];
            MembranePass pass;
            if (hasMembrane) {
                pass = measureMembrane(region);
            }
            const CompartmentSums& membrane = pass.membrane;
            const CompartmentSums& cytoplasm = hasMembrane ? pass.cytoplasm : rest;
            MeasurementSet& set = record.measurements();
            const double nucleusArea = static_cast<double>(nucleus.pixels) * pixelArea;
            const double restArea = static_cast<double>(rest.pixels) * pixelArea;
            set.set("nucleus.area", nucleusArea, MeasurementUnit::SquarePixels);
            set.set("cytoplasm.area", static_cast<double>(cytoplasm.pixels) * pixelArea,
                    MeasurementUnit::SquarePixels);
            if (hasMembrane) {
                set.set("membrane.area", static_cast<double>(membrane.pixels) * pixelArea,
                        MeasurementUnit::SquarePixels);
            }
            if (pass.completeness) {
                set.set("membrane.completeness", *pass.completeness, MeasurementUnit::Dimensionless);
            }
            // Over the compartments' sum, not the polygon's `area`, so exact
            // at any level scale and never above 1; a cell holds its nucleus's
            // anchor pixel, so the sum is positive.
            set.set("nucleus.fraction", nucleusArea / (nucleusArea + restArea), MeasurementUnit::Dimensionless);
            for (int32_t p = 0; p < planes; ++p) {
                setPlaneMean(set, "nucleus", p, nucleus.sum[p], nucleus.samples[p]);
                setPlaneMean(set, "cytoplasm", p, cytoplasm.sum[p], cytoplasm.samples[p]);
                if (hasMembrane) {
                    setPlaneMean(set, "membrane", p, membrane.sum[p], membrane.samples[p]);
                }
                setPlaneMean(set, "cell", p, nucleus.sum[p] + rest.sum[p], nucleus.samples[p] + rest.samples[p]);
                if (plan_.integrated()) {
                    setPlaneIntegrated(set, "nucleus", p, nucleus.sum[p], nucleus.samples[p], pixelArea);
                    setPlaneIntegrated(set, "cytoplasm", p, cytoplasm.sum[p], cytoplasm.samples[p], pixelArea);
                    if (hasMembrane) {
                        setPlaneIntegrated(set, "membrane", p, membrane.sum[p], membrane.samples[p], pixelArea);
                    }
                    setPlaneIntegrated(set, "cell", p, nucleus.sum[p] + rest.sum[p],
                                       nucleus.samples[p] + rest.samples[p], pixelArea);
                }
            }
        };
        detail::emitWholeRegions(context, components.data(), width, halo, traced, chosen.data(),
                                 detail::measuredPlanes(context, 0, kName), 0, tags.data(), &decorate,
                                 plan_.integratedScale(scale));
    }

private:
    // The raster bound under `nuclei`, checked to be one Int64 plane over the
    // halo rect.
    const BlockView& boundNuclei(const OperationContext& context) const {
        const BlockView* raster = context.auxiliary(nuclei_.c_str());
        if (raster == nullptr) {
            fail("parameter 'nuclei': no raster is bound under '" + nuclei_ + "'");
        }
        if (raster->planeCount() != 1 || raster->planeType(0) != DataType::Int64) {
            fail("parameter 'nuclei': the raster bound under '" + nuclei_ + "' is not one Int64 plane");
        }
        checkCoversHalo(context, *raster, nuclei_);
        return *raster;
    }

    // The raster bound under `limit`, checked to be one plane over the halo
    // rect.
    const BlockView& boundLimit(const OperationContext& context) const {
        const BlockView* raster = context.auxiliary(limit_.c_str());
        if (raster == nullptr) {
            fail("parameter 'limit': no raster is bound under '" + limit_ + "'");
        }
        if (raster->planeCount() != 1) {
            fail("parameter 'limit': the raster bound under '" + limit_ + "' is not one plane");
        }
        checkCoversHalo(context, *raster, limit_);
        return *raster;
    }

    static void checkCoversHalo(const OperationContext& context, const BlockView& raster, const std::string& binding) {
        const Rect64 halo = context.haloRectAtLevel();
        if (raster.width() != halo.width || raster.height() != halo.height) {
            internal("the raster bound under '" + binding + "' does not cover the halo rect");
        }
    }

    std::string nuclei_;
    int32_t radius_;
    int32_t size_;
    std::string limit_;
    CellGrowth growth_;
    double weight_; // of Propagation growth
    double ceiling_; // of Propagation growth
    int32_t membraneWidth_; // 0: no membrane compartment
    int32_t membranePlane_; // the input plane completeness reads
    std::optional<double> membraneThreshold_; // absent: no completeness
    bool containsEdges_;
    detail::MeasurementPlan plan_;
    OperationParameters parameters_;
};

bool isIntensityWeight(double weight) { return std::isfinite(weight) && weight >= 0.0; }

bool isIntensityCeiling(double ceiling) { return std::isfinite(ceiling); }

// In int64, so that a value read by name is judged before it is narrowed.
bool isMembraneWidth(int64_t width) { return width >= 1 && width <= kMaximumMembraneWidthPx; }

bool isMembranePlane(int64_t plane) { return plane >= 0 && plane < kMaximumPlanes; }

bool isMembraneThreshold(double threshold) { return std::isfinite(threshold); }

// Checks the values and creates the operation from them.
OperationPtr makeFrom(const detail::ExpandCellsValues& p) {
    if (p.nuclei.empty()) {
        fail("parameter 'nuclei' must not be empty");
    }
    if (p.radiusPx < 1 || p.radiusPx > kMaximumSizePx) {
        fail("parameter 'radiusPx' must be from 1 to 4096");
    }
    if (p.maximumNucleusSizePx < 1 || p.maximumNucleusSizePx > kMaximumSizePx) {
        fail("parameter 'maximumNucleusSizePx' must be from 1 to 4096");
    }
    if (p.limit == p.nuclei) {
        fail("parameter 'limit' must differ from 'nuclei'");
    }
    if (p.growth != CellGrowth::Distance && p.growth != CellGrowth::Propagation) {
        fail(std::string("parameter 'growth' ") + kBadGrowth);
    }
    if (p.intensityWeight && p.growth != CellGrowth::Propagation) {
        fail("parameter 'intensityWeight' applies only to Propagation growth");
    }
    if (p.intensityWeight && !isIntensityWeight(*p.intensityWeight)) {
        fail(std::string("parameter 'intensityWeight' ") + kBadIntensityWeight);
    }
    if (p.intensityCeiling && p.growth != CellGrowth::Propagation) {
        fail("parameter 'intensityCeiling' applies only to Propagation growth");
    }
    if (p.intensityCeiling && !isIntensityCeiling(*p.intensityCeiling)) {
        fail(std::string("parameter 'intensityCeiling' ") + kBadIntensityCeiling);
    }
    if (p.membraneWidthPx && !isMembraneWidth(*p.membraneWidthPx)) {
        fail(std::string("parameter 'membraneWidthPx' ") + kBadMembraneWidth);
    }
    if (p.membranePlane && !isMembranePlane(*p.membranePlane)) {
        fail(std::string("parameter 'membranePlane' ") + kBadMembranePlane);
    }
    if (p.membraneThreshold && !isMembraneThreshold(*p.membraneThreshold)) {
        fail(std::string("parameter 'membraneThreshold' ") + kBadMembraneThreshold);
    }
    if (p.membranePlane && !p.membraneWidthPx) {
        fail("parameter 'membranePlane' applies only with membraneWidthPx");
    }
    if (p.membraneThreshold && !p.membraneWidthPx) {
        fail("parameter 'membraneThreshold' applies only with membraneWidthPx");
    }
    return std::make_shared<ExpandCellsOperation>(p);
}

// A size key read from the bag: required, so an absent key is refused as such
// rather than as a value out of range; a value beyond int32 is refused as one
// out of range.
int32_t readSize(detail::BagReader& bag, const char* key) {
    if (!bag.contains(key)) {
        bag.throwBadValue(key, "is required");
    }
    const int64_t value = bag.getInt(key, 0);
    if (value < 1 || value > kMaximumSizePx) {
        bag.throwBadValue(key, "must be from 1 to 4096");
    }
    return static_cast<int32_t>(value);
}

// The growth key; an unknown spelling is refused with the accepted ones, which
// BagReader::getEnum() does not name.
CellGrowth readGrowth(detail::BagReader& bag, const OperationParameters& parameters) {
    const char* text = parameters.getString("growth", nullptr);
    if (text != nullptr && std::strcmp(text, kGrowthSpellings[0]) != 0 && std::strcmp(text, kGrowthSpellings[1]) != 0) {
        bag.throwBadValue("growth", kBadGrowth);
    }
    return bag.getEnum("growth", CellGrowth::Distance, kGrowthSpellings, 2);
}

OperationPtr expandCellsFromParameters(const OperationParameters& parameters) {
    detail::BagReader bag(kName, parameters);
    detail::ExpandCellsValues p;
    p.nuclei = bag.getString("nuclei", "");
    p.radiusPx = readSize(bag, "radiusPx");
    p.maximumNucleusSizePx = readSize(bag, "maximumNucleusSizePx");
    p.limit = bag.getString("limit", "");
    p.growth = readGrowth(bag, parameters);
    if (bag.contains("intensityWeight")) {
        p.intensityWeight = bag.getDouble("intensityWeight", 0.0);
    }
    if (bag.contains("intensityCeiling")) {
        p.intensityCeiling = bag.getDouble("intensityCeiling", kNoCeiling);
    }
    if (bag.contains("membraneWidthPx")) {
        const int64_t width = bag.getInt("membraneWidthPx", 0);
        if (!isMembraneWidth(width)) {
            bag.throwBadValue("membraneWidthPx", kBadMembraneWidth);
        }
        p.membraneWidthPx = static_cast<int32_t>(width);
    }
    if (bag.contains("membranePlane")) {
        const int64_t plane = bag.getInt("membranePlane", 0);
        if (!isMembranePlane(plane)) {
            bag.throwBadValue("membranePlane", kBadMembranePlane);
        }
        p.membranePlane = static_cast<int32_t>(plane);
    }
    if (bag.contains("membraneThreshold")) {
        p.membraneThreshold = bag.getDouble("membraneThreshold", 0.0);
    }
    p.containsEdges = bag.getBool("containsEdges", true);
    const char* measurements = bag.getString("measurements", nullptr);
    if (measurements != nullptr) {
        MeasurementSelection selection;
        if (!detail::parseMeasurementSelection(measurements, selection)) {
            bag.throwBadValue("measurements", "is not a comma-separated list of MeasurementKind spellings");
        }
        p.measurements = selection;
    }
    p.targetLayer = bag.getString("targetLayer", "");
    bag.finish();
    return makeFrom(p);
}

void checkNotMovedFrom(const void* impl) {
    if (impl == nullptr) {
        throw InvalidArgumentError("ExpandCellsParameters: the parameters were moved from");
    }
}

void checkNotNull(const char* value, const char* key) {
    if (value == nullptr) {
        throw InvalidArgumentError(
            (std::string("ExpandCellsParameters: parameter '") + key + "' must not be null").c_str());
    }
}

} // namespace

ExpandCellsParameters::ExpandCellsParameters() : impl_(std::make_unique<Impl>()) {}

ExpandCellsParameters::ExpandCellsParameters(const ExpandCellsParameters& other)
    : impl_(other.impl_ ? std::make_unique<Impl>(*other.impl_) : nullptr) {}

ExpandCellsParameters::ExpandCellsParameters(ExpandCellsParameters&& other) noexcept = default;

ExpandCellsParameters& ExpandCellsParameters::operator=(const ExpandCellsParameters& other) {
    if (this != &other) {
        std::unique_ptr<Impl> copy = other.impl_ ? std::make_unique<Impl>(*other.impl_) : nullptr;
        impl_ = std::move(copy);
    }
    return *this;
}

ExpandCellsParameters& ExpandCellsParameters::operator=(ExpandCellsParameters&& other) noexcept = default;

ExpandCellsParameters::~ExpandCellsParameters() = default;

ExpandCellsParameters& ExpandCellsParameters::nuclei(const char* bindingName) {
    checkNotMovedFrom(impl_.get());
    checkNotNull(bindingName, "nuclei");
    impl_->nuclei = bindingName;
    return *this;
}

ExpandCellsParameters& ExpandCellsParameters::radiusPx(int32_t radius) {
    checkNotMovedFrom(impl_.get());
    impl_->radiusPx = radius;
    return *this;
}

ExpandCellsParameters& ExpandCellsParameters::maximumNucleusSizePx(int32_t size) {
    checkNotMovedFrom(impl_.get());
    impl_->maximumNucleusSizePx = size;
    return *this;
}

ExpandCellsParameters& ExpandCellsParameters::limit(const char* bindingName) {
    checkNotMovedFrom(impl_.get());
    checkNotNull(bindingName, "limit");
    impl_->limit = bindingName;
    return *this;
}

ExpandCellsParameters& ExpandCellsParameters::growth(CellGrowth growth) {
    checkNotMovedFrom(impl_.get());
    impl_->growth = growth;
    return *this;
}

CellGrowth ExpandCellsParameters::growth() const {
    checkNotMovedFrom(impl_.get());
    return impl_->growth;
}

ExpandCellsParameters& ExpandCellsParameters::intensityWeight(double weight) {
    checkNotMovedFrom(impl_.get());
    if (!isIntensityWeight(weight)) {
        throw InvalidArgumentError(
            (std::string("ExpandCellsParameters: parameter 'intensityWeight' ") + kBadIntensityWeight).c_str());
    }
    impl_->intensityWeight = weight;
    return *this;
}

bool ExpandCellsParameters::hasIntensityWeight() const {
    checkNotMovedFrom(impl_.get());
    return impl_->intensityWeight.has_value();
}

double ExpandCellsParameters::intensityWeight() const {
    checkNotMovedFrom(impl_.get());
    return impl_->intensityWeight.value_or(0.0);
}

ExpandCellsParameters& ExpandCellsParameters::intensityCeiling(double ceiling) {
    checkNotMovedFrom(impl_.get());
    if (!isIntensityCeiling(ceiling)) {
        throw InvalidArgumentError(
            (std::string("ExpandCellsParameters: parameter 'intensityCeiling' ") + kBadIntensityCeiling).c_str());
    }
    impl_->intensityCeiling = ceiling;
    return *this;
}

bool ExpandCellsParameters::hasIntensityCeiling() const {
    checkNotMovedFrom(impl_.get());
    return impl_->intensityCeiling.has_value();
}

double ExpandCellsParameters::intensityCeiling() const {
    checkNotMovedFrom(impl_.get());
    return impl_->intensityCeiling.value_or(kNoCeiling);
}

ExpandCellsParameters& ExpandCellsParameters::membraneWidthPx(int32_t width) {
    checkNotMovedFrom(impl_.get());
    if (!isMembraneWidth(width)) {
        throw InvalidArgumentError(
            (std::string("ExpandCellsParameters: parameter 'membraneWidthPx' ") + kBadMembraneWidth).c_str());
    }
    impl_->membraneWidthPx = width;
    return *this;
}

bool ExpandCellsParameters::hasMembraneWidthPx() const {
    checkNotMovedFrom(impl_.get());
    return impl_->membraneWidthPx.has_value();
}

int32_t ExpandCellsParameters::membraneWidthPx() const {
    checkNotMovedFrom(impl_.get());
    return impl_->membraneWidthPx.value_or(0);
}

ExpandCellsParameters& ExpandCellsParameters::membranePlane(int32_t plane) {
    checkNotMovedFrom(impl_.get());
    if (!isMembranePlane(plane)) {
        throw InvalidArgumentError(
            (std::string("ExpandCellsParameters: parameter 'membranePlane' ") + kBadMembranePlane).c_str());
    }
    impl_->membranePlane = plane;
    return *this;
}

int32_t ExpandCellsParameters::membranePlane() const {
    checkNotMovedFrom(impl_.get());
    return impl_->membranePlane.value_or(0);
}

ExpandCellsParameters& ExpandCellsParameters::membraneThreshold(double threshold) {
    checkNotMovedFrom(impl_.get());
    if (!isMembraneThreshold(threshold)) {
        throw InvalidArgumentError(
            (std::string("ExpandCellsParameters: parameter 'membraneThreshold' ") + kBadMembraneThreshold).c_str());
    }
    impl_->membraneThreshold = threshold;
    return *this;
}

bool ExpandCellsParameters::hasMembraneThreshold() const {
    checkNotMovedFrom(impl_.get());
    return impl_->membraneThreshold.has_value();
}

double ExpandCellsParameters::membraneThreshold() const {
    checkNotMovedFrom(impl_.get());
    return impl_->membraneThreshold.value_or(std::numeric_limits<double>::quiet_NaN());
}

ExpandCellsParameters& ExpandCellsParameters::containsEdges(bool enabled) {
    checkNotMovedFrom(impl_.get());
    impl_->containsEdges = enabled;
    return *this;
}

ExpandCellsParameters& ExpandCellsParameters::measurements(const MeasurementSelection& selection) {
    checkNotMovedFrom(impl_.get());
    impl_->measurements = selection;
    return *this;
}

ExpandCellsParameters& ExpandCellsParameters::targetLayer(const char* name) {
    checkNotMovedFrom(impl_.get());
    checkNotNull(name, "targetLayer");
    impl_->targetLayer = name;
    return *this;
}

OperationPtr makeExpandCells(const ExpandCellsParameters& parameters) {
    const detail::ExpandCellsValues* p = detail::ExpandCellsParametersAccess::values(parameters);
    if (p == nullptr) {
        fail("parameter 'parameters' was moved from");
    }
    return makeFrom(*p);
}

namespace detail {

OperationFactoryPtr makeExpandCellsFactory() {
    // The default bag names no nucleus binding and no sizes, which the
    // operation refuses; the declarations are those of the defaults with them
    // filled in.
    return std::make_shared<BuiltinFactory>(
        BuiltinDescription{
            "Grows one cell from each nucleus, up to a radius and to the neighbouring cells.",
            {ParameterDescriptor::rasterBinding("nuclei")
                 .required()
                 .description("The nucleus layer, bound as a raster of its anchors; not empty and "
                              "different from limit"),
             ParameterDescriptor::integer("radiusPx")
                 .required()
                 .minimum(1)
                 .maximum(static_cast<double>(kMaximumSizePx))
                 .unit("px")
                 .description("Largest distance a cell grows from its nucleus"),
             ParameterDescriptor::integer("maximumNucleusSizePx")
                 .required()
                 .minimum(1)
                 .maximum(static_cast<double>(kMaximumSizePx))
                 .unit("px")
                 .description("Largest width and height of a nucleus that grows a cell"),
             ParameterDescriptor::rasterBinding("limit")
                 .defaultText("")
                 .description("The mask, bound as a raster, that growth may not leave: no cell grows where it is 0 or "
                              "NaN; must not equal nuclei; empty: no limit"),
             ParameterDescriptor::enumeration("growth", kGrowthSpellings, 2)
                 .defaultText("Distance")
                 .description("Which nucleus a pixel within radiusPx goes to: Distance, the nearest in a straight "
                              "line; Propagation, the one with the cheapest path over the first plane, the "
                              "cytoplasm image, where a step costs more across an intensity change "
                              "(intensityWeight), a path costs at most radiusPx and goes around what limit blocks. "
                              "A step out of a nucleus costs its length, whatever the nucleus's intensity"),
             ParameterDescriptor::real("intensityWeight")
                 .minimum(0)
                 .description("What an intensity change costs a path against distance, in pixels per unit of the "
                              "first plane: a change of 1/w costs as much as one pixel step; given only with growth "
                              "Propagation; absent: 0, path length alone. It sets the border between neighbouring "
                              "cells, which follows a dim gap at about radiusPx / (2 * contrast), contrast being "
                              "cytoplasm minus gap; stopping at the cytoplasm's edge is the job of limit. A very "
                              "large weight keeps a cell close to its nucleus where the plane varies"),
             ParameterDescriptor::real("intensityCeiling")
                 .description("Propagation only; for the cost, samples above it count as the ceiling, so stain denser "
                              "than the ceiling never charges a step; on a plane where more stain is a higher value, "
                              "set it at the cytoplasm's typical value; absent: no ceiling"),
             ParameterDescriptor::integer("membraneWidthPx")
                 .minimum(1)
                 .maximum(static_cast<double>(kMaximumMembraneWidthPx))
                 .unit("px")
                 .description("Width of the membrane band inside the cell's boundary; absent: no membrane "
                              "compartment, cytoplasm is everything outside the nucleus"),
             // No declared default: given alone, even 0 is refused.
             ParameterDescriptor::integer("membranePlane")
                 .minimum(0)
                 .maximum(static_cast<double>(kMaximumPlanes - 1))
                 .description("The input plane membrane.completeness reads; given only with membraneWidthPx; "
                              "absent: 0"),
             ParameterDescriptor::real("membraneThreshold")
                 .description("With membraneWidthPx: a 10-degree sector of the band is stained when its mean of "
                              "membranePlane is at or above this; membrane.completeness is the stained share of the "
                              "sectors holding samples other than NaN; absent: no completeness"),
             ParameterDescriptor::boolean("containsEdges")
                 .defaultBool(true)
                 .description("Whether each cell is linked to its nucleus as the parent"),
             measurementsParameter(formatMeasurementSelection(MeasurementSelection::standard()).c_str()),
             targetLayerParameter()}},
        &expandCellsFromParameters,
        makeExpandCells(ExpandCellsParameters().nuclei("nuclei").radiusPx(1).maximumNucleusSizePx(1)),
        "Analytic: every pixel within radiusPx of a nucleus's pixels belongs to the nearest one, ties to the "
        "smaller column then row, pixel for pixel as a brute-force nearest-seed assignment; a limit raster at 0 "
        "stops growth and the piece cut off from the nucleus is dropped; an oversize nucleus grows no cell, is "
        "counted once and blocks its neighbours. With growth Propagation: the nucleus with the cheapest path, ties "
        "to the smaller anchor, equal to a brute-force relaxation",
        "O(n) in the pixels of the halo'd tile for the distance transform, labelling and the passes over it, plus "
        "O(v) in the vertices of the traced rings; O(n log n) for growth Propagation in place of the transform; "
        "with membraneWidthPx W, O(W^2) per cell pixel for the band test");
}

} // namespace detail

} // namespace slideio::processor
