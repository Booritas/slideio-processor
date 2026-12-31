// Requirements: UR-SEG-3, UR-SEG-4, UR-SEG-5, UR-IMG-2, UR-SEG-11, UR-SEG-12, UR-SEG-13
#include "detail/region_emit.hpp"

#include "detail/sample_codec.hpp"

#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/pipeline/standard_measurements.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace slideio::processor::detail {

namespace {

void addSample(IntensityPartial& partial, double v) {
    if (std::isnan(v)) {
        return;
    }
    partial.minimum = partial.count == 0 ? v : std::min(partial.minimum, v);
    partial.maximum = partial.count == 0 ? v : std::max(partial.maximum, v);
    ++partial.count;
    partial.sum += v;
    partial.sumOfSquares += v * v;
}

} // namespace

BlockView measuredPlanes(const OperationContext& context, int32_t first, const char* operation) {
    const BlockView& input = context.input();
    const BlockView& source = context.sourceInput();
    if (first >= input.planeCount()) {
        return BlockView();
    }
    if (source.width() != input.width() || source.height() != input.height()) {
        throw InternalError((std::string(operation) + ": the scene's samples do not cover the input").c_str());
    }
    std::vector<BlockPlane> planes;
    for (int32_t plane = std::max<int32_t>(first, 0); plane < input.planeCount(); ++plane) {
        const int32_t channel = input.planeSourceChannel(plane);
        // Several planes can carry one channel (an earlier Joint operation that
        // writes more planes than it reads); the channel is measured once.
        if (std::any_of(planes.begin(), planes.end(),
                        [channel](const BlockPlane& p) { return p.sourceChannel == channel; })) {
            continue;
        }
        int32_t found = 0;
        while (found < source.planeCount() && source.planeSourceChannel(found) != channel) {
            ++found;
        }
        if (found == source.planeCount()) {
            throw InternalError(
                (std::string(operation) + ": the scene's samples hold no plane of a measured channel").c_str());
        }
        planes.push_back(BlockPlane{source.planeData(found), source.planeType(found),
                                    source.planeRowStrideBytes(found), channel});
    }
    return BlockView(source.width(), source.height(), source.slideRect(), source.level(), planes.data(),
                     static_cast<int32_t>(planes.size()));
}

