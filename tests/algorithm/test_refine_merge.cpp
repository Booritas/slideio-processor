// Requirements: UR-SEG-18, UR-QA-2
#include <slideio/processor/core/geometry.hpp>

#include <detail/refine_merge.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <limits>
#include <numeric>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace slideio::processor;
using detail::NearestPair;
using detail::ObjectMap;
using detail::PathVerdict;
using detail::Reach;

namespace {

using Pixels = std::vector<Point64>;

// What the pixels beyond the grid are.
enum class Outside { InLevel, BeyondLevel };

// Raw objects spelt row by row, one digit per pixel: the object's index + 1,
// 0 for background. @p margin background pixels surround the rows, and every
// coordinate a test gives or reads is relative to the first digit.
class Scene {
public:
    explicit Scene(const std::vector<std::string>& rows, int64_t margin = 0,
                   Outside outside = Outside::InLevel, std::vector<int64_t> anchors = {})
        : margin_(margin), width_(static_cast<int64_t>(rows.front().size()) + 2 * margin),
          height_(static_cast<int64_t>(rows.size()) + 2 * margin), outside_(outside),
          objects_(static_cast<size_t>(width_ * height_), -1), anchors_(std::move(anchors)) {
        for (size_t y = 0; y < rows.size(); ++y) {
            for (size_t x = 0; x < rows[y].size(); ++x) {
                objects_[indexOf(Point64{static_cast<int64_t>(x), static_cast<int64_t>(y)})] = rows[y][x] - '1';
            }
        }
        if (anchors_.empty()) {
            anchors_.resize(10);
            std::iota(anchors_.begin(), anchors_.end(), int64_t{0});
        }
    }

    ObjectMap map() const {
        const bool inLevel = outside_ == Outside::InLevel;
        const int64_t w = width_;
        const int64_t h = height_;
        return ObjectMap{objects_.data(), w, h, anchors_.data(), [inLevel, w, h](int64_t x, int64_t y) {
                             return inLevel || (x >= 0 && y >= 0 && x < w && y < h);
                         }};
    }

    size_t size() const { return objects_.size(); }
    size_t indexOf(Point64 p) const {
        return static_cast<size_t>((p.y + margin_) * width_ + p.x + margin_);
    }
    Point64 toMap(Point64 p) const { return Point64{p.x + margin_, p.y + margin_}; }
    Point64 fromMap(Point64 p) const { return Point64{p.x - margin_, p.y - margin_}; }
    Pixels toMap(Pixels pixels) const {
        for (Point64& p : pixels) {
            p = toMap(p);
        }
        return pixels;
    }

    // The bounding box of @p object, in map coordinates.
    Rect64 box(int32_t object) const {
        const Pixels pixels = pixelsOf(object);
        int64_t left = width_;
        int64_t top = height_;
        int64_t right = 0;
        int64_t bottom = 0;
        for (const Point64 p : pixels) {
            left = std::min(left, p.x);
            top = std::min(top, p.y);
            right = std::max(right, p.x + 1);
            bottom = std::max(bottom, p.y + 1);
        }
        return Rect64{left, top, right - left, bottom - top};
    }

    // The pixels of @p object (-1 for background), row-major, in map coordinates.
    Pixels pixelsOf(int32_t object) const {
        Pixels pixels;
        for (int64_t y = 0; y < height_; ++y) {
            for (int64_t x = 0; x < width_; ++x) {
                if (objects_[static_cast<size_t>(y * width_ + x)] == object) {
                    pixels.push_back(Point64{x, y});
                }
            }
        }
        return pixels;
    }

    // The nearest pair, a and b relative to the first digit.
    NearestPair pair(int32_t x, int32_t y) const {
        NearestPair found = detail::nearestPair(map(), x, box(x), y, box(y));
        found.a = fromMap(found.a);
        found.b = fromMap(found.b);
        return found;
    }

