// Requirements: UR-EXT-3, UR-IMG-5, UR-ALG-3, UR-SEG-11
#pragma once

#include <pipeline/detail/operation_context_state.hpp>
#include <pipeline/detail/plane_buffers.hpp>

#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/pipeline/operation.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace slideio::processor::detail {

// What evaluating one step of an operation chain over a block takes, shared by
// the tile evaluator and BlockChain: the rects, the buffers between steps and
// the contexts one operation is called through.

/// `r` grown by `h` on each side.
Rect64 growByHalo(const Rect64& r, const Halo& h);

/// Plane `plane` of `view` as a view of its own: same memory, stride and source
/// channel.
BlockView singlePlane(const BlockView& view, int32_t plane);

/// The part of `buffers`, which cover `bufferRect`, lying over `rect` (inside it), as a
/// view of its own: same memory, offset and stride, and the edge-mapped slideRect of `rect`.
BlockView subView(PlaneBuffers& buffers, const Rect64& bufferRect, const Rect64& rect, int32_t level,
                  double levelScale);

/// Zeroes every sample of `buffers`, which cover `rect`, lying outside `extent`, so
/// a later operation reads beyond the level exactly as it reads the source there.
void zeroOutside(PlaneBuffers& buffers, const Rect64& rect, const Rect64& extent);

/// The scene channel each output plane of an operation reports: a PerChannel
/// plane keeps its input plane's; plane j of a Joint output reports input plane j's,
/// or the last input plane's when there are fewer.
std::vector<int32_t> outputChannels(const PlaneBuffers& input, size_t outputCount);

/// Calls `call` with the contexts an operation of `arity` is applied through on
/// one step: a PerChannel operation gets one context per plane of `input`, each
/// holding that plane alone as its input and the same plane of `*output` as its
/// output; a Joint operation gets one context holding `input` and `*output`
/// whole. Every context is `state` with its input and output so set. A null
/// `output` (an accumulating call, which writes nothing) gives each context a
/// null output. The views are borrowed for the calls only.
void applyStep(ChannelArity arity, OperationContextState state, const BlockView& input, BlockView* output,
               const std::function<void(OperationContext&)>& call);

} // namespace slideio::processor::detail
