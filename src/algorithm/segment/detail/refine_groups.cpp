// Requirements: UR-SEG-18, UR-SEG-11
#include "segment/detail/refine_groups.hpp"

#include <algorithm>
#include <cstddef>
#include <numeric>
#include <utility>

namespace slideio::processor::detail {

namespace {

Rect64 boxOf(const RawObject& object) {
    return Rect64{object.minX, object.minY, static_cast<int64_t>(object.maxX) - object.minX + 1,
                  static_cast<int64_t>(object.maxY) - object.minY + 1};
}

// The part of @p box within Chebyshev distance @p reach of @p other.
Rect64 clipped(const Rect64& box, const Rect64& other, int64_t reach) {
    const int64_t left = std::max(box.x, other.x - reach);
    const int64_t top = std::max(box.y, other.y - reach);
    const int64_t right = std::min(box.right(), other.right() + reach);
    const int64_t bottom = std::min(box.bottom(), other.bottom() + reach);
    return Rect64{left, top, right - left, bottom - top};
}

// The smallest Manhattan distance two pixels of the boxes can have.
int64_t boxDistance(const RawObject& a, const RawObject& b) {
    const int64_t dx = std::max<int64_t>({0, int64_t{a.minX} - b.maxX, int64_t{b.minX} - a.maxX});
    const int64_t dy = std::max<int64_t>({0, int64_t{a.minY} - b.maxY, int64_t{b.minY} - a.maxY});
    return dx + dy;
}

// Whether the group of a and b may have a bridge that matters: neither reaches
// the map's border and the two together fit the size.
bool mayFit(const RawObject& a, const RawObject& b, int64_t maximumSize) {
    return !a.onBorder && !b.onBorder &&
           int64_t{std::max(a.maxX, b.maxX)} - std::min(a.minX, b.minX) + 1 <= maximumSize &&
           int64_t{std::max(a.maxY, b.maxY)} - std::min(a.minY, b.minY) + 1 <= maximumSize;
}

// Groups the objects one action owns.
class GroupBuilder {
public:
    GroupBuilder(const ObjectMap& map, const std::vector<RawObject>& objects, int64_t maximumSize,
                 const std::function<double(int64_t, int64_t)>& plane0, std::vector<uint8_t>& beyond,
                 ObjectGrouping& grouping)
        : map_(map), objects_(objects), maximumSize_(maximumSize), plane0_(plane0), beyond_(beyond),
          grouping_(grouping) {}

    void merge(const std::vector<int32_t>& candidates, const MergeRule& rule) {
        // Top to bottom, so that an object's partners are near it in the list.
        std::vector<int32_t> order = candidates;
        std::sort(order.begin(), order.end(), [this](int32_t a, int32_t b) {
            return at(a).minY != at(b).minY ? at(a).minY < at(b).minY : a < b;
        });
        std::vector<std::pair<int32_t, int32_t>> related;
        for (size_t i = 0; i < order.size(); ++i) {
            const int64_t lastRow = int64_t{at(order[i]).maxY} + rule.distancePx + 1;
            for (size_t j = i + 1; j < order.size() && at(order[j]).minY <= lastRow; ++j) {
                const int32_t x = std::min(order[i], order[j]);
                const int32_t y = std::max(order[i], order[j]);
                if (relate(x, y, rule)) {
                    related.emplace_back(x, y);
                }
            }
        }
        const std::vector<int32_t> groups =
            groupsOf(static_cast<int32_t>(objects_.size()), candidates, related);
        for (const int32_t candidate : candidates) {
            grouping_.groupOf[static_cast<size_t>(candidate)] = groups[static_cast<size_t>(candidate)];
        }
    }

private:
    const RawObject& at(int32_t object) const { return objects_[static_cast<size_t>(object)]; }

    // Whether objects x and y are related. If so, marks their bridge with
    // x + 1, which groupObjects() turns into the group's mark once it is known.
    bool relate(int32_t x, int32_t y, const MergeRule& rule) {
        const RawObject& a = at(x);
        const RawObject& b = at(y);
        const int64_t reach = rule.distancePx + 1; // the Manhattan distance of a pair at the largest gap
        if (boxDistance(a, b) > reach) {
            return false;
        }
        const Rect64 boxA = boxOf(a);
        const Rect64 boxB = boxOf(b);
        const NearestPair nearest =
            nearestPair(map_, x, clipped(boxA, boxB, reach), y, clipped(boxB, boxA, reach));
        if (nearest.gap > rule.distancePx) {
            return false;
        }
        const std::vector<Point64> path = fourConnectedPath(nearest.a, nearest.b);
        const PathVerdict verdict = pathVerdict(map_, path, x, y, rule.distancePx);
        if (verdict == PathVerdict::Beyond) {
            markBeyond(x, y);
        }
        if (verdict != PathVerdict::Open) {
            return false;
        }
        if (rule.minimumFraction > 0.0 && !path.empty() &&
            !pathContinuous(map_, path, x, y, plane0_, rule.minimumFraction)) {
            return false;
        }
        if (nearest.gap > 0 && mayFit(a, b, maximumSize_) &&
            markBridge(map_, x, boxA, y, boxB, nearest, path, rule.distancePx, x + 1, grouping_.bridge) ==
                Reach::Beyond) {
            markBeyond(x, y);
        }
        return true;
    }