    // Marks the bridge of (x, y) as the operation does, from the pair's own path.
    Reach bridge(int32_t x, int32_t y, int64_t d, int32_t groupId, std::vector<int32_t>& marks) const {
        const NearestPair nearest = detail::nearestPair(map(), x, box(x), y, box(y));
        const Pixels path = detail::fourConnectedPath(nearest.a, nearest.b);
        EXPECT_EQ(detail::pathVerdict(map(), path, x, y, d), PathVerdict::Open);
        return detail::markBridge(map(), x, box(x), y, box(y), nearest, path, d, groupId, marks);
    }

    int32_t objectAt(size_t index) const { return objects_[index]; }
    int64_t width() const { return width_; }
    int64_t height() const { return height_; }
    int64_t anchorOf(int32_t object) const { return anchors_[static_cast<size_t>(object)]; }

private:
    int64_t margin_;
    int64_t width_;
    int64_t height_;
    Outside outside_;
    std::vector<int32_t> objects_;
    std::vector<int64_t> anchors_;
};

int64_t squaredDistance(Point64 a, Point64 b) {
    return (a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y);
}

int64_t squaredDistance(Point64 p, const Pixels& pixels) {
    int64_t best = std::numeric_limits<int64_t>::max();
    for (const Point64 q : pixels) {
        best = std::min(best, squaredDistance(p, q));
    }
    return best;
}

bool adjacent(Point64 a, Point64 b) { return std::abs(a.x - b.x) + std::abs(a.y - b.y) == 1; }

// The bridge of (x, y) by its definition (design §4), over the whole map:
// objects 0 to objectCount - 1 exist. @p unrestricted receives the lens before
// its restriction, without the path.
std::set<size_t> bruteBridge(const Scene& scene, int32_t objectCount, int32_t x, int32_t y,
                             std::set<size_t>& unrestricted) {
    const NearestPair nearest = detail::nearestPair(scene.map(), x, scene.box(x), y, scene.box(y));
    const double limit = std::sqrt(static_cast<double>(squaredDistance(nearest.a, nearest.b))) + 1.0;
    std::vector<Pixels> objects;
    for (int32_t object = 0; object < objectCount; ++object) {
        objects.push_back(scene.pixelsOf(object));
    }
    const Pixels& pixelsX = objects[static_cast<size_t>(x)];
    const Pixels& pixelsY = objects[static_cast<size_t>(y)];
    Pixels reached = detail::fourConnectedPath(nearest.a, nearest.b);
    Pixels waiting;
    unrestricted.clear();
    for (const Point64 p : scene.pixelsOf(-1)) {
        int32_t owner = 0;
        for (int32_t object = 1; object < objectCount; ++object) {
            const int64_t here = squaredDistance(p, objects[static_cast<size_t>(object)]);
            const int64_t best = squaredDistance(p, objects[static_cast<size_t>(owner)]);
            if (here < best || (here == best && scene.anchorOf(object) < scene.anchorOf(owner))) {
                owner = object;
            }
        }
        const double sum = std::sqrt(static_cast<double>(squaredDistance(p, pixelsX))) +
                           std::sqrt(static_cast<double>(squaredDistance(p, pixelsY)));
        const bool onPath = std::find(reached.begin(), reached.end(), p) != reached.end();
        if ((owner == x || owner == y) && sum <= limit && !onPath) {
            waiting.push_back(p);
            unrestricted.insert(static_cast<size_t>(p.y * scene.width() + p.x));
        }
    }
    // Take in lens pixels touching the members or what is reached, until none is left.
    for (bool grew = true; grew;) {
        grew = false;
        for (size_t i = 0; i < waiting.size(); ++i) {
            const Point64 p = waiting[i];
            const auto touches = [p](Point64 q) { return adjacent(p, q); };
            if (std::any_of(pixelsX.begin(), pixelsX.end(), touches) ||
                std::any_of(pixelsY.begin(), pixelsY.end(), touches) ||
                std::any_of(reached.begin(), reached.end(), touches)) {
                reached.push_back(p);
                waiting.erase(waiting.begin() + static_cast<std::ptrdiff_t>(i));
                grew = true;
                break;
            }
        }
    }
    std::set<size_t> indices;
    for (const Point64 p : reached) {
        indices.insert(static_cast<size_t>(p.y * scene.width() + p.x));
    }
    return indices;
}

std::set<size_t> markedAs(const std::vector<int32_t>& marks, int32_t groupId) {
    std::set<size_t> indices;
    for (size_t i = 0; i < marks.size(); ++i) {
        if (marks[i] == groupId) {
            indices.insert(i);
        }
    }
    return indices;
}

} // namespace

