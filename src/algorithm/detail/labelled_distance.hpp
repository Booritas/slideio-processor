// Requirements: UR-SEG-12
#pragma once

#include <cstdint>

namespace slideio::processor::detail {

/// For every pixel of a width x height raster: the exact Euclidean distance (pixel
/// centres) to the nearest seed pixel and that seed's label, when the distance is at
/// most `maximum`; else `maximum` and -1. A seed pixel is one whose `seeds` entry is
/// not -1; its own distance is 0 and its label its entry. Ties go to the seed pixel
/// with the smaller column, then the smaller row. `maximum` is 1 to 4096.
/// Rows of `seeds` are `seedStride` entries apart; outputs are dense row-major.
/// @p operationName, the caller's, prefixes the errors raised, so a run names the
/// operation that hit them.
void labelledDistance(const char* operationName, const int64_t* seeds, int64_t seedStride, int64_t width,
                      int64_t height, int32_t maximum, float* outDistance, int64_t* outLabel);

} // namespace slideio::processor::detail