    void markBeyond(int32_t x, int32_t y) {
        beyond_[static_cast<size_t>(x)] = 1;
        beyond_[static_cast<size_t>(y)] = 1;
    }

    const ObjectMap& map_;
    const std::vector<RawObject>& objects_;
    int64_t maximumSize_;
    const std::function<double(int64_t, int64_t)>& plane0_;
    std::vector<uint8_t>& beyond_;
    ObjectGrouping& grouping_;
};

void extend(ObjectGroup& group, int32_t minX, int32_t minY, int32_t maxX, int32_t maxY, bool onBorder, bool inTile) {
    group.minX = std::min(group.minX, minX);
    group.minY = std::min(group.minY, minY);
    group.maxX = std::max(group.maxX, maxX);
    group.maxY = std::max(group.maxY, maxY);
    group.onBorder = group.onBorder || onBorder;
    group.inTile = group.inTile || inTile;
}

} // namespace

bool onMapBorder(const ObjectMap& map, int64_t x, int64_t y) {
    return (x == 0 && map.insideLevel(x - 1, y)) || (y == 0 && map.insideLevel(x, y - 1)) ||
           (x == map.width - 1 && map.insideLevel(x + 1, y)) || (y == map.height - 1 && map.insideLevel(x, y + 1));
}

ObjectGrouping groupObjects(const ObjectMap& map, const std::vector<RawObject>& objects,
                            const std::vector<int32_t>& ownerOf, const std::vector<MergeRule>& rules,
                            int64_t maximumSize, const Rect64& tile,
                            const std::function<double(int64_t x, int64_t y)>& plane0) {
    ObjectGrouping grouping;
    grouping.groupOf.resize(objects.size());
    std::iota(grouping.groupOf.begin(), grouping.groupOf.end(), 0);
    if (std::any_of(rules.begin(), rules.end(), [](const MergeRule& rule) { return rule.distancePx > 0; })) {
        grouping.bridge.assign(static_cast<size_t>(map.width * map.height), 0);
    }
    std::vector<uint8_t> beyond(objects.size(), 0);
    for (size_t k = 0; k < rules.size(); ++k) {
        if (rules[k].distancePx < 0) {
            continue;
        }
        std::vector<int32_t> candidates;
        for (size_t o = 0; o < objects.size(); ++o) {
            if (ownerOf[o] == static_cast<int32_t>(k)) {
                candidates.push_back(static_cast<int32_t>(o));
            }
        }
        GroupBuilder(map, objects, maximumSize, plane0, beyond, grouping).merge(candidates, rules[k]);
    }

    // One entry per id, an object leading its own group; then each group's members.
    size_t groupCount = 0;
    for (size_t o = 0; o < objects.size(); ++o) {
        groupCount += grouping.groupOf[o] == static_cast<int32_t>(o) ? 1 : 0;
    }
    grouping.groups.reserve(groupCount);
    std::vector<int32_t> positionOf(objects.size(), -1); // per id, its entry of groups
    const auto groupWithId = [&](int32_t id) -> ObjectGroup& {
        return grouping.groups[static_cast<size_t>(positionOf[static_cast<size_t>(id)])];
    };
    for (size_t o = 0; o < objects.size(); ++o) {
        const int32_t id = grouping.groupOf[o];
        if (id == static_cast<int32_t>(o)) { // the smallest index of its group: met first
            positionOf[o] = static_cast<int32_t>(grouping.groups.size());
            grouping.groups.emplace_back();
        }
        ObjectGroup& group = groupWithId(id);
        const RawObject& object = objects[o];
        ++group.count;
        group.beyond = group.beyond || beyond[o] != 0;
        extend(group, object.minX, object.minY, object.maxX, object.maxY, object.onBorder, object.inTile);
    }
    int32_t next = 0;
    for (ObjectGroup& group : grouping.groups) {
        group.first = next;
        next += group.count;
        group.count = 0;
    }
    grouping.members.resize(objects.size());
    for (size_t o = 0; o < objects.size(); ++o) {
        ObjectGroup& group = groupWithId(grouping.groupOf[o]);
        grouping.members[static_cast<size_t>(group.first + group.count)] = static_cast<int32_t>(o);
        ++group.count;
    }

    // The bridges: each mark names a member, which names the group.
    for (size_t i = 0; i < grouping.bridge.size(); ++i) {
        int32_t& mark = grouping.bridge[i];
        if (mark == 0) {
            continue;
        }
        const int32_t id = grouping.groupOf[static_cast<size_t>(mark - 1)];
        mark = id + 1;
        const auto x = static_cast<int32_t>(static_cast<int64_t>(i) % map.width);
        const auto y = static_cast<int32_t>(static_cast<int64_t>(i) / map.width);
        extend(groupWithId(id), x, y, x, y, onMapBorder(map, x, y), tile.contains(Point64{x, y}));
    }
    return grouping;
}

} // namespace slideio::processor::detail
