// Requirements: UR-SEG-18
#include "detail/refine_merge.hpp"

#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/data_type.hpp>

#include "detail/exact_distance.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <limits>

namespace slideio::processor::detail {

namespace {

// The Chebyshev distance from the path within which an object's pixels are its shoulder.
constexpr int64_t kShoulderRadius = 2;

// The largest distance exactDistance() tells.
constexpr int64_t kMaximumDistance = 4096;

constexpr std::array<Point64, 4> kSides = {Point64{0, -1}, Point64{-1, 0}, Point64{1, 0}, Point64{0, 1}};

bool inMap(const ObjectMap& map, int64_t x, int64_t y) {
    return x >= 0 && y >= 0 && x < map.width && y < map.height;
}

size_t indexIn(const ObjectMap& map, int64_t x, int64_t y) {
    return static_cast<size_t>(y * map.width + x);
}

int32_t objectIn(const ObjectMap& map, int64_t x, int64_t y) {
    return map.objectAt[indexIn(map, x, y)];
}

int64_t sign(int64_t value) {
    return (value > 0) - (value < 0);
}

bool rowMajorLess(Point64 a, Point64 b) {
    return a.y != b.y ? a.y < b.y : a.x < b.x;
}

// The smallest rectangle holding both.
Rect64 hull(const Rect64& a, const Rect64& b) {
    const int64_t left = std::min(a.x, b.x);
    const int64_t top = std::min(a.y, b.y);
    return Rect64{left, top, std::max(a.right(), b.right()) - left, std::max(a.bottom(), b.bottom()) - top};
}

// Whether the square of Chebyshev @p radius around @p p, a pixel of the map,
// holds pixels of the level outside the map. The level is a rectangle: when it
// goes on past a side of the map at all beside p, it does in p's row or column.
bool leavesMap(const ObjectMap& map, Point64 p, int64_t radius) {
    return (p.x - radius < 0 && map.insideLevel(-1, p.y)) ||
           (p.y - radius < 0 && map.insideLevel(p.x, -1)) ||
           (p.x + radius >= map.width && map.insideLevel(map.width, p.y)) ||
           (p.y + radius >= map.height && map.insideLevel(p.x, map.height));
}

// Per pixel of @p block, which may reach outside the map, the Euclidean
// distance to the centre of the nearest pixel of @p object, which has one in
// the block.
std::vector<float> distanceTo(const ObjectMap& map, int32_t object, const Rect64& block) {
    // The transform measures to the nearest 0, so the object's pixels are the
    // zeros. Nothing outside the block counts as 0.
    std::vector<uint8_t> mask(static_cast<size_t>(block.area()), 1);
    size_t at = 0;
    for (int64_t y = block.y; y < block.bottom(); ++y) {
        for (int64_t x = block.x; x < block.right(); ++x, ++at) {
            if (inMap(map, x, y) && objectIn(map, x, y) == object) {
                mask[at] = 0;
            }
        }
    }
    const double diagonal = std::sqrt(static_cast<double>(block.width * block.width + block.height * block.height));
    const auto maximum = static_cast<int32_t>(
        std::min(static_cast<int64_t>(std::ceil(diagonal)), kMaximumDistance));
    const BlockPlane plane{mask.data(), DataType::Byte, block.width, 0};
    const BlockView view(block.width, block.height, Rect64{0, 0, block.width, block.height}, 0, &plane, 1);
    std::vector<float> distance(mask.size(), 0.0f);
    exactDistance("segment.refine_objects", view, 0, maximum, 0, 0, block.width, block.height,
                  reinterpret_cast<unsigned char*>(distance.data()),
                  block.width * static_cast<int64_t>(sizeof(float)));
    return distance;
}

// A distance of the transform in double precision. The transform gives the
// float nearest to the root of an integer; taking the root of that integer
// again keeps sums such as 1 + sqrt(5) equal to a limit of 1 + sqrt(5), which
// the float's rounding would not. The integer is the true one for distances
// below 2048; further out it can be one off, the same at every tiling.
double exactRoot(float distance) {
    const double value = distance;
    return std::sqrt(std::round(value * value));
}

} // namespace

NearestPair nearestPair(const ObjectMap& map, int32_t x, const Rect64& boxX, int32_t y, const Rect64& boxY) {
    const bool ordered = map.anchors[x] < map.anchors[y];
    const int32_t first = ordered ? x : y;
    const int32_t second = ordered ? y : x;
    const Rect64& firstBox = ordered ? boxX : boxY;
    const Rect64& secondBox = ordered ? boxY : boxX;

    // The Manhattan distance to the second object, exact in two passes.
    const Rect64 block = hull(boxX, boxY);
    const auto far = static_cast<int32_t>(block.width + block.height);
    std::vector<int32_t> distance(static_cast<size_t>(block.area()), far);
    const auto at = [&](int64_t px, int64_t py) -> int32_t& {
        return distance[static_cast<size_t>((py - block.y) * block.width + (px - block.x))];
    };
    for (int64_t py = block.y; py < block.bottom(); ++py) {
        for (int64_t px = block.x; px < block.right(); ++px) {
            int32_t& here = at(px, py);
            if (objectIn(map, px, py) == second) {
                here = 0;
                continue;
            }
            if (px > block.x) {
                here = std::min(here, at(px - 1, py) + 1);
            }
            if (py > block.y) {
                here = std::min(here, at(px, py - 1) + 1);
            }
        }
    }
    for (int64_t py = block.bottom() - 1; py >= block.y; --py) {
        for (int64_t px = block.right() - 1; px >= block.x; --px) {
            int32_t& here = at(px, py);
            if (px + 1 < block.right()) {
                here = std::min(here, at(px + 1, py) + 1);
            }
            if (py + 1 < block.bottom()) {
                here = std::min(here, at(px, py + 1) + 1);
            }
        }
    }

    // The row-major first a at the smallest distance, then the first b at that distance from it.
    int64_t best = std::numeric_limits<int64_t>::max();
    Point64 a{0, 0};
    for (int64_t py = firstBox.y; py < firstBox.bottom(); ++py) {
        for (int64_t px = firstBox.x; px < firstBox.right(); ++px) {
            if (objectIn(map, px, py) == first && at(px, py) < best) {
                best = at(px, py);
                a = Point64{px, py};
            }
        }
    }
    for (int64_t py = secondBox.y; py < secondBox.bottom(); ++py) {
        for (int64_t px = secondBox.x; px < secondBox.right(); ++px) {
            if (objectIn(map, px, py) == second && std::abs(px - a.x) + std::abs(py - a.y) == best) {
                return NearestPair{a, Point64{px, py}, best - 1};
            }
        }
    }
    // Only an object without a pixel in its box gets here: no gap is that wide.
    return NearestPair{a, a, std::numeric_limits<int64_t>::max()};
}

std::vector<Point64> fourConnectedPath(Point64 a, Point64 b) {
    const int64_t dx = std::abs(b.x - a.x);
    const int64_t dy = std::abs(b.y - a.y);
    const int64_t stepX = sign(b.x - a.x);
    const int64_t stepY = sign(b.y - a.y);
    const bool steep = dy > dx;
    const int64_t longer = std::max(dx, dy);
    const int64_t shorter = std::min(dx, dy);
    std::vector<Point64> path;
    path.reserve(static_cast<size_t>(dx + dy));
    Point64 p = a;
    int64_t error = 2 * shorter - longer;
    for (int64_t i = 0; i < longer; ++i) {
        const bool diagonal = error > 0;
        if (diagonal) {
            error -= 2 * longer;
        }
        error += 2 * shorter;
        if (diagonal || !steep) {
            p.x += stepX;
            path.push_back(p);
        }
        if (diagonal || steep) {
            p.y += stepY;
            path.push_back(p);
        }
    }
    if (!path.empty()) {
        path.pop_back(); // b
    }
    return path;
}

int32_t nearestObjectTo(const ObjectMap& map, Point64 p, int64_t radius, Reach& reach) {
    if (leavesMap(map, p, radius)) {
        reach = Reach::Beyond;
        return -1;
    }
    reach = Reach::Known;
    int32_t nearest = -1;
    int64_t best = std::numeric_limits<int64_t>::max();
    const auto visit = [&](int64_t x, int64_t y) {
        if (!inMap(map, x, y)) {
            return;
        }
        const int32_t object = objectIn(map, x, y);
        if (object < 0) {
            return;
        }
        const int64_t squared = (x - p.x) * (x - p.x) + (y - p.y) * (y - p.y);
        if (squared < best || (squared == best && map.anchors[object] < map.anchors[nearest])) {
            best = squared;
            nearest = object;
        }
    };
    // Square ring by square ring: the pixels of ring r are at least r away, so
    // the rings past the best distance can neither improve on it nor tie.
    visit(p.x, p.y);
    for (int64_t r = 1; r <= radius && r * r <= best; ++r) {
        for (int64_t x = p.x - r; x <= p.x + r; ++x) {
            visit(x, p.y - r);
            visit(x, p.y + r);
        }
        for (int64_t y = p.y - r + 1; y < p.y + r; ++y) {
            visit(p.x - r, y);
            visit(p.x + r, y);
        }
    }
    return nearest;
}

PathVerdict pathVerdict(const ObjectMap& map, const std::vector<Point64>& path, int32_t x, int32_t y,
                        int64_t d) {
    PathVerdict verdict = PathVerdict::Open;
    for (const Point64 p : path) {
        if (objectIn(map, p.x, p.y) >= 0) {
            return PathVerdict::Obstructed;
        }
        Reach reach = Reach::Known;
        const int32_t nearest = nearestObjectTo(map, p, d + 1, reach);
        if (reach == Reach::Beyond) {
            verdict = PathVerdict::Beyond;
        } else if (nearest != x && nearest != y) {
            return PathVerdict::Obstructed;
        }
    }
    return verdict;
}

bool pathContinuous(const ObjectMap& map, const std::vector<Point64>& path, int32_t x, int32_t y,
                    const std::function<double(int64_t, int64_t)>& plane0, double fraction) {
    if (path.empty()) {
        return true;
    }
    double minimum = std::numeric_limits<double>::infinity();
    std::vector<Point64> shoulders;
    for (const Point64 p : path) {
        const double value = plane0(p.x, p.y);
        if (!std::isfinite(value)) {
            return false;
        }
        minimum = std::min(minimum, value);
        for (int64_t py = p.y - kShoulderRadius; py <= p.y + kShoulderRadius; ++py) {
            for (int64_t px = p.x - kShoulderRadius; px <= p.x + kShoulderRadius; ++px) {
                if (inMap(map, px, py) && (objectIn(map, px, py) == x || objectIn(map, px, py) == y)) {
                    shoulders.push_back(Point64{px, py});
                }
            }
        }
    }
    // Each pixel once, summed in row-major order: the same rounding at every tiling.
    std::sort(shoulders.begin(), shoulders.end(), rowMajorLess);
    shoulders.erase(std::unique(shoulders.begin(), shoulders.end()), shoulders.end());
    double sumX = 0.0;
    double sumY = 0.0;
    int64_t countX = 0;
    int64_t countY = 0;
    for (const Point64 p : shoulders) {
        const double value = plane0(p.x, p.y);
        if (!std::isfinite(value)) {
            return false;
        }
        const bool inX = objectIn(map, p.x, p.y) == x;
        (inX ? sumX : sumY) += value;
        ++(inX ? countX : countY);
    }
    if (countX == 0 || countY == 0) {
        return false; // not a path between x and y
    }
    const double lower = std::min(sumX / static_cast<double>(countX), sumY / static_cast<double>(countY));
    return minimum >= fraction * lower;
}

Reach markBridge(const ObjectMap& map, int32_t x, const Rect64& boxX, int32_t y, const Rect64& boxY,
                 const NearestPair& nearest, const std::vector<Point64>& path, int64_t d, int32_t groupId,
                 std::vector<int32_t>& bridge) {
    // A lens pixel is at most (g + 1) / 2 <= d / 2 + 1 from the nearer of the
    // two objects, so the grown block holds the lens, and the radius d + 1 of
    // the nearest-object test holds the object that decides.
    const Rect64 boxes = hull(boxX, boxY);
    const int64_t grow = d + 2;
    const Rect64 block{boxes.x - grow, boxes.y - grow, boxes.width + 2 * grow, boxes.height + 2 * grow};
    const int64_t dx = nearest.a.x - nearest.b.x;
    const int64_t dy = nearest.a.y - nearest.b.y;
    const double limit = std::sqrt(static_cast<double>(dx * dx + dy * dy)) + 1.0;

    // The pixels a flood may still enter; those of the bridge are taken out as it reaches them.
    std::vector<uint8_t> open(static_cast<size_t>(block.area()), 0);
    const auto openAt = [&](int64_t px, int64_t py) -> uint8_t& {
        return open[static_cast<size_t>((py - block.y) * block.width + (px - block.x))];
    };
    {
        const std::vector<float> toX = distanceTo(map, x, block);
        const std::vector<float> toY = distanceTo(map, y, block);
        size_t at = 0;
        for (int64_t py = block.y; py < block.bottom(); ++py) {
            for (int64_t px = block.x; px < block.right(); ++px, ++at) {
                const bool held = inMap(map, px, py);
                if ((held && objectIn(map, px, py) >= 0) || exactRoot(toX[at]) + exactRoot(toY[at]) > limit ||
                    !map.insideLevel(px, py)) {
                    continue;
                }
                if (!held) {
                    return Reach::Beyond;
                }
                Reach reach = Reach::Known;
                const int32_t object = nearestObjectTo(map, Point64{px, py}, d + 1, reach);
                if (reach == Reach::Beyond) {
                    return Reach::Beyond;
                }
                open[at] = object == x || object == y ? 1 : 0;
            }
        }
    }

    // The flood starts from the path and from the lens pixels beside x or y. A
    // lens pixel beside another member of the group is as near to x or y, so
    // it is beside one of them too.
    std::vector<Point64> reached;
    for (const Point64 p : path) {
        openAt(p.x, p.y) = 0;
        reached.push_back(p);
    }
    for (int64_t py = block.y; py < block.bottom(); ++py) {
        for (int64_t px = block.x; px < block.right(); ++px) {
            if (openAt(px, py) == 0) {
                continue;
            }
            const bool besideMember = std::any_of(kSides.begin(), kSides.end(), [&](Point64 side) {
                const int64_t qx = px + side.x;
                const int64_t qy = py + side.y;
                return inMap(map, qx, qy) && (objectIn(map, qx, qy) == x || objectIn(map, qx, qy) == y);
            });
            if (besideMember) {
                openAt(px, py) = 0;
                reached.push_back(Point64{px, py});
            }
        }
    }
    while (!reached.empty()) {
        const Point64 p = reached.back();
        reached.pop_back();
        // Bridges of different groups are disjoint: each pixel's nearest object
        // is one of its own pair. A mark already there is this group's, from
        // another pair, and is never overwritten.
        int32_t& mark = bridge[indexIn(map, p.x, p.y)];
        if (mark == 0) {
            mark = groupId;
        }
        for (const Point64 side : kSides) {
            const Point64 q{p.x + side.x, p.y + side.y};
            // Open pixels lie in the map, and the path and the lens keep clear of the block's edge.
            if (inMap(map, q.x, q.y) && openAt(q.x, q.y) != 0) {
                openAt(q.x, q.y) = 0;
                reached.push_back(q);
            }
        }
    }
    return Reach::Known;
}

std::vector<int32_t> groupsOf(int32_t objectCount, const std::vector<int32_t>& candidates,
                              const std::vector<std::pair<int32_t, int32_t>>& related) {
    // A union-find whose roots are the smallest index of their set.
    std::vector<int32_t> parent(static_cast<size_t>(objectCount), -1);
    for (const int32_t candidate : candidates) {
        parent[static_cast<size_t>(candidate)] = candidate;
    }
    const auto rootOf = [&parent](int32_t object) {
        while (parent[static_cast<size_t>(object)] != object) {
            int32_t& up = parent[static_cast<size_t>(object)];
            up = parent[static_cast<size_t>(up)];
            object = up;
        }
        return object;
    };
    for (const std::pair<int32_t, int32_t>& pair : related) {
        if (parent[static_cast<size_t>(pair.first)] < 0 || parent[static_cast<size_t>(pair.second)] < 0) {
            continue;
        }
        const int32_t a = rootOf(pair.first);
        const int32_t b = rootOf(pair.second);
        parent[static_cast<size_t>(std::max(a, b))] = std::min(a, b);
    }
    std::vector<int32_t> groups(static_cast<size_t>(objectCount), -1);
    for (const int32_t candidate : candidates) {
        groups[static_cast<size_t>(candidate)] = rootOf(candidate);
    }
    return groups;
}

} // namespace slideio::processor::detail
