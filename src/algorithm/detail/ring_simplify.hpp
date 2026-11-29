// Requirements: UR-SEG-4, UR-SEG-10
#pragma once

#include <slideio/processor/core/geometry.hpp>

namespace slideio::processor::detail {

/// Simplifies every ring of a valid @p polygon with Douglas-Peucker, made
/// topology-preserving. Guarantees:
///
/// - Subset: every output vertex is an input vertex of the same ring, in the
///   same cyclic order, so vertices stay on the integer lattice.
/// - Error bound: every dropped vertex lies within @p toleranceLevel0Px
///   (Euclidean, level-0 pixels) of the output segment that replaced it.
/// - Fixed vertices: each ring's topmost-then-leftmost vertex is kept, so
///   Polygon::anchor() is unchanged; so, until the normalising pass, is every
///   contact point: a vertex whose coordinate occurs more than once in the
///   polygon, or a vertex lying inside an edge of the polygon other than its
///   own two (a point where a ring touches itself or another ring). The input
///   edge holding such a vertex is kept too, so the contact stays.
/// - Each ring keeps at least one vertex that is not a contact point, when it
///   has one (the one farthest from its starting vertex, ties to the earlier
///   one, when no fixed vertex is). Its position against the other rings then
///   pins the ring's containment, which the tests at contact points alone
///   would not.
/// - Validity: no ring crosses itself or another, and no two share a segment;
///   rings meet only at the input's contact points (vertex to vertex, or,
///   after the normalising pass, a vertex on an edge); each hole stays inside
///   the region it was inside.
/// - No collapse: a ring that cannot keep a triangle of positive area with the
///   input ring's orientation is kept as traced.
/// - Normalised form: the output passes ringsAreNormalised (fragment_merge):
///   a turn at every vertex, each ring starting at its topmost-then-leftmost
///   vertex, outer rings first in their order, then the holes by first vertex
///   (y, then x). The pass that removes kept vertices without a turn can
///   remove a contact vertex from one passage; it stays a vertex of the other.
/// - Determinism: the result depends on the polygon and the tolerance only.
///   Ties between equally distant vertices go to the earlier one in ring order
///   from the fixed starting vertex.
///
/// How: a plain pass runs Douglas-Peucker between consecutive fixed vertices (a
/// ring with a single fixed vertex is first split at the vertex farthest from
/// it), measuring distances in double to the segment, not the infinite line.
/// A refinement then checks every kept segment against the kept segments and
/// vertices near it, found through a uniform grid; a segment replacing input
/// vertices that crosses another, shares a stretch with one, passes through a
/// kept vertex, crosses another strand at a contact point, or sweeps over a
/// kept vertex is split at its farthest vertex and both halves are simplified
/// again. Each split keeps one more input vertex, so it ends, at worst with the
/// ring as traced. The work is iterative, with explicit stacks and queues:
/// rings reach hundreds of thousands of vertices and polygons thousands of
/// holes.
///
/// @param polygon The polygon, in level-0 coordinates non-negative and below 2^31, valid as
/// above (as a traced or merged object is).
/// @param toleranceLevel0Px The error bound; at most 0 returns @p polygon
/// unchanged, not normalised.
/// @throws InvalidArgumentError When @p toleranceLevel0Px is NaN or infinite,
/// when a coordinate of @p polygon is negative or at least 2^31, or when a ring of @p polygon has fewer than 3 vertices with a turn (not a
/// valid polygon).
/// @throws std::bad_alloc When memory is exhausted.
Polygon simplifyPolygon(const Polygon& polygon, double toleranceLevel0Px);

} // namespace slideio::processor::detail
