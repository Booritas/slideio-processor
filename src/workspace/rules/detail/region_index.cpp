// Requirements: UR-SPA-2
#include "region_index.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace slideio::processor::detail {

namespace {

constexpr double kInfinity = std::numeric_limits<double>::infinity();

// A closed box.
struct Box {
    double x0;
    double y0;
    double x1;
    double y1;
};

Box boxOf(const OutlineEdge& e) {
    return {std::min(e.p.x, e.q.x), std::min(e.p.y, e.q.y), std::max(e.p.x, e.q.x),
            std::max(e.p.y, e.q.y)};
}

// The gap between two boxes on each axis; 0 where they overlap or touch.
double gapX(const Box& a, const Box& b) { return std::max({0.0, b.x0 - a.x1, a.x0 - b.x1}); }
double gapY(const Box& a, const Box& b) { return std::max({0.0, b.y0 - a.y1, a.y0 - b.y1}); }

double squaredNorm(double dx, double dy) { return dx * dx + dy * dy; }

// The cell of an offset from the grid's origin, the cells before the first and after the last
// taken as those two.
size_t cellAt(double offset, double cellSize, size_t count) {
    const double cell = std::floor(offset / cellSize);
    if (!(cell > 0.0)) {
        return 0;
    }
    return cell >= static_cast<double>(count) ? count - 1 : static_cast<size_t>(cell);
}

} // namespace

RegionIndex::RegionIndex(const Polygon& region)
    : box_(region.boundingBox()), segments_(outlineEdges(region)) {
    if (segments_.empty()) {
        return;
    }
    const double width = static_cast<double>(box_.width);
    const double height = static_cast<double>(box_.height);
    const double budget = std::max(4.0, static_cast<double>(segments_.size()));
    cellSize_ =
        std::max(1.0, std::ceil(region.perimeter() / static_cast<double>(segments_.size())));
    // The box is closed: a vertex on its right side needs a column too, hence the + 1.
    const auto cellsAlong = [this](double extent) { return std::floor(extent / cellSize_) + 1.0; };
    while (cellsAlong(width) * cellsAlong(height) > budget) {
        cellSize_ *= 2.0;
    }
    columns_ = static_cast<size_t>(cellsAlong(width));
    rows_ = static_cast<size_t>(cellsAlong(height));

    // Two passes over the segments: the length of every list, then the lists.
    const auto forEachCell = [this](const OutlineEdge& segment, const auto& visit) {
        const Box box = boxOf(segment);
        const size_t lastRow = rowOf(box.y1);
        const size_t lastColumn = columnOf(box.x1);
        for (size_t row = rowOf(box.y0); row <= lastRow; ++row) {
            for (size_t column = columnOf(box.x0); column <= lastColumn; ++column) {
                visit(row * columns_ + column);
            }
        }
    };
    starts_.assign(columns_ * rows_ + 1, 0);
    for (const OutlineEdge& segment : segments_) {
        forEachCell(segment, [this](size_t cell) { ++starts_[cell + 1]; });
    }
    for (size_t cell = 1; cell < starts_.size(); ++cell) {
        starts_[cell] += starts_[cell - 1];
    }
    listed_.resize(starts_.back());
    std::vector<size_t> next(starts_.begin(), starts_.end() - 1);
    for (size_t i = 0; i < segments_.size(); ++i) {
        forEachCell(segments_[i], [this, &next, i](size_t cell) { listed_[next[cell]++] = i; });
    }
}

size_t RegionIndex::columnOf(double x) const {
    return cellAt(x - static_cast<double>(box_.x), cellSize_, columns_);
}

size_t RegionIndex::rowOf(double y) const {
    return cellAt(y - static_cast<double>(box_.y), cellSize_, rows_);
}