TEST(RefineMerge, GapCountsFourConnectedBackground) {
    const NearestPair row = Scene({"110022"}).pair(0, 1);
    EXPECT_EQ(row.gap, 2);
    EXPECT_EQ(row.a, (Point64{1, 0}));
    EXPECT_EQ(row.b, (Point64{4, 0}));

    const NearestPair corner = Scene({"1100", "0022"}).pair(0, 1);
    EXPECT_EQ(corner.gap, 1);
    EXPECT_EQ(corner.a, (Point64{1, 0}));
    EXPECT_EQ(corner.b, (Point64{2, 1}));

    EXPECT_EQ(Scene({"12"}).pair(0, 1).gap, 0);
    EXPECT_EQ(Scene({"1000", "0000", "0002"}).pair(0, 1).gap, 4);
    // One diagonal background pixel between them, centres offset by (2, 2): gap 3.
    EXPECT_EQ(Scene({"100", "000", "002"}).pair(0, 1).gap, 3);

    // Every row holds a pair at gap 1: the row-major first a, then b.
    const std::vector<std::string> columns = {"102", "102", "102"};
    const NearestPair tie = Scene(columns).pair(0, 1);
    EXPECT_EQ(tie.gap, 1);
    EXPECT_EQ(tie.a, (Point64{0, 0}));
    EXPECT_EQ(tie.b, (Point64{2, 0}));
    // One a, two equally near b: the row-major first b.
    const NearestPair second = Scene({"0020", "1002", "0020"}).pair(0, 1);
    EXPECT_EQ(second.gap, 2);
    EXPECT_EQ(second.a, (Point64{0, 1}));
    EXPECT_EQ(second.b, (Point64{2, 0}));

    // a lies in the member with the smaller anchor, whichever argument that is.
    const Scene reversed(columns, 0, Outside::InLevel, {7, 3});
    EXPECT_EQ(reversed.pair(0, 1).a, (Point64{2, 0}));
    EXPECT_EQ(reversed.pair(1, 0).a, (Point64{2, 0}));
    EXPECT_EQ(reversed.pair(1, 0).b, (Point64{0, 0}));
}

TEST(RefineMerge, PathIsBresenhamHorizontalFirst) {
    EXPECT_EQ(detail::fourConnectedPath({0, 0}, {3, 2}), (Pixels{{1, 0}, {1, 1}, {2, 1}, {3, 1}}));
    EXPECT_EQ(detail::fourConnectedPath({0, 0}, {1, 1}), (Pixels{{1, 0}}));
    EXPECT_EQ(detail::fourConnectedPath({0, 0}, {1, 0}), Pixels{});
    EXPECT_EQ(detail::fourConnectedPath({0, 0}, {0, 3}), (Pixels{{0, 1}, {0, 2}}));

    // In every direction: gap pixels, each 4-adjacent to the one before, ends included.
    const Point64 a{2, -1};
    for (int64_t dy = -6; dy <= 6; ++dy) {
        for (int64_t dx = -6; dx <= 6; ++dx) {
            if (dx == 0 && dy == 0) {
                continue;
            }
            const Point64 b{a.x + dx, a.y + dy};
            const Pixels path = detail::fourConnectedPath(a, b);
            EXPECT_EQ(static_cast<int64_t>(path.size()), std::abs(dx) + std::abs(dy) - 1);
            Point64 previous = a;
            for (const Point64 p : path) {
                EXPECT_TRUE(adjacent(previous, p)) << dx << "," << dy;
                previous = p;
            }
            EXPECT_TRUE(adjacent(previous, b)) << dx << "," << dy;
        }
    }
}

