// Requirements: UR-SPA-1, UR-SPA-2, UR-STG-14
#pragma once

#include <slideio/processor/core/geometry.hpp>

#include <vector>

namespace slideio::processor::detail {

/// A point of the plane, in the polygons' units.
struct OutlineVertex {
    double x;
    double y;
};

/// The segment from p to q. When the two are equal it stands for the point.
struct OutlineEdge {
    OutlineVertex p;
    OutlineVertex q;
};

/// The edges of every ring of @p polygon, holes included, each ring closed: every vertex is the
/// start of exactly one edge. Empty for an empty polygon.
/// @throws std::bad_alloc When memory is exhausted.
std::vector<OutlineEdge> outlineEdges(const Polygon& polygon);

/// The square of the smallest distance between two segments; 0 when they touch or cross.
double squaredEdgeDistance(const OutlineEdge& a, const OutlineEdge& b);

/// The smallest distance between the outlines of @p a and @p b, in the polygons' units;
/// 0 when they touch, cross or one lies inside the other. Every ring counts, holes
/// included: an object inside another's hole is as far as the hole's edge. The arithmetic
/// is in double without a tolerance, and the result does not depend on the order of the
/// arguments. Infinity when either polygon is empty. The cost is the product of the two
/// vertex counts.
/// @throws std::bad_alloc When memory is exhausted.
double edgeDistance(const Polygon& a, const Polygon& b);

/// The smallest distance between two axis-aligned boxes; 0 when they overlap or touch.
/// For the bounding boxes of two polygons it is a lower bound of their edgeDistance(), up to
/// rounding.
double boxDistance(const Rect64& a, const Rect64& b);

} // namespace slideio::processor::detail
