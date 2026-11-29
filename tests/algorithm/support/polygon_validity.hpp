// Requirements: UR-SEG-4
#pragma once

#include <slideio/processor/core/geometry.hpp>

#include <string>

namespace slideio::processor::testsupport {

/// Brute-force O(n^2) validity check, independent of the simplifier: every ring
/// has at least 3 vertices and a positive area and is simple, rings meet only
/// at points, and every hole lies inside an outer ring. Contacts of a vertex
/// with a vertex or with an edge are allowed; a proper crossing or a shared
/// segment of positive length is not. On failure @p why (when not null) says
/// what was found.
bool polygonIsValid(const Polygon& polygon, std::string* why);

/// The largest distance from an input vertex the output dropped to the output
/// segment that replaced it, ring by ring. Needs the output to be a subset of
/// the input in the input's cyclic order, with the same ring count; returns
/// +infinity when it is not. Where a coordinate repeats in a ring, an output
/// vertex can be matched to more than one input position; the result is the
/// smallest deviation over every matching in cyclic order.
double maxDeviation(const Polygon& input, const Polygon& output);

} // namespace slideio::processor::testsupport