TEST(RefineMerge, PathVerdicts) {
    // The verdict on the path of objects 0 and 1.
    const auto verdict = [](const Scene& scene, int64_t d) {
        const NearestPair nearest = scene.pair(0, 1);
        return detail::pathVerdict(scene.map(),
                                   scene.toMap(detail::fourConnectedPath(nearest.a, nearest.b)), 0, 1, d);
    };
    // The margin holds the squares of radius d + 1.
    EXPECT_EQ(verdict(Scene({"10002"}, 4), 3), PathVerdict::Open);
    EXPECT_EQ(verdict(Scene({"10302"}, 4), 3), PathVerdict::Obstructed);
    // (3,0) is nearer to object 2 at (3,1) than to objects 0 and 1.
    EXPECT_EQ(verdict(Scene({"100002", "000300"}, 5), 4), PathVerdict::Obstructed);

    // At the map's edge, the pixels beyond are unknown inside the level and
    // no objects outside it.
    EXPECT_EQ(verdict(Scene({"10002"}, 0, Outside::InLevel), 3), PathVerdict::Beyond);
    EXPECT_EQ(verdict(Scene({"10002"}, 0, Outside::BeyondLevel), 3), PathVerdict::Open);
    // The margin's exact need: the radius is d + 1.
    EXPECT_EQ(verdict(Scene({"10002"}, 3), 3), PathVerdict::Beyond);
    // What is known to obstruct does so whatever lies beyond.
    EXPECT_EQ(verdict(Scene({"10302"}, 0, Outside::InLevel), 3), PathVerdict::Obstructed);
    // Nothing within the radius is no opening either; a touching pair has no path to obstruct.
    const Scene far({"1000000002"}, 3);
    EXPECT_EQ(detail::pathVerdict(far.map(), {far.toMap(Point64{4, 0})}, 0, 1, 1), PathVerdict::Obstructed);
    EXPECT_EQ(verdict(Scene({"12"}), 1), PathVerdict::Open);

    // Ties go to the smaller anchor: (1,0) is as near to object 2 as to object 0.
    const std::vector<std::string> tied = {"102", "030"};
    EXPECT_EQ(verdict(Scene(tied, 2), 1), PathVerdict::Open);
    EXPECT_EQ(verdict(Scene(tied, 2, Outside::InLevel, {5, 6, 1}), 1), PathVerdict::Obstructed);

    // The nearest by Euclidean distance over the square: from (4,4), object 0
    // at (1,1) is 4.24 away and object 1 at (8,4), further out as squares go, 4.
    const Scene scene({"000000000", "010000000", "000000000", "000000000", "000000002", "000000000",
                       "000000000", "000000000", "000000000"});
    Reach reach = Reach::Beyond;
    EXPECT_EQ(detail::nearestObjectTo(scene.map(), Point64{4, 4}, 4, reach), 1);
    EXPECT_EQ(reach, Reach::Known);
    // Radius 3 leaves object 1 out, radius 2 both, and radius 5 leaves the map.
    EXPECT_EQ(detail::nearestObjectTo(scene.map(), Point64{4, 4}, 3, reach), 0);
    EXPECT_EQ(detail::nearestObjectTo(scene.map(), Point64{4, 4}, 2, reach), -1);
    EXPECT_EQ(reach, Reach::Known);
    EXPECT_EQ(detail::nearestObjectTo(scene.map(), Point64{4, 4}, 5, reach), -1);
    EXPECT_EQ(reach, Reach::Beyond);
}