namespace {

// The body of emitRegions() and emitWholeRegions(): @p labels covers @p area at
// the level; only regions r with chosen[r] set are measured and emitted (every
// region when @p chosen is null); with @p whole, none goes to the seam merger.
// Each plane of @p planeMeanInput, when not null, adds a partial per region after
// the intensity ones. Region r is tagged with provenanceLists[r] when
// @p provenanceLists is not null. @p decorate, when not null, sees each
// finished object record just before it is emitted.
void emitFrom(OperationContext& context, const int32_t* labels, int64_t stride, const Rect64& area,
              const TracedRegions& traced, const uint8_t* chosen, bool whole, const BlockView& input,
              int32_t firstIntensityPlane, const int64_t* joinKeys, const BlockView* planeMeanInput,
              const std::vector<int64_t>* provenanceLists,
              const std::function<void(int32_t, ObjectRecord&)>* decorate,
              double integratedLevelScale) {
    const std::vector<TracedRegion>& regions = traced.regions;
    if (regions.empty()) {
        return;
    }
    const Rect64 halo = context.haloRectAtLevel();
    const int64_t offsetX = area.x - halo.x;
    const int64_t offsetY = area.y - halo.y;
    const auto isChosen = [chosen](size_t region) { return chosen == nullptr || chosen[region] != 0; };
    const int32_t first = std::max<int32_t>(firstIntensityPlane, 0);
    const int32_t intensityPlanes = std::max<int32_t>(input.planeCount() - first, 0);
    const int32_t meanPlanes = planeMeanInput != nullptr ? planeMeanInput->planeCount() : 0;
    const int32_t planes = intensityPlanes + meanPlanes;

    // partials[region * planes + plane]: the intensity planes in the order of
    // the input's planes, then the plane-mean planes.
    std::vector<IntensityPartial> partials(regions.size() * static_cast<size_t>(planes));
    for (size_t r = 0; r < regions.size(); ++r) {
        for (int32_t p = 0; p < intensityPlanes; ++p) {
            partials[r * static_cast<size_t>(planes) + static_cast<size_t>(p)] =
                IntensityPartial{0, 0.0, 0.0, 0.0, 0.0, input.planeSourceChannel(first + p)};
        }
        for (int32_t p = 0; p < meanPlanes; ++p) {
            partials[r * static_cast<size_t>(planes) + static_cast<size_t>(intensityPlanes + p)] =
                IntensityPartial{0, 0.0, 0.0, 0.0, 0.0, -(p + 1)};
        }
    }
    // Plane @p plane of @p view at (x, y) of the area, as a double.
    const auto sampleOf = [offsetX, offsetY](const BlockView& view, int32_t plane, int64_t x, int64_t y) {
        const auto* row = static_cast<const uint8_t*>(view.planeData(plane)) +
                          (y + offsetY) * view.planeRowStrideBytes(plane);
        return sampleAsDouble(readSample(row, x + offsetX, view.planeType(plane)));
    };
    if (planes > 0) {
        const std::vector<int32_t>& regionOfLabel = traced.regionOfLabel;
        for (int64_t y = 0; y < area.height; ++y) {
            const int32_t* row = labels + y * stride;
            for (int64_t x = 0; x < area.width; ++x) {
                const int32_t label = row[x];
                if (label <= 0 || static_cast<size_t>(label) >= regionOfLabel.size()) {
                    continue;
                }
                const int32_t region = regionOfLabel[static_cast<size_t>(label)];
                if (region < 0 || !isChosen(static_cast<size_t>(region))) {
                    continue;
                }
                IntensityPartial* own = &partials[static_cast<size_t>(region) * static_cast<size_t>(planes)];
                for (int32_t p = 0; p < intensityPlanes; ++p) {
                    addSample(own[p], sampleOf(input, first + p, x, y));
                }
                for (int32_t p = 0; p < meanPlanes; ++p) {
                    addSample(own[intensityPlanes + p], sampleOf(*planeMeanInput, p, x, y));
                }
            }
        }
    }

    // One buffer, as long as the longest ring emitted, maps every ring in turn.
    int32_t longest = 0;
    for (const TracedRing& ring : traced.rings) {
        if (isChosen(static_cast<size_t>(ring.region))) {
            longest = std::max(longest, ring.count);
        }
    }
    std::vector<Point64> mapped(static_cast<size_t>(longest));
    ObjectSink* sink = context.objectSink();
    for (size_t r = 0; r < regions.size(); ++r) {
        const TracedRegion& region = regions[r];
        const IntensityPartial* own = planes > 0 ? &partials[r * static_cast<size_t>(planes)] : nullptr;
        const bool fragment = !whole && region.touchesEdge;
        if (!isChosen(r) || (!fragment && sink == nullptr)) {
            continue;
        }
        ObjectRecord record;
        {
            Polygon polygon;
            for (int32_t k = 0; k < region.ringCount; ++k) {
                const TracedRing& ring = traced.ring(static_cast<int32_t>(r), k);
                const Point64* points = traced.ringPoints(ring);
                for (int32_t i = 0; i < ring.count; ++i) {
                    mapped[static_cast<size_t>(i)] =
                        context.toLevel0(Point64{points[i].x + area.x, points[i].y + area.y});
                }
                polygon.addRing(mapped.data(), ring.count, ring.isHole);
            }
            if (fragment) {
                const int64_t joinKey = joinKeys != nullptr ? joinKeys[r] : 0;
                if (provenanceLists != nullptr) {
                    const std::vector<int64_t>& tags = provenanceLists[r];
                    context.emitSeamFragment(polygon, context.targetLayer(), own, planes, joinKey, tags.data(),
                                             static_cast<int32_t>(tags.size()));
                } else {
                    context.emitSeamFragment(polygon, context.targetLayer(), own, planes, joinKey);
                }
                continue;
            }
            record.setGeometry(polygon);
        }
        record.setLayer(context.targetLayer());
        applyStandardMeasurements(record.geometry(), own, planes, record.measurements(), integratedLevelScale);
        if (decorate != nullptr) {
            (*decorate)(static_cast<int32_t>(r), record);
        }
        if (provenanceLists != nullptr) {
            const std::vector<int64_t>& tags = provenanceLists[r];
            context.emitObject(std::move(record), tags.data(), static_cast<int32_t>(tags.size()));
        } else {
            sink->emitOwned(std::move(record));
        }
    }
}

// One list per region holding provenance[r], empty where that is -1; no lists
// when @p provenance is null.
std::vector<std::vector<int64_t>> listsOf(const int64_t* provenance, size_t regions) {
    std::vector<std::vector<int64_t>> lists(provenance != nullptr ? regions : 0);
    for (size_t r = 0; r < lists.size(); ++r) {
        if (provenance[r] != -1) {
            lists[r].push_back(provenance[r]);
        }
    }
    return lists;
}

} // namespace

