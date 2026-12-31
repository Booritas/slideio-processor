// Requirements: UR-SEG-4, UR-SEG-5
#pragma once

#include <slideio/processor/core/geometry.hpp>

#include <cstdint>
#include <vector>

namespace slideio::processor::detail {

/// Fills @p points with a ring's vertices, reusing its storage from ring to ring.
void readRing(const Polygon& polygon, int32_t ring, std::vector<Point64>& points);

/// The area-weighted centroid, not rounded, outer rings positive and holes negative
/// whatever their orientation; the mean of ring 0's vertices when the area is 0, as
/// Polygon::centroid() does, and (0, 0) for an empty polygon.
void centroidOf(const Polygon& polygon, double& cx, double& cy);

} // namespace slideio::processor::detail