TEST(RefineMerge, ContinuityUsesTheShoulders) {
    const Scene scene({"11000022"});
    const Pixels path = detail::fourConnectedPath({1, 0}, {6, 0});
    std::vector<double> plane = {1.0, 1.0, 0.8, 0.8, 0.8, 0.8, 1.0, 1.0};
    const auto planeAt = [&plane](int64_t x, int64_t) { return plane[static_cast<size_t>(x)]; };
    EXPECT_TRUE(detail::pathContinuous(scene.map(), path, 0, 1, planeAt, 0.5));
    EXPECT_TRUE(detail::pathContinuous(scene.map(), path, 0, 1, planeAt, 0.8));
    EXPECT_FALSE(detail::pathContinuous(scene.map(), path, 0, 1, planeAt, 0.9));
    // The smaller of the two shoulder means decides.
    plane[6] = plane[7] = 0.85;
    EXPECT_TRUE(detail::pathContinuous(scene.map(), path, 0, 1, planeAt, 0.9));
    // The minimum over the path, not its mean.
    plane[4] = 0.1;
    EXPECT_FALSE(detail::pathContinuous(scene.map(), path, 0, 1, planeAt, 0.5));
    for (const double bad : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
        plane = {1.0, 1.0, 0.8, 0.8, bad, 0.8, 1.0, 1.0};
        EXPECT_FALSE(detail::pathContinuous(scene.map(), path, 0, 1, planeAt, 1e-9));
        plane = {1.0, bad, 0.8, 0.8, 0.8, 0.8, 1.0, 1.0};
        EXPECT_FALSE(detail::pathContinuous(scene.map(), path, 0, 1, planeAt, 1e-9));
    }
    EXPECT_TRUE(detail::pathContinuous(scene.map(), {}, 0, 1, planeAt, 1.0));

    // X's far pixels, beyond Chebyshev 2 of the path, do not count: the
    // shoulder mean is 1.0, not 5.5. The third pixel from the gap is the first left out.
    const Scene longer({"1111000022"});
    const Pixels longerPath = detail::fourConnectedPath({3, 0}, {8, 0});
    plane = {10.0, 10.0, 1.0, 1.0, 0.8, 0.8, 0.8, 0.8, 10.0, 10.0};
    EXPECT_TRUE(detail::pathContinuous(longer.map(), longerPath, 0, 1, planeAt, 0.8));
    EXPECT_FALSE(detail::pathContinuous(longer.map(), longerPath, 0, 1, planeAt, 0.81));
    // Both of the two nearest do: their mean is 2.
    plane[2] = 3.0;
    EXPECT_TRUE(detail::pathContinuous(longer.map(), longerPath, 0, 1, planeAt, 0.4));
    EXPECT_FALSE(detail::pathContinuous(longer.map(), longerPath, 0, 1, planeAt, 0.41));
}

