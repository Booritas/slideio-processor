// Requirements: UR-PIX-7, UR-SEG-11
#pragma once

#include <slideio/processor/core/block_view.hpp>

#include <cstdint>

namespace slideio::processor::detail {

/// The exact Euclidean distance transform behind pixel.distance_transform and
/// pixel.distance_weight. For the tile at (@p originX, @p originY) of size
/// @p width x @p height inside the halo'd input @p in, plane @p plane, writes
/// to @p outPlane, whose rows are @p outStrideBytes apart, one float per tile
/// pixel: 0 for a background pixel (a sample that is 0 or NaN, or beyond the
/// level), otherwise min(the distance in pixels to the centre of the nearest
/// background pixel, @p maximum). The input must reach @p maximum pixels past
/// the tile on every side, or the level edge. The integer squared distance is
/// exact and the result is the same at every tiling. @p maximum is 1 to 4096.
/// Computes in its own memory: see pixel.distance_transform's declaration.
/// @p operationName, the caller's, prefixes the InternalError an invariant
/// failure raises, so a run names the operation that hit it.
void exactDistance(const char* operationName, const BlockView& in, int32_t plane, int32_t maximum,
                   int64_t originX, int64_t originY, int64_t width, int64_t height, unsigned char* outPlane,
                   int64_t outStrideBytes);

/// Whether a sample is foreground: neither 0 nor NaN, as for segment.watershed.
bool isForegroundSample(double value);

} // namespace slideio::processor::detail
