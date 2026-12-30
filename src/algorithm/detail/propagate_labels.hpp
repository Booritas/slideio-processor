// Requirements: UR-SEG-16
#pragma once

#include <cstdint>

namespace slideio::processor::detail {

/// Labels every pixel of a width x height raster with the seed anchor it is cheapest
/// to reach over `plane`, when that costs at most `maximum`; else -1. Steps join
/// 8-neighbours; a step of length d (1 or sqrt 2) from p to q costs
/// sqrt(d^2 + (weight (plane[q] - plane[p]))^2), so never less than d, and a path
/// costs the sum of its steps. Where either sample is not finite, or `weight` is 0,
/// the step costs d. A step out of a seed pixel costs d: the seed's own sample is not
/// compared.
/// In the cost a sample above `ceiling` counts as `ceiling`, so a change between two
/// samples at or above it costs nothing; infinity leaves every sample as it is.
/// A seed pixel is one whose `seeds` entry, its anchor, is not -1; it costs 0 and
/// keeps its anchor. Of equally cheap anchors the smaller wins.
/// A pixel is never labelled nor stepped through when `blocked` is not 0 there or its
/// sample, whatever `ceiling`, is not finite; neither blocks a seed pixel.
/// `weight` is finite and at least 0; `ceiling` is finite or plus infinity; `maximum`
/// is finite and above 0. All rasters are dense row-major, and `labels` overlaps no
/// input.
/// @p operationName, the caller's, prefixes the errors raised, so a run names the
/// operation that hit them.
void propagateLabels(const char* operationName, const int64_t* seeds, const uint8_t* blocked,
                     const double* plane, int64_t width, int64_t height, double weight, double ceiling,
                     double maximum, int64_t* labels);

} // namespace slideio::processor::detail
