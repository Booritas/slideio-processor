// Requirements: UR-SEG-11, UR-SEG-12
#pragma once

#include <slideio/processor/core/geometry.hpp>

#include <cmath>
#include <cstdint>

namespace slideio::processor::detail {

/// The analysis-level pixel holding a packed level-0 anchor, (y << 31) | x, at
/// @p levelScale level-0 pixels per level pixel: each coordinate divided by
/// the scale and rounded down. The tile whose rect holds this pixel owns or
/// counts the object the anchor names.
inline Point64 anchorLevelPixel(int64_t anchor, double levelScale) {
    const int64_t x = anchor & ((int64_t(1) << 31) - 1);
    const int64_t y = anchor >> 31;
    return Point64{static_cast<int64_t>(std::floor(static_cast<double>(x) / levelScale)),
                   static_cast<int64_t>(std::floor(static_cast<double>(y) / levelScale))};
}

} // namespace slideio::processor::detail
