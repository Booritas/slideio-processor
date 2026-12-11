// Requirements: UR-EXT-3, UR-IMG-5, UR-ALG-5, UR-EXE-1, UR-STG-3, UR-SEG-3, UR-SEG-11
#pragma once

#include <slideio/processor/core/geometry.hpp>

#include <cstdint>

namespace slideio::processor::detail {

/// A level-0 anchor packed as ObjectId::anchorPacked() packs it: (y << 31) | x.
/// The caller keeps x and y within ObjectId's anchor range.
inline int64_t packAnchor(Point64 anchor) { return (anchor.y << 31) | anchor.x; }

/// The inverse of packAnchor(): the level-0 anchor a packed value names.
inline Point64 unpackAnchor(int64_t packed) {
    constexpr int64_t kXMask = (int64_t{1} << 31) - 1;
    return Point64{packed & kXMask, packed >> 31};
}

} // namespace slideio::processor::detail
