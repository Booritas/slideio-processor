// Requirements: UR-SEG-15, UR-SEG-21
#pragma once

#include <cstdint>
#include <functional>
#include <vector>

namespace slideio::processor::detail {

/// Calls @p onMaximum(x, y) for each pixel of @p values, @p height rows of
/// @p width, that comes first in the square window reaching @p distance pixels
/// to each side and whose value is above @p floor. Pixels are ordered by value,
/// descending, then by row and column, so a window has at most one maximum; a
/// NaN never comes first, which is how a caller excludes pixels beyond the
/// level. Only pixels whose whole window lies in the plane are judged, those at
/// least @p distance from each side; the calls come column by column. The plane
/// must have fewer pixels than an int32 counts. @p rowFirst (one entry per
/// pixel) and @p window (one per pixel of the longer side) are scratch, resized
/// here.
void markStrictMaxima(const std::vector<double>& values, int64_t width, int64_t height, int32_t distance,
                      double floor, std::vector<int32_t>& rowFirst, std::vector<int32_t>& window,
                      const std::function<void(int64_t x, int64_t y)>& onMaximum);

} // namespace slideio::processor::detail
