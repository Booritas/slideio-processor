// Requirements: UR-SEG-11, UR-SEG-12, UR-QA-2
#pragma once

// Synthetic levels of objects for the tests of operations that read a layer as
// an anchor raster (segment.refine_objects, segment.expand_cells): discs and
// rectangles, each object anchored at the top-left corner of its first pixel in
// row-major order, as a stored object is.

#include <slideio/processor/core/data_type.hpp>
#include <slideio/processor/core/geometry.hpp>

#include <algorithm/support/harness.hpp>
#include <pipeline/test_support/synthetic_scene.hpp>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <set>
#include <utility>
#include <vector>

namespace slideio::processor::testing_support {

/// A level pixel packed as an anchor is: (y << 31) | x.
inline int64_t packedPixel(int64_t x, int64_t y) { return (y << 31) | x; }

/// A disc of pixels: those whose centre lies within r of the centre of pixel (cx, cy).
struct Disc {
    int64_t cx;
    int64_t cy;
    int64_t r;
    int64_t squaredDistance(int64_t x, int64_t y) const { return (x - cx) * (x - cx) + (y - cy) * (y - cy); }
    bool contains(int64_t x, int64_t y) const { return squaredDistance(x, y) <= r * r; }
};

/// An object: the pixels of its discs and rectangles.
struct Shape {
    std::vector<Disc> discs;
    std::vector<Rect64> rects;

    bool contains(int64_t x, int64_t y) const {
        return std::any_of(discs.begin(), discs.end(), [x, y](const Disc& d) { return d.contains(x, y); }) ||
               std::any_of(rects.begin(), rects.end(), [x, y](const Rect64& r) {
                   return x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height;
               });
    }
    /// The scene's sample at a pixel of the shape: 200 less the squared
    /// distance from the nearest disc centre, 150 on a rectangle. Integers, so
    /// the intensity sums are exact in any order and objects merged across
    /// seams measure exactly as whole ones.
    double value(int64_t x, int64_t y) const {
        double best = 150.0;
        for (const Disc& d : discs) {
            if (d.contains(x, y)) {
                best = std::max(best, 200.0 - static_cast<double>(d.squaredDistance(x, y)));
            }
        }
        return best;
    }
};

/// A level of objects, a pixel belonging to the first shape holding it, each
/// object anchored at the top-left corner of its first pixel in row-major
/// order; one Float32 channel holding Shape::value() on the objects and 0
/// elsewhere.
class Layout {
public:
    Layout(int64_t width, int64_t height, std::vector<Shape> shapes)
        : width_(width), height_(height), owner_(static_cast<size_t>(width * height), -1) {
        anchors_.assign(shapes.size(), -1);
        for (int64_t y = 0; y < height; ++y) {
            for (int64_t x = 0; x < width; ++x) {
                for (size_t s = 0; s < shapes.size(); ++s) {
                    if (shapes[s].contains(x, y)) {
                        owner_[static_cast<size_t>(y * width + x)] = static_cast<int32_t>(s);
                        if (anchors_[s] == -1) {
                            anchors_[s] = packedPixel(x, y);
                        }
                    }
                }
            }
        }
        shapes_ = std::move(shapes);
    }

    int64_t width() const { return width_; }
    int64_t height() const { return height_; }
    int32_t shapeAt(int64_t x, int64_t y) const {
        if (x < 0 || y < 0 || x >= width_ || y >= height_) {
            return -1;
        }
        return owner_[static_cast<size_t>(y * width_ + x)];
    }
    int64_t anchor(int32_t shape) const { return anchors_[static_cast<size_t>(shape)]; }
    int64_t anchorAt(int64_t x, int64_t y) const {
        const int32_t shape = shapeAt(x, y);
        return shape < 0 ? -1 : anchor(shape);
    }
    double pixel(int64_t x, int64_t y) const {
        const int32_t shape = shapeAt(x, y);
        return shape < 0 ? 0.0 : shapes_[static_cast<size_t>(shape)].value(x, y);
    }
    const Shape& shape(int32_t s) const { return shapes_[static_cast<size_t>(s)]; }
    int32_t shapeCount() const { return static_cast<int32_t>(shapes_.size()); }
    /// The bounding box of a shape's pixels.
    Rect64 box(int32_t s) const {
        int64_t minX = width_, minY = height_, maxX = -1, maxY = -1;
        for (int64_t y = 0; y < height_; ++y) {
            for (int64_t x = 0; x < width_; ++x) {
                if (owner_[static_cast<size_t>(y * width_ + x)] == s) {
                    minX = std::min(minX, x);
                    minY = std::min(minY, y);
                    maxX = std::max(maxX, x);
                    maxY = std::max(maxY, y);
                }
            }
        }
        return Rect64{minX, minY, maxX - minX + 1, maxY - minY + 1};
    }
    /// Whether two shapes overlap or touch, 8-connected.
    bool shapesTouch() const {
        for (int64_t y = 0; y < height_; ++y) {
            for (int64_t x = 0; x < width_; ++x) {
                const int32_t s = shapeAt(x, y);
                for (const auto& d : {std::make_pair(1, 0), std::make_pair(0, 1), std::make_pair(1, 1),
                                      std::make_pair(-1, 1)}) {
                    const int32_t t = shapeAt(x + d.first, y + d.second);
                    if (s >= 0 && t >= 0 && s != t) {
                        return true;
                    }
                }
            }
        }
        return false;
    }

    std::shared_ptr<slideio::Scene> scene() const {
        const Layout copy = *this;
        return makeSyntheticScene({{width_, height_, 0, 0}}, {slideio::DataType::DT_Float32},
                                  [copy](int, int64_t x, int64_t y) { return copy.pixel(x, y); });
    }
    /// The layer's anchor raster.
    AnchorSource raw() const {
        const Layout copy = *this;
        return AnchorSource([copy](int64_t x, int64_t y) { return copy.anchorAt(x, y); });
    }
    /// A selection raster holding the anchors of @p selected only.
    AnchorSource selection(std::set<int32_t> selected, DataType type = DataType::Int64) const {
        const Layout copy = *this;
        return AnchorSource(
            [copy, selected](int64_t x, int64_t y) -> int64_t {
                const int32_t shape = copy.shapeAt(x, y);
                return shape >= 0 && selected.count(shape) != 0 ? copy.anchor(shape) : -1;
            },
            type);
    }

private:
    int64_t width_;
    int64_t height_;
    std::vector<Shape> shapes_;
    std::vector<int32_t> owner_;
    std::vector<int64_t> anchors_;
};

} // namespace slideio::processor::testing_support
