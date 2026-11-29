// Requirements: UR-SEG-4
#pragma once

#include <slideio/processor/core/geometry.hpp>

namespace slideio::processor::detail {

/// Simplifies every ring of @p polygon with Douglas-Peucker, keeping a subset of
/// its vertices in their cyclic order: each dropped vertex lies within
/// @p toleranceLevel0Px (level-0 pixels) of the segment that replaces it.
///
/// Each ring is rotated to start at its topmost-then-leftmost vertex, which is
/// always kept, so Polygon::anchor() is unchanged. Also kept ("fixed") is every
/// vertex whose coordinate occurs more than once in the whole polygon: a point
/// where a ring touches itself or another ring stays a contact. Douglas-Peucker
/// runs between consecutive fixed vertices; a ring with a single fixed vertex
/// is first split at the vertex farthest from it (ties to the earlier one).
/// Distances are measured in double to the segment, not the infinite line, and
/// ties between equally distant vertices go to the earlier one. The work is
/// iterative, with an explicit stack: rings reach hundreds of thousands of
/// vertices.
///
/// A ring that would end with fewer than 3 vertices, or with no area, is kept
/// as it was. This pass does not check the rings against crossing each other.
///
/// @param polygon The polygon, in level-0 coordinates.
/// @param toleranceLevel0Px The error bound; at most 0 returns @p polygon
/// unchanged.
/// @throws InvalidArgumentError When @p toleranceLevel0Px is NaN or infinite.
/// @throws std::bad_alloc When memory is exhausted.
Polygon simplifyPolygon(const Polygon& polygon, double toleranceLevel0Px);

} // namespace slideio::processor::detail
