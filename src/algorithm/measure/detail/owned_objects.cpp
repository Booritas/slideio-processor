// Requirements: UR-SEG-14, UR-SEG-21
#include "owned_objects.hpp"

#include <slideio/processor/core/data_type.hpp>
#include <slideio/processor/core/error.hpp>

#include <cstring>

namespace slideio::processor::detail::owned {

namespace {

[[noreturn]] void fail(const char* operationName, const std::string& problem) {
    throw InvalidArgumentError((std::string(operationName) + ": " + problem).c_str());
}

[[noreturn]] void internal(const char* operationName, const std::string& problem) {
    throw InternalError((std::string(operationName) + ": " + problem).c_str());
}

} // namespace

const uint8_t* rowOf(const BlockView& view, int32_t plane, int64_t y) {
    return static_cast<const uint8_t*>(view.planeData(plane)) + y * view.planeRowStrideBytes(plane);
}

const BlockView& boundObjects(const OperationContext& context, const std::string& binding,
                              const char* operationName) {
    const BlockView* raster = context.auxiliary(binding.c_str());
    if (raster == nullptr) {
        fail(operationName, "parameter 'objects': no raster is bound under '" + binding + "'");
    }
    if (raster->planeCount() != 1 || raster->planeType(0) != DataType::Int64) {
        fail(operationName, "parameter 'objects': the raster bound under '" + binding + "' is not one Int64 plane");
    }
    const Rect64 halo = context.haloRectAtLevel();
    if (raster->width() != halo.width || raster->height() != halo.height) {
        internal(operationName, "the raster bound under '" + binding + "' does not cover the halo rect");
    }
    return *raster;
}

void passThrough(const BlockView& in, BlockView& out, const Rect64& tile, const Rect64& halo,
                 const char* operationName) {
    if (out.planeCount() != in.planeCount() || out.width() != tile.width || out.height() != tile.height) {
        internal(operationName, "the output does not match the input's planes over the tile");
    }
    for (int32_t p = 0; p < in.planeCount(); ++p) {
        if (out.planeType(p) != in.planeType(p)) {
            internal(operationName, "output plane " + std::to_string(p) + " is not of the input's type");
        }
        const int64_t size = dataTypeSizeBytes(in.planeType(p));
        auto* to = static_cast<uint8_t*>(out.planeData(p));
        for (int64_t y = 0; y < tile.height; ++y) {
            std::memcpy(to + y * out.planeRowStrideBytes(p),
                        rowOf(in, p, y + tile.y - halo.y) + (tile.x - halo.x) * size,
                        static_cast<size_t>(tile.width * size));
        }
    }
}

int64_t anchorAt(const uint8_t* row, int64_t x) {
    int64_t anchor = 0;
    std::memcpy(&anchor, row + x * static_cast<int64_t>(sizeof anchor), sizeof anchor);
    return anchor;
}

Visible visiblePixels(const OperationContext& context, const Rect64& viewRect, const Rect64& walkRect) {
    const Rect64 level = context.levelRectAtLevel();
    const bool known = !level.isEmpty();
    const Rect64 walked = walkRect.intersected(viewRect);
    const Rect64 inside = known ? walked.intersected(level) : walked;
    Visible visible{};
    if (!inside.isEmpty()) {
        visible.pixels = inside;
    }
    visible.leftInside = !known || walkRect.x > level.x;
    visible.topInside = !known || walkRect.y > level.y;
    visible.rightInside = !known || walkRect.right() < level.right();
    visible.bottomInside = !known || walkRect.bottom() < level.bottom();
    return visible;
}

ObjectId objectOf(LayerId layer, int64_t packedAnchor) {
    return ObjectId::fromAnchor(layer, Point64{packedAnchor & ((int64_t(1) << 31) - 1), packedAnchor >> 31});
}

std::string namePrefix(std::string prefix) {
    if (!prefix.empty() && prefix.back() == '.') {
        prefix.pop_back();
    }
    return prefix.empty() ? prefix : prefix + ".";
}

} // namespace slideio::processor::detail::owned
