// Requirements: UR-SEG-11
#include "detail/refine_pieces.hpp"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <queue>
#include <tuple>
#include <utility>
#include <vector>

namespace slideio::processor::detail {

namespace {

// A neighbour of a piece and the length of the 4-boundary they share.
struct Neighbour {
    int32_t piece;
    int64_t length;
};

// The neighbours of one piece, in increasing piece order.
using Neighbours = std::vector<Neighbour>;

Neighbours::iterator find(Neighbours& neighbours, int32_t piece) {
    return std::lower_bound(neighbours.begin(), neighbours.end(), piece,
                            [](const Neighbour& n, int32_t p) { return n.piece < p; });
}

// Adds @p length to @p piece's entry in @p neighbours, inserting it if absent.
void addBoundary(Neighbours& neighbours, int32_t piece, int64_t length) {
    const auto at = find(neighbours, piece);
    if (at != neighbours.end() && at->piece == piece) {
        at->length += length;
    } else {
        neighbours.insert(at, Neighbour{piece, length});
    }
}

// Removes @p piece's entry from @p neighbours, if present.
void removeBoundary(Neighbours& neighbours, int32_t piece) {
    const auto at = find(neighbours, piece);
    if (at != neighbours.end() && at->piece == piece) {
        neighbours.erase(at);
    }
}

// Each piece's neighbours, from every 4-adjacent pair of pixels of two pieces.
std::vector<Neighbours> neighboursOf(const int32_t* pieces, int64_t width, int64_t height, int32_t count) {
    // One (lower piece, higher piece) entry per pair of pixels.
    std::vector<std::pair<int32_t, int32_t>> pairs;
    for (int64_t y = 0; y < height; ++y) {
        for (int64_t x = 0; x < width; ++x) {
            const int32_t a = pieces[y * width + x];
            if (a == 0) {
                continue;
            }
            const int32_t right = x + 1 < width ? pieces[y * width + x + 1] : 0;
            const int32_t below = y + 1 < height ? pieces[(y + 1) * width + x] : 0;
            for (const int32_t b : {right, below}) {
                if (b != 0 && b != a) {
                    pairs.emplace_back(std::min(a, b), std::max(a, b));
                }
            }
        }
    }
    std::sort(pairs.begin(), pairs.end());
    std::vector<Neighbours> neighbours(static_cast<size_t>(count) + 1);
    for (size_t i = 0; i < pairs.size();) {
        size_t j = i;
        while (j < pairs.size() && pairs[j] == pairs[i]) {
            ++j;
        }
        const auto length = static_cast<int64_t>(j - i);
        // The pairs are sorted by lower piece, then higher: appending keeps the
        // lower piece's list in order; the higher piece's is inserted into.
        neighbours[static_cast<size_t>(pairs[i].first)].push_back(Neighbour{pairs[i].second, length});
        addBoundary(neighbours[static_cast<size_t>(pairs[i].second)], pairs[i].first, length);
        i = j;
    }
    return neighbours;
}

} // namespace

int32_t absorbSmallPieces(int32_t* pieces, int64_t width, int64_t height, int64_t minimumAreaPx) {
    const int64_t pixels = width * height;
    int32_t count = 0;
    for (int64_t i = 0; i < pixels; ++i) {
        count = std::max(count, pieces[i]);
    }
    // Each piece's area and first pixel; index 0 unused.
    std::vector<int64_t> area(static_cast<size_t>(count) + 1, 0);
    std::vector<int64_t> first(static_cast<size_t>(count) + 1, pixels);
    for (int64_t i = 0; i < pixels; ++i) {
        const auto piece = static_cast<size_t>(pieces[i]);
        if (piece > 0) {
            ++area[piece];
            first[piece] = std::min(first[piece], i);
        }
    }
    // The piece each piece was absorbed into, or itself.
    std::vector<int32_t> parent(static_cast<size_t>(count) + 1);
    for (int32_t p = 0; p <= count; ++p) {
        parent[static_cast<size_t>(p)] = p;
    }

    // The small pieces, smallest first, ties to the earlier first pixel. An
    // entry is stale once its piece is absorbed or has grown.
    using Entry = std::tuple<int64_t, int64_t, int32_t>;
    std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> small;
    for (int32_t p = 1; p <= count; ++p) {
        if (area[static_cast<size_t>(p)] < minimumAreaPx) {
            small.emplace(area[static_cast<size_t>(p)], first[static_cast<size_t>(p)], p);
        }
    }
    if (!small.empty()) {
        std::vector<Neighbours> neighbours = neighboursOf(pieces, width, height, count);
        while (!small.empty()) {
            const int64_t queuedArea = std::get<0>(small.top());
            const int32_t piece = std::get<2>(small.top());
            small.pop();
            const auto s = static_cast<size_t>(piece);
            if (parent[s] != piece || area[s] != queuedArea || neighbours[s].empty()) {
                continue; // absorbed, grown since queued, or with no neighbour to join
            }
            // The neighbour sharing the longest boundary, ties to the earlier
            // first pixel.
            const Neighbour* best = nullptr;
            for (const Neighbour& n : neighbours[s]) {
                if (best == nullptr || n.length > best->length ||
                    (n.length == best->length &&
                     first[static_cast<size_t>(n.piece)] < first[static_cast<size_t>(best->piece)])) {
                    best = &n;
                }
            }
            const int32_t into = best->piece;
            const auto t = static_cast<size_t>(into);
            // The piece's other boundaries become its target's.
            removeBoundary(neighbours[t], piece);
            for (const Neighbour& n : neighbours[s]) {
                if (n.piece != into) {
                    Neighbours& other = neighbours[static_cast<size_t>(n.piece)];
                    removeBoundary(other, piece);
                    addBoundary(other, into, n.length);
                    addBoundary(neighbours[t], n.piece, n.length);
                }
            }
            Neighbours().swap(neighbours[s]);
            parent[s] = into;
            area[t] += area[s];
            first[t] = std::min(first[t], first[s]);
            if (area[t] < minimumAreaPx) {
                small.emplace(area[t], first[t], into);
            }
        }
    }

    // The pieces left, numbered 1.. in the order their first pixel is met.
    const auto root = [&parent](int32_t p) {
        while (parent[static_cast<size_t>(p)] != p) {
            p = parent[static_cast<size_t>(p)];
        }
        return p;
    };
    std::vector<int32_t> number(static_cast<size_t>(count) + 1, 0);
    int32_t next = 0;
    for (int64_t i = 0; i < pixels; ++i) {
        if (pieces[i] == 0) {
            continue;
        }
        int32_t& n = number[static_cast<size_t>(root(pieces[i]))];
        if (n == 0) {
            n = ++next;
        }
        pieces[i] = n;
    }
    return next;
}

bool neckTestPasses(const int32_t* pieces, const float* distance, int64_t width, int64_t height,
                    double maximumNeckRatio) {
    if (maximumNeckRatio >= 1.0) {
        return true;
    }
    int32_t count = 0;
    for (int64_t i = 0; i < width * height; ++i) {
        count = std::max(count, pieces[i]);
    }
    if (count < 2) {
        return true;
    }
    // Each piece's largest distance, index 0 unused; the cut pixels' distances.
    std::vector<float> largest(static_cast<size_t>(count) + 1, 0.0f);
    std::vector<float> cut;
    const auto pieceAt = [&](int64_t x, int64_t y) {
        return x < 0 || y < 0 || x >= width || y >= height ? 0 : pieces[y * width + x];
    };
    for (int64_t y = 0; y < height; ++y) {
        for (int64_t x = 0; x < width; ++x) {
            const int32_t piece = pieces[y * width + x];
            if (piece == 0) {
                continue;
            }
            const float d = distance[y * width + x];
            float& top = largest[static_cast<size_t>(piece)];
            top = std::max(top, d);
            for (const int32_t other : {pieceAt(x - 1, y), pieceAt(x + 1, y), pieceAt(x, y - 1), pieceAt(x, y + 1)}) {
                if (other != 0 && other != piece) {
                    cut.push_back(d);
                    break;
                }
            }
        }
    }
    if (cut.empty()) {
        return true; // no two pieces touch
    }
    float narrowest = largest[1];
    for (int32_t p = 2; p <= count; ++p) {
        narrowest = std::min(narrowest, largest[static_cast<size_t>(p)]);
    }
    const size_t middle = cut.size() / 2;
    const auto at = cut.begin() + static_cast<std::ptrdiff_t>(middle);
    std::nth_element(cut.begin(), at, cut.end());
    double median = *at;
    if (cut.size() % 2 == 0) {
        median = (median + static_cast<double>(*std::max_element(cut.begin(), at))) / 2.0;
    }
    return 2.0 * median <= maximumNeckRatio * (2.0 * static_cast<double>(narrowest));
}

} // namespace slideio::processor::detail
