// Requirements: UR-SEG-18, UR-SEG-11
#pragma once

#include <slideio/processor/core/geometry.hpp>

#include "detail/refine_merge.hpp"

#include <cstdint>
#include <functional>
#include <limits>
#include <vector>

namespace slideio::processor::detail {

// The grouping step of segment.refine_objects (design
// 2026-12-31-object-merging §5.3): which raw objects of one tile's context each
// merging action makes one, and the pixels between them. Coordinates are pixels
// of the context, the "map" of refine_merge.hpp.

/// A raw object of a tile's context: every context pixel inside the level
/// holding its anchor. Objects are kept in increasing anchor order.
struct RawObject {
    int64_t anchor = -1;
    int32_t minX = std::numeric_limits<int32_t>::max();
    int32_t minY = std::numeric_limits<int32_t>::max();
    int32_t maxX = -1;
    int32_t maxY = -1;
    bool onBorder = false; ///< A pixel on a side of the context inside the level.
    bool inTile = false;   ///< A pixel in the tile rect.
};

/// What one action merges.
struct MergeRule {
    int64_t distancePx = -1;        ///< The largest gap between merged objects; -1 merges nothing.
    double minimumFraction = 0.0;   ///< The continuity criterion of a gap; 0 switches it off.
};

/// A group: one raw object, or several an action merges. Its mask is its
/// members' pixels and its bridges; the box and the flags are the mask's.
struct ObjectGroup {
    int32_t first = 0; ///< Its members are count entries of ObjectGrouping::members from here on.
    int32_t count = 0;
    int32_t minX = std::numeric_limits<int32_t>::max();
    int32_t minY = std::numeric_limits<int32_t>::max();
    int32_t maxX = -1;
    int32_t maxY = -1;
    bool onBorder = false; ///< A mask pixel on a side of the context inside the level.
    bool inTile = false;   ///< A mask pixel in the tile rect.
    bool beyond = false;   ///< Grouping it needed pixels of the level outside the context.
};

/// The groups of one context. A group's id is its smallest object index.
struct ObjectGrouping {
    std::vector<ObjectGroup> groups; ///< In increasing id; every object is in exactly one.
    std::vector<int32_t> members;    ///< Object indices group by group, ascending within each.
    std::vector<int32_t> groupOf;    ///< Per object, its group's id.
    /// Per map pixel, the id + 1 of the group whose bridge holds it, 0 for
    /// none; empty when no action merges across a gap.
    std::vector<int32_t> bridge;
};

/// Whether (x, y), a pixel of the map, lies on a side of the map beyond which
/// the level goes on.
bool onMapBorder(const ObjectMap& map, int64_t x, int64_t y);

/// Groups @p objects, those of @p map: two objects of one owning action are
/// related when their gap is at most the action's distance, the path between
/// them is unobstructed and, with a fraction set, continuous in @p plane0
/// (input plane 0 at a map pixel); a group is a connected component of that
/// relation. ownerOf[o] is the index in @p rules of the action owning object
/// o, -1 for none: an object without one, or whose action merges nothing, is a
/// group of its own. @p tile is the tile rect in the map.
///
/// A group holding a pair whose two boxes together exceed @p maximumSize, or
/// with a member on the map's border, is oversize whatever lies between its
/// members, so such a pair's bridge is not marked: the group's box is then its
/// members' (and its other bridges'). The same holds of a group that is
/// `beyond`.
///
/// Memory: per object 50 bytes and at most 8 per pair of related objects, of
/// which there are at most two per map pixel (each has its own pair of adjacent
/// pixels, one nearest to either object), besides the vectors' growth; 4 bytes
/// per map pixel for the bridges; and one call of nearestPair() or markBridge()
/// at a time, the latter on two boxes that together fit @p maximumSize.
ObjectGrouping groupObjects(const ObjectMap& map, const std::vector<RawObject>& objects,
                            const std::vector<int32_t>& ownerOf, const std::vector<MergeRule>& rules,
                            int64_t maximumSize, const Rect64& tile,
                            const std::function<double(int64_t x, int64_t y)>& plane0);

} // namespace slideio::processor::detail
