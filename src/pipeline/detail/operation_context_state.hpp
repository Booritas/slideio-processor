// Requirements: UR-EXT-1, UR-EXT-3, UR-EXT-4, UR-SEG-11
#pragma once

#include <pipeline/detail/provenance_tags.hpp>

#include <slideio/processor/pipeline/operation.hpp>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace slideio::processor::detail {

class RestrictionFilter;

/// The seam merger's entry point: a fragment, its layer, its intensity partials
/// (`count` of them, null when none), its join key (fragments join only with
/// fragments of an equal key), the index of the tile that emitted it, its
/// provenance tags (the packed anchors of the objects it derives from)
/// and whether its producer admits at the tag (OperationContextState::admitAtTag),
/// so the merged object is admitted at the tag's anchor rather than its own.
using SeamFragmentCallback =
    std::function<void(const Polygon&, LayerId, const IntensityPartial*, int32_t count, int64_t joinKey,
                       int64_t tileIndex, const ProvenanceTags& tags, bool admitAtTag)>;

/// Everything an OperationContext reports, as plain members. Every
/// pointer is borrowed from the run and must outlive the context built from it.
/// A null pointer reads as the documented fallback: a null view, a null sink,
/// ChannelSelection::all(), a never-cancelled token, no mask.
struct OperationContextState {
    const BlockView* input = nullptr;
    /// The scene's samples over the same rect as `input`, every selected channel;
    /// null reads as `input`.
    const BlockView* sourceInput = nullptr;
    BlockView* output = nullptr;
    ObjectSink* objectSink = nullptr;
    EdgeSink* edgeSink = nullptr;
    AnnotationSink* annotationSink = nullptr;
    std::vector<std::pair<std::string, const BlockView*>> auxiliaries;
    /// The layers the auxiliaries were bound with, by name (RunPlan::auxiliaryLayers);
    /// null reads as none.
    const std::vector<std::pair<std::string, LayerId>>* auxiliaryLayers = nullptr;
    LayerId targetLayer;
    int32_t level = 0;
    Rect64 tileRectAtLevel{0, 0, 0, 0}, haloRectAtLevel{0, 0, 0, 0}, tileRect{0, 0, 0, 0},
        haloRect{0, 0, 0, 0};
    /// The whole analysis level; empty when unknown (a context built outside a run).
    Rect64 levelRectAtLevel{0, 0, 0, 0};
    double levelScale = 1.0;
    /// The scene's level-0 pixel size in micrometres; 0 when unknown.
    double pixelSizeMicrons = 0.0;
    const ChannelSelection* channels = nullptr;
    const CancellationToken* cancellation = nullptr;
    const RasterMask* mask = nullptr;
    /// The run's restriction, for the exact ROI test of OperationContext::admitsAnchor();
    /// null reads as no ROI (an unrestricted run, or a context built outside one).
    const RestrictionFilter* restriction = nullptr;
    /// Whether the operation's tags bind its objects for admission
    /// (RunPlan::admitAtTag for it); handed to seamFragment with each fragment.
    bool admitAtTag = false;
    /// The index in the run's grid of the tile being evaluated; handed to seamFragment.
    int64_t tileIndex = -1;
    /// The seam merger's entry point; empty when the run has none.
    SeamFragmentCallback seamFragment;
    /// The run's total of objects operations dropped as truncated, one per dropped tile
    /// view; null in an accumulation pass, where countTruncatedObjects() validates and
    /// drops. A lazy read points it at a total of its own, which it discards.
    std::atomic<int64_t>* truncatedCounter = nullptr;
    /// The run's total of level pixels operations cleared as unreachable, one per tile pixel;
    /// null in an accumulation pass, where countDroppedPixels() validates and drops. A lazy
    /// read points it at a total of its own, which it discards.
    std::atomic<int64_t>* droppedCounter = nullptr;
    /// The run's totals of raw objects a refinement removed, selected objects it left
    /// whole and raw objects it found oversize, one per object, and of raw objects that
    /// disappeared into merged groups, counted by the tile that owns the object or the
    /// group; null in an accumulation pass, where the count calls validate and drop. A
    /// lazy read points them at totals of its own, which it discards.
    std::atomic<int64_t>* removedCounter = nullptr;
    std::atomic<int64_t>* keptWholeCounter = nullptr;
    std::atomic<int64_t>* oversizeCounter = nullptr;
    std::atomic<int64_t>* mergedCounter = nullptr;
};

/// Builds the context the framework hands to Operation::apply().
std::unique_ptr<OperationContext> makeOperationContext(OperationContextState state);

/// The one way into OperationContext's private constructor and state.
struct OperationContextAccess {
    static std::unique_ptr<OperationContext> make(OperationContextState state);
};

} // namespace slideio::processor::detail

namespace slideio::processor {

class OperationContext::Impl {
public:
    detail::OperationContextState state;
};

} // namespace slideio::processor
