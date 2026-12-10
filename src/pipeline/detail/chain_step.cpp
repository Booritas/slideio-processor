// Requirements: UR-EXT-3, UR-IMG-5, UR-ALG-3, UR-SEG-11
#include <pipeline/detail/chain_step.hpp>

#include <core/detail/level_mapping.hpp>

#include <algorithm>
#include <cstring>
#include <utility>

namespace slideio::processor::detail {

Rect64 growByHalo(const Rect64& r, const Halo& h) {
    return Rect64{r.x - h.left, r.y - h.top, r.width + h.left + h.right, r.height + h.top + h.bottom};
}

BlockView singlePlane(const BlockView& view, int32_t plane) {
    const BlockPlane p{view.planeData(plane), view.planeType(plane), view.planeRowStrideBytes(plane),
                       view.planeSourceChannel(plane)};
    return BlockView(view.width(), view.height(), view.slideRect(), view.level(), &p, 1);
}

BlockView subView(PlaneBuffers& buffers, const Rect64& bufferRect, const Rect64& rect, int32_t level,
                  double levelScale) {
    std::vector<BlockPlane> planes;
    for (int32_t plane = 0; plane < buffers.planeCount(); ++plane) {
        const int64_t size = dataTypeSizeBytes(buffers.planeType(plane));
        const int64_t stride = buffers.rowStrideBytes(plane);
        uint8_t* first = buffers.planeData(plane) + (rect.y - bufferRect.y) * stride + (rect.x - bufferRect.x) * size;
        planes.push_back(BlockPlane{first, buffers.planeType(plane), stride, buffers.sourceChannel(plane)});
    }
    return BlockView(rect.width, rect.height, rectToLevel0(rect, levelScale), level, planes.data(),
                     static_cast<int32_t>(planes.size()));
}

void zeroOutside(PlaneBuffers& buffers, const Rect64& rect, const Rect64& extent) {
    const Rect64 keep = rect.intersected(extent);
    for (int32_t plane = 0; plane < buffers.planeCount(); ++plane) {
        const int64_t size = dataTypeSizeBytes(buffers.planeType(plane));
        const int64_t stride = buffers.rowStrideBytes(plane);
        uint8_t* data = buffers.planeData(plane);
        for (int64_t y = 0; y < rect.height; ++y) {
            uint8_t* row = data + y * stride;
            const int64_t levelY = rect.y + y;
            if (keep.isEmpty() || levelY < keep.y || levelY >= keep.y + keep.height) {
                std::memset(row, 0, static_cast<size_t>(stride));
                continue;
            }
            const int64_t from = keep.x - rect.x;
            const int64_t to = from + keep.width;
            std::memset(row, 0, static_cast<size_t>(from * size));
            std::memset(row + to * size, 0, static_cast<size_t>((rect.width - to) * size));
        }
    }
}

std::vector<int32_t> outputChannels(const PlaneBuffers& input, size_t outputCount) {
    std::vector<int32_t> channels;
    for (size_t j = 0; j < outputCount; ++j) {
        const int32_t from = static_cast<int32_t>(std::min(j, static_cast<size_t>(input.planeCount() - 1)));
        channels.push_back(input.sourceChannel(from));
    }
    return channels;
}

void applyStep(ChannelArity arity, OperationContextState state, const BlockView& input, BlockView* output,
               const std::function<void(OperationContext&)>& call) {
    if (arity == ChannelArity::PerChannel) {
        for (int32_t plane = 0; plane < input.planeCount(); ++plane) {
            const BlockView in = singlePlane(input, plane);
            BlockView out = output == nullptr ? BlockView() : singlePlane(*output, plane);
            OperationContextState planeState = state;
            planeState.input = &in;
            planeState.output = output == nullptr ? nullptr : &out;
            call(*makeOperationContext(std::move(planeState)));
        }
        return;
    }
    BlockView out = output == nullptr ? BlockView() : *output;
    state.input = &input;
    state.output = output == nullptr ? nullptr : &out;
    call(*makeOperationContext(std::move(state)));
}

} // namespace slideio::processor::detail