void emitRegions(OperationContext& context, const int32_t* labels, int64_t stride, const TracedRegions& traced,
                 const BlockView& input, int32_t firstIntensityPlane, const int64_t* joinKeys,
                 const BlockView* planeMeanInput, const int64_t* provenance,
                 const std::function<void(int32_t region, ObjectRecord& record)>* decorate,
                 double integratedLevelScale) {
    const std::vector<std::vector<int64_t>> lists = listsOf(provenance, traced.regions.size());
    emitRegions(context, labels, stride, traced, input, firstIntensityPlane, joinKeys, planeMeanInput,
                provenance != nullptr ? lists.data() : nullptr, decorate, integratedLevelScale);
}

void emitRegions(OperationContext& context, const int32_t* labels, int64_t stride, const TracedRegions& traced,
                 const BlockView& input, int32_t firstIntensityPlane, const int64_t* joinKeys,
                 const BlockView* planeMeanInput, const std::vector<int64_t>* provenanceLists,
                 const std::function<void(int32_t region, ObjectRecord& record)>* decorate,
                 double integratedLevelScale) {
    emitFrom(context, labels, stride, context.tileRectAtLevel(), traced, nullptr, false, input, firstIntensityPlane,
             joinKeys, planeMeanInput, provenanceLists, decorate, integratedLevelScale);
}

void emitRegions(OperationContext& context, const int32_t* labels, int64_t stride, const TracedRegions& traced,
                 const BlockView& input, int32_t firstIntensityPlane, const int64_t* joinKeys,
                 const BlockView* planeMeanInput, std::nullptr_t,
                 const std::function<void(int32_t region, ObjectRecord& record)>* decorate,
                 double integratedLevelScale) {
    emitFrom(context, labels, stride, context.tileRectAtLevel(), traced, nullptr, false, input, firstIntensityPlane,
             joinKeys, planeMeanInput, nullptr, decorate, integratedLevelScale);
}

void emitWholeRegions(OperationContext& context, const int32_t* labels, int64_t stride, const Rect64& area,
                      const TracedRegions& traced, const uint8_t* chosen, const BlockView& input,
                      int32_t firstIntensityPlane, const int64_t* provenance,
                      const std::function<void(int32_t region, ObjectRecord& record)>* decorate,
                      double integratedLevelScale) {
    const std::vector<std::vector<int64_t>> lists = listsOf(provenance, traced.regions.size());
    emitWholeRegions(context, labels, stride, area, traced, chosen, input, firstIntensityPlane,
                     provenance != nullptr ? lists.data() : nullptr, decorate, integratedLevelScale);
}

void emitWholeRegions(OperationContext& context, const int32_t* labels, int64_t stride, const Rect64& area,
                      const TracedRegions& traced, const uint8_t* chosen, const BlockView& input,
                      int32_t firstIntensityPlane, const std::vector<int64_t>* provenanceLists,
                      const std::function<void(int32_t region, ObjectRecord& record)>* decorate,
                      double integratedLevelScale) {
    emitFrom(context, labels, stride, area, traced, chosen, true, input, firstIntensityPlane, nullptr, nullptr,
             provenanceLists, decorate, integratedLevelScale);
}

} // namespace slideio::processor::detail
