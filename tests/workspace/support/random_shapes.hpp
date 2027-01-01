// Requirements: UR-SPA-2, UR-SPA-4
#pragma once

// Shapes for the tests of the rules that compare the objects of two layers: rings of points, and
// a generator of regions and cells.

#include <slideio/processor/core/geometry.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <random>
#include <set>
#include <utility>
#include <vector>

namespace slideio::processor::testing_support {

using Outline = std::vector<Point64>;
using Shape = std::vector<Outline>;  // the outer ring, then the holes

inline Outline rectangle(int64_t x0, int64_t y0, int64_t x1, int64_t y1) {
    return {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}};
}

// The regions are stars of twelve vertices, one in each twelfth of the turn, 40
// to 200 from their centre, so concave and simple, on a 2000 x 2000 field, where some overlap. Every
// third has a square hole about its centre. No two of a set have one anchor, nor have the cells.
// The generator's own numbers are used: the standard fixes them for a seed, and not those of its
// distributions.
class RandomShapes {
public:
    std::vector<Shape> regions(size_t count) {
        return distinct(count, [this](size_t i) {
            const Point64 centre = centreOnField();
            Outline star;
            for (int k = 0; k < 12; ++k) {
                const double angle = 3.14159265358979 * (2.0 * k + static_cast<double>(below(100)) / 100.0) / 12.0;
                const double radius = 40.0 + static_cast<double>(below(161));
                star.push_back({centre.x + std::llround(radius * std::cos(angle)),
                                centre.y + std::llround(radius * std::sin(angle))});
            }
            Shape shape{star};
            if (i % 3 == 0) shape.push_back(rectangle(centre.x - 15, centre.y - 15, centre.x + 15, centre.y + 15));
            return shape;
        });
    }
    std::vector<Shape> cells(size_t count) {
        return distinct(count, [this](size_t) {
            const Point64 centre = centreOnField();
            const int64_t w = 3 + below(15);
            const int64_t h = 3 + below(15);
            // A quadrilateral with a vertex on each side of the centre.
            return Shape{{{centre.x - w, centre.y + below(3)},
                          {centre.x + below(3), centre.y - h},
                          {centre.x + w, centre.y - below(3)},
                          {centre.x - below(3), centre.y + h}}};
        });
    }

private:
    int64_t below(uint32_t n) { return static_cast<int64_t>(random_() % n); }
    Point64 centreOnField() {
        const int64_t x = 200 + below(1600);
        const int64_t y = 200 + below(1600);
        return {x, y};
    }
    template <typename Make>
    static std::vector<Shape> distinct(size_t count, Make make) {
        std::set<std::pair<int64_t, int64_t>> anchors;
        std::vector<Shape> out;
        while (out.size() < count) {
            Shape shape = make(out.size());
            Polygon outer;
            outer.addRing(shape.front().data(), static_cast<int64_t>(shape.front().size()), false);
            if (anchors.insert({outer.anchor().x, outer.anchor().y}).second) out.push_back(std::move(shape));
        }
        return out;
    }

    std::mt19937 random_{20261231u};
};

} // namespace slideio::processor::testing_support
