// Requirements: UR-SEG-3, UR-SEG-4, UR-SEG-5, UR-IMG-2, UR-SEG-11, UR-SEG-12, UR-SEG-13, UR-PIX-12
#pragma once

#include "detail/region_trace.hpp"

#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/pipeline/operation.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace slideio::processor::detail {

/// Emits the traced regions of one tile. @p labels is the buffer @p traced was
/// traced from: one int32 label per pixel of context.tileRectAtLevel(), row y
/// at labels + y * stride. Each region's rings are moved to the tile rect and
/// mapped to level 0 through context.toLevel0(); outer rings come first in the
/// polygon.
///
/// Each region is measured over its own pixels in every plane of @p input
/// from @p firstIntensityPlane on (none when that is the plane count or more):
/// one IntensityPartial per plane, its channel the plane's source channel,
/// accumulated in double in row-major order over the tile; NaN samples are
/// skipped, infinite ones counted. @p input covers context.haloRectAtLevel(),
/// as context.input() does. When @p planeMeanInput is not null (PlaneMean is
/// selected), each region also gets one partial per plane i of it, its channel
/// -(i + 1), accumulated the same way; it covers context.haloRectAtLevel() too.
///
/// A region touching the tile's edge goes to context.emitSeamFragment() with
/// its partials, since the rest of it may lie in another tile, and its join
/// key: @p joinKeys[r] for region r of @p traced, or 0 for every region when
/// @p joinKeys is null. The merger joins it only with fragments of an equal
/// key, so a key must name the region identically in every tile. Any other is
/// a finished object on context.targetLayer() with applyStandardMeasurements()
/// over its polygon and partials, emitted to context.objectSink(); when the
/// run supplied no object sink it is not emitted. When @p provenance is not
/// null, region r is tagged with @p provenance[r] (none when that is -1),
/// through context.emitSeamFragment(), or context.emitObject() for a finished
/// object; null leaves every region untagged. When @p decorate is not null, it
/// is called with each finished record and its region index in @p traced just before emission,
/// so the caller can add measurements; a seam fragment has no record, so what
/// it must carry travels in its join key (ObjectFinishContext::joinKey). Throws
/// what OperationContext::toLevel0(), emitSeamFragment() and emitObject() throw.
/// A positive @p integratedLevelScale is passed to applyStandardMeasurements(),
/// which then sets the integrated intensities of the finished objects; the
/// merged ones get theirs from the run (the operation's `measurements`).
///
/// Memory: one IntensityPartial (48 bytes) per region and measured plane (those
/// of @p planeMeanInput included), and one buffer of the longest ring's
/// vertices, both allocated once; then, one region at a time, its polygon and
/// its record. With tags, one list per region of at most one entry is built
/// from @p provenance.
void emitRegions(OperationContext& context, const int32_t* labels, int64_t stride, const TracedRegions& traced,
                 const BlockView& input, int32_t firstIntensityPlane, const int64_t* joinKeys = nullptr,
                 const BlockView* planeMeanInput = nullptr, const int64_t* provenance = nullptr,
                 const std::function<void(int32_t region, ObjectRecord& record)>* decorate = nullptr,
                 double integratedLevelScale = 0.0);

/// As the form above, for regions deriving from several objects: region r is
/// tagged with provenanceLists[r], one list per region of @p traced, in any
/// order; an empty list leaves it untagged, and null leaves every region
/// untagged. UR-SEG-11, UR-SEG-18.
void emitRegions(OperationContext& context, const int32_t* labels, int64_t stride, const TracedRegions& traced,
                 const BlockView& input, int32_t firstIntensityPlane, const int64_t* joinKeys,
                 const BlockView* planeMeanInput, const std::vector<int64_t>* provenanceLists,
                 const std::function<void(int32_t region, ObjectRecord& record)>* decorate = nullptr,
                 double integratedLevelScale = 0.0);

/// As the forms above with a literal nullptr for the tags: every region is
/// untagged. It keeps such a call from being ambiguous between them.
void emitRegions(OperationContext& context, const int32_t* labels, int64_t stride, const TracedRegions& traced,
                 const BlockView& input, int32_t firstIntensityPlane, const int64_t* joinKeys,
                 const BlockView* planeMeanInput, std::nullptr_t provenance,
                 const std::function<void(int32_t region, ObjectRecord& record)>* decorate = nullptr,
                 double integratedLevelScale = 0.0);

/// Emits the regions r of @p traced with chosen[r] non-zero, each whole: a
/// finished object, never a seam fragment, whether or not it touches the
/// buffer's edge. @p labels is the buffer @p traced was traced from, covering
/// @p area at the analysis level (row y at labels + y * stride), so each ring
/// is moved to @p area's origin before context.toLevel0() maps it. @p chosen
/// holds one flag per region of @p traced. Otherwise as emitRegions(): the
/// regions are measured over @p input from @p firstIntensityPlane on, which
/// covers context.haloRectAtLevel() and so must contain @p area; objects go to
/// context.objectSink() on context.targetLayer(), and nowhere when the run
/// supplied no sink. Throws what OperationContext::toLevel0() throws.
///
/// When @p provenance is not null, region r goes out through
/// context.emitObject() tagged with provenance[r]; null leaves every region
/// untagged. When @p decorate is not null, it is called with each finished
/// record and its region index in @p traced just before emission, so the
/// caller can add measurements.
///
/// Memory: as emitRegions(), counting only the chosen regions' rings for the
/// mapping buffer.
void emitWholeRegions(OperationContext& context, const int32_t* labels, int64_t stride, const Rect64& area,
                      const TracedRegions& traced, const uint8_t* chosen, const BlockView& input,
                      int32_t firstIntensityPlane, const int64_t* provenance = nullptr,
                      const std::function<void(int32_t region, ObjectRecord& record)>* decorate = nullptr,
                      double integratedLevelScale = 0.0);

/// As the form above, region r tagged with provenanceLists[r] as the list
/// form of emitRegions() does. UR-SEG-11, UR-SEG-18.
void emitWholeRegions(OperationContext& context, const int32_t* labels, int64_t stride, const Rect64& area,
                      const TracedRegions& traced, const uint8_t* chosen, const BlockView& input,
                      int32_t firstIntensityPlane, const std::vector<int64_t>* provenanceLists,
                      const std::function<void(int32_t region, ObjectRecord& record)>* decorate = nullptr,
                      double integratedLevelScale = 0.0);

/// The scene's samples a segmenter measures for planes @p first onward of
/// context.input(): for each, the first plane of context.sourceInput() with
/// the same source channel, each channel once, so `intensity.<c>.*` measures
/// channel c as read, whatever the earlier operations of the chain did to it,
/// and planes carrying a channel already measured add nothing. All zeros when the
/// chain's first operation reads no scene input (Operation::readsSceneInput()):
/// the run refuses intensity measurement then. Same geometry as
/// context.input(); a null view when there is no plane from @p first on.
/// Throws InternalError naming @p operation when sourceInput() differs from
/// input() in size or holds no plane of one of the channels.
BlockView measuredPlanes(const OperationContext& context, int32_t first, const char* operation);

} // namespace slideio::processor::detail