TEST(RefineMerge, BridgeIsPathPlusRestrictedLens) {
    constexpr int32_t kGroup = 7;
    // The marks of (0, 1), checked against the definition; the scene has objectCount objects.
    const auto check = [](const Scene& scene, int32_t objectCount, int64_t d, std::set<size_t>& unrestricted) {
        std::vector<int32_t> marks(scene.size(), 0);
        EXPECT_EQ(scene.bridge(0, 1, d, kGroup, marks), Reach::Known);
        const std::set<size_t> marked = markedAs(marks, kGroup);
        EXPECT_EQ(marked, bruteBridge(scene, objectCount, 0, 1, unrestricted));
        for (const size_t i : marked) {
            EXPECT_EQ(scene.objectAt(i), -1);
        }
        return marked;
    };
    std::set<size_t> lens;

    // Two squares at gap 3: the path along the top row, the four rows below it
    // and one row bulging out on either side.
    const std::vector<std::string> squares(5, "1111100022222");
    EXPECT_EQ(check(Scene(squares, 8), 2, 3, lens).size(), 3u + 18u);
    EXPECT_EQ(lens.size(), 18u);

    // The corner contact gets its corner filled.
    const Scene corner({"1100", "0022"}, 6);
    EXPECT_EQ(check(corner, 2, 1, lens).count(corner.indexOf(Point64{2, 0})), 1u);

    // The stray pixel (4,1): in the lens, its four neighbours outside it.
    const Scene stray({"222200", "022000", "020001", "000011", "011111"}, 8);
    const std::set<size_t> marked = check(stray, 2, 1, lens);
    EXPECT_EQ(lens.count(stray.indexOf(Point64{4, 1})), 1u);
    EXPECT_EQ(marked.count(stray.indexOf(Point64{4, 1})), 0u);

    // dX + dY = 1 + sqrt(5) = g + 1 exactly at (1,2): inside. The distance
    // transform's floats alone would put it outside, sqrt(5) rounding up.
    const Scene equal({"1100", "1002", "1000"}, 8);
    EXPECT_EQ(equal.pair(0, 1).gap, 2);
    const std::set<size_t> equalMarks = check(equal, 2, 2, lens);
    EXPECT_EQ(equalMarks.count(equal.indexOf(Point64{1, 2})), 1u);

    // A third object takes the lens pixels nearest to it.
    const Scene third({"1111100022222", "1111100022222", "1111100022222", "1111100022222", "1111100022222",
                       "0000000000000", "0000003000000"},
                      8);
    EXPECT_LT(check(third, 3, 3, lens).size(), 21u);

    // Two pairs whose lenses overlap: each pixel is marked for the group of
    // its nearest object only, in either order of marking.
    const Scene stacked({"11100022200", "11100022200", "00000000000", "33300044400", "33300044400"}, 8);
    std::vector<int32_t> forward(stacked.size(), 0);
    EXPECT_EQ(stacked.bridge(0, 1, 3, 1, forward), Reach::Known);
    EXPECT_EQ(stacked.bridge(2, 3, 3, 3, forward), Reach::Known);
    std::vector<int32_t> backward(stacked.size(), 0);
    EXPECT_EQ(stacked.bridge(2, 3, 3, 3, backward), Reach::Known);
    EXPECT_EQ(stacked.bridge(0, 1, 3, 1, backward), Reach::Known);
    EXPECT_EQ(forward, backward);
    EXPECT_EQ(markedAs(forward, 1), bruteBridge(stacked, 4, 0, 1, lens));
    EXPECT_EQ(markedAs(forward, 3), bruteBridge(stacked, 4, 2, 3, lens));
    // Row 2 is as near to the upper pair as to the lower: the smaller anchor's.
    EXPECT_EQ(forward[stacked.indexOf(Point64{4, 2})], 1);

    // A lens pixel too near the map's edge: unknown inside the level, and
    // nothing is marked; at the level's edge the bridge is what fits.
    const Scene cut(squares, 0, Outside::InLevel);
    const NearestPair nearest = cut.pair(0, 1);
    const Pixels path = detail::fourConnectedPath(nearest.a, nearest.b);
    std::vector<int32_t> marks(cut.size(), 0);
    EXPECT_EQ(detail::markBridge(cut.map(), 0, cut.box(0), 1, cut.box(1), nearest, path, 3, kGroup, marks),
              Reach::Beyond);
    EXPECT_TRUE(markedAs(marks, kGroup).empty());
    EXPECT_EQ(check(Scene(squares, 0, Outside::BeyondLevel), 2, 3, lens).size(), 15u);
}

TEST(RefineMerge, GroupsAreTransitiveOverCandidates) {
    EXPECT_EQ(detail::groupsOf(5, {0, 1, 2, 4}, {{0, 1}, {1, 2}, {3, 4}}),
              (std::vector<int32_t>{0, 0, 0, -1, 4}));
    // The smallest index names the group, whatever the order of the pairs.
    EXPECT_EQ(detail::groupsOf(5, {4, 3, 2, 1}, {{4, 3}, {2, 1}, {3, 2}}),
              (std::vector<int32_t>{-1, 1, 1, 1, 1}));
    EXPECT_EQ(detail::groupsOf(2, {}, {}), (std::vector<int32_t>{-1, -1}));
}
