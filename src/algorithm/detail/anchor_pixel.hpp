// Requirements: UR-SEG-11, UR-SEG-12
#pragma once

#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/pipeline/operation.hpp>

#include <cmath>
#include <cstdint>

namespace slideio::processor::detail {

/// The level ordinate of a level-0 ordinate @p level0 under @p context's
/// mapping: the largest L with toLevel0(L) <= level0. A division seeds it;
/// OperationContext::toLevel0(), the library's one mapping, decides it, so it
/// is the inverse the run's tile filter and RasterMask::testLevel0() compute
/// (the engine's levelOrdinateAtOrBelow(), in a detail header this module
/// cannot include). The guard below is this function's own: a seed at or
/// beyond +-2^62 is refused (false, @p out unchanged) so that the cast to
/// int64 stays defined, which is where that inverse draws its line too;
/// toLevel0() itself refuses nothing. A packed anchor's ordinates, below
/// 2^31, reach the guard only at a scale below 2^-31.
inline bool levelOrdinateOf(int64_t level0, const OperationContext& context, int64_t& out) noexcept {
    const auto mapped = [&context](int64_t level) { return context.toLevel0(Point64{level, 0}).x; };
    const double estimate = std::floor((static_cast<double>(level0) + 0.5) / context.levelScale());
    if (!(std::fabs(estimate) < 4611686018427387904.0)) { // 2^62
        return false;
    }
    auto level = static_cast<int64_t>(estimate);
    while (mapped(level) > level0) {
        --level;
    }
    while (mapped(level + 1) <= level0) {
        ++level;
    }
    out = level;
    return true;
}

/// The analysis-level pixel holding a packed level-0 anchor, (y << 31) | x:
/// levelOrdinateOf() of each coordinate. It is the pixel the run's tile filter
/// and mask judge the anchor by, and the first pixel of the object whose
/// corner the anchor is. Dividing by the scale and rounding down would be one
/// pixel short wherever llround rounds down. False (@p out unchanged) where
/// levelOrdinateOf() is.
inline bool anchorLevelPixel(int64_t anchor, const OperationContext& context, Point64& out) noexcept {
    Point64 pixel{0, 0};
    if (!levelOrdinateOf(anchor & ((int64_t(1) << 31) - 1), context, pixel.x) ||
        !levelOrdinateOf(anchor >> 31, context, pixel.y)) {
        return false;
    }
    out = pixel;
    return true;
}

} // namespace slideio::processor::detail