double RegionIndex::nearest(const OutlineEdge* edges, size_t count) const {
    if (segments_.empty() || count == 0) {
        return kInfinity;
    }
    Box query = boxOf(edges[0]);
    for (size_t i = 1; i < count; ++i) {
        const Box box = boxOf(edges[i]);
        query = {std::min(query.x0, box.x0), std::min(query.y0, box.y0),
                 std::max(query.x1, box.x1), std::max(query.y1, box.y1)};
    }

    double best = kInfinity; // squared
    // The cells of one row from column first to column last: their lists are contiguous.
    const auto visit = [&](size_t row, size_t first, size_t last) {
        const size_t end = starts_[row * columns_ + last + 1];
        for (size_t k = starts_[row * columns_ + first]; k < end; ++k) {
            const OutlineEdge& segment = segments_[listed_[k]];
            const Box box = boxOf(segment);
            if (squaredNorm(gapX(query, box), gapY(query, box)) >= best) {
                continue;
            }
            for (size_t i = 0; i < count; ++i) {
                best = std::min(best, squaredEdgeDistance(edges[i], segment));
            }
        }
    };

    // The visited cells are a block, at first those the query box touches, or the nearest
    // ones when it is outside the grid.
    size_t left = columnOf(query.x0);
    size_t right = columnOf(query.x1);
    size_t top = rowOf(query.y0);
    size_t bottom = rowOf(query.y1);
    for (size_t row = top; row <= bottom; ++row) {
        visit(row, left, right);
    }

    const double originX = static_cast<double>(box_.x);
    const double originY = static_cast<double>(box_.y);
    const Box grid{originX, originY, originX + static_cast<double>(box_.width),
                   originY + static_cast<double>(box_.height)};
    const double outsideX = gapX(query, grid);
    const double outsideY = gapY(query, grid);
    while (best > 0.0) {
        // A segment not listed in the block is wholly beyond one of its sides, and inside the
        // region's box: the nearest side with cells beyond it bounds its distance from below.
        double bound = kInfinity; // squared
        if (left > 0) {
            const double line = originX + static_cast<double>(left) * cellSize_;
            bound = std::min(bound, squaredNorm(std::max(0.0, query.x0 - line), outsideY));
        }
        if (right + 1 < columns_) {
            const double line = originX + static_cast<double>(right + 1) * cellSize_;
            bound = std::min(bound, squaredNorm(std::max(0.0, line - query.x1), outsideY));
        }
        if (top > 0) {
            const double line = originY + static_cast<double>(top) * cellSize_;
            bound = std::min(bound, squaredNorm(outsideX, std::max(0.0, query.y0 - line)));
        }
        if (bottom + 1 < rows_) {
            const double line = originY + static_cast<double>(bottom + 1) * cellSize_;
            bound = std::min(bound, squaredNorm(outsideX, std::max(0.0, line - query.y1)));
        }
        if (bound >= best || bound == kInfinity) { // infinite when every cell was visited
            break;
        }
        // One ring of cells more, cut at the grid's sides.
        const size_t newLeft = left > 0 ? left - 1 : left;
        const size_t newRight = right + 1 < columns_ ? right + 1 : right;
        if (top > 0) {
            visit(top - 1, newLeft, newRight);
        }
        if (bottom + 1 < rows_) {
            visit(bottom + 1, newLeft, newRight);
        }
        for (size_t row = top; row <= bottom; ++row) {
            if (newLeft < left) {
                visit(row, newLeft, newLeft);
            }
            if (newRight > right) {
                visit(row, newRight, newRight);
            }
        }
        left = newLeft;
        right = newRight;
        top = top > 0 ? top - 1 : top;
        bottom = bottom + 1 < rows_ ? bottom + 1 : bottom;
    }
    return std::sqrt(best);
}

double outlineDistance(const Polygon& a, const RegionIndex& b) {
    const std::vector<OutlineEdge> edges = outlineEdges(a);
    return b.nearest(edges.data(), edges.size());
}

double pointDistance(double x, double y, const RegionIndex& b) {
    const OutlineEdge point{{x, y}, {x, y}};
    return b.nearest(&point, 1);
}

} // namespace slideio::processor::detail
