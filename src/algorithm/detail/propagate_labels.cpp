// Requirements: UR-SEG-16
#include "detail/propagate_labels.hpp"

#include <slideio/processor/core/error.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace slideio::processor::detail {

namespace {

[[noreturn]] void throwInvalid(const char* operationName, const std::string& problem) {
    throw InvalidArgumentError((std::string(operationName) + ": propagateLabels: " + problem).c_str());
}

// A binary min-heap of pixels ordered by (cost, anchor), with each pixel's place in
// it, so a pixel is queued once and moves up when its pair improves. The anchor is
// the pixel's entry in the caller's labels, read while the pixel is queued. The
// storage for every pixel is taken at once: nothing grows while the labels spread.
class PixelHeap {
public:
    PixelHeap(size_t pixels, const int64_t* labels) : labels_(labels), entries_(pixels), places_(pixels, kNone) {}

    bool empty() const { return size_ == 0; }

    // Whether the pair is better than the one the pixel is queued with, if it is.
    bool improves(uint32_t pixel, double cost, int64_t anchor) const {
        const uint32_t place = places_[pixel];
        if (place == kNone) {
            return true;
        }
        const double queued = entries_[place].cost;
        return cost < queued || (cost == queued && anchor < labels_[pixel]);
    }

    // Queues the pixel, or moves it up, at a pair that improves on its own; the
    // caller has written the anchor to its labels.
    void offer(uint32_t pixel, double cost) {
        uint32_t place = places_[pixel];
        if (place == kNone) {
            place = size_++;
        }
        const Entry entry{cost, pixel};
        while (place > 0) {
            const uint32_t parent = (place - 1) / 2;
            if (!before(entry, entries_[parent])) {
                break;
            }
            put(place, entries_[parent]);
            place = parent;
        }
        put(place, entry);
    }

    // Removes the least pixel, and returns it with its cost.
    std::pair<uint32_t, double> pop() {
        const Entry least = entries_[0];
        places_[least.pixel] = kNone;
        --size_;
        if (size_ > 0) {
            const Entry moved = entries_[size_];
            size_t place = 0;
            for (;;) {
                size_t child = 2 * place + 1;
                if (child >= size_) {
                    break;
                }
                if (child + 1 < size_ && before(entries_[child + 1], entries_[child])) {
                    ++child;
                }
                if (!before(entries_[child], moved)) {
                    break;
                }
                put(static_cast<uint32_t>(place), entries_[child]);
                place = child;
            }
            put(static_cast<uint32_t>(place), moved);
        }
        return {least.pixel, least.cost};
    }

private:
    struct Entry {
        double cost;
        uint32_t pixel;
    };

    static constexpr uint32_t kNone = std::numeric_limits<uint32_t>::max();

    bool before(const Entry& a, const Entry& b) const {
        return a.cost < b.cost || (a.cost == b.cost && labels_[a.pixel] < labels_[b.pixel]);
    }

    void put(uint32_t place, const Entry& entry) {
        entries_[place] = entry;
        places_[entry.pixel] = place;
    }

    const int64_t* labels_;
    std::vector<Entry> entries_;
    std::vector<uint32_t> places_;
    uint32_t size_ = 0;
};

} // namespace

// Dijkstra's algorithm from every seed pixel at once, over the pairs (cost, anchor)
// in lexicographic order. A step never lowers the cost, so pixels settle in ascending
// cost, and each takes the least pair its settled neighbours offer: their cost plus
// the step's, in floating point, with their anchor. That is a rule of the
// neighbourhood alone, whatever the order the seeds were queued in and, given a halo
// of the maximum, wherever the raster was cut. Costs above the maximum are not queued,
// and no path through one can come back under it.
void propagateLabels(const char* operationName, const int64_t* seeds, const uint8_t* blocked,
                     const double* plane, int64_t width, int64_t height, double weight, double ceiling,
                     double maximum, int64_t* labels) {
    if (operationName == nullptr) {
        throw InvalidArgumentError("propagateLabels: the operation name is null");
    }
    if (seeds == nullptr || blocked == nullptr || plane == nullptr || labels == nullptr) {
        throwInvalid(operationName, "a buffer is null");
    }
    // Pixels are held as uint32, whose largest value stands for none.
    constexpr int64_t kMaximumPixels = std::numeric_limits<uint32_t>::max();
    if (width <= 0 || height <= 0 || width > kMaximumPixels / height) {
        throwInvalid(operationName, "the raster size is out of range");
    }
    if (!std::isfinite(weight) || weight < 0.0) {
        throwInvalid(operationName, "the weight must be finite and not negative");
    }
    if (std::isnan(ceiling) || ceiling == -std::numeric_limits<double>::infinity()) {
        throwInvalid(operationName, "the ceiling must be finite or plus infinity");
    }
    if (!std::isfinite(maximum) || maximum <= 0.0) {
        throwInvalid(operationName, "the maximum must be finite and above 0");
    }

    const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height);
    std::copy(seeds, seeds + count, labels);
    // 1 for a pixel that takes no label any more: a blocked one, or a settled one.
    std::vector<uint8_t> closed(count);
    PixelHeap heap(count, labels);
    for (size_t i = 0; i < count; ++i) {
        if (seeds[i] != -1) {
            heap.offer(static_cast<uint32_t>(i), 0.0);
        } else {
            closed[i] = blocked[i] != 0 || !std::isfinite(plane[i]) ? 1 : 0;
        }
    }

    const double diagonal = std::sqrt(2.0);
    // Without a weight no difference is taken: one that overflowed would give 0 times infinity, NaN.
    const bool weighted = weight > 0.0;
    while (!heap.empty()) {
        const auto [pixel, cost] = heap.pop();
        closed[pixel] = 1;
        const int64_t anchor = labels[pixel];
        // The ceiling is applied here and to the neighbour below, for the cost alone:
        // what is closed was judged on the samples themselves.
        const double sample = std::min(plane[pixel], ceiling);
        // A seed's own sample is not compared: the step out of it costs its length.
        // Past the seeds both samples are finite: a non-seed whose sample is not was closed at
        // the start, and every seed, at cost 0, is closed before the first non-seed is popped.
        const bool differs = weighted && seeds[pixel] == -1;
        const int64_t x = static_cast<int64_t>(pixel) % width;
        const int64_t y = static_cast<int64_t>(pixel) / width;
        const int64_t lastX = std::min(x + 1, width - 1);
        const int64_t lastY = std::min(y + 1, height - 1);
        for (int64_t ny = std::max<int64_t>(y - 1, 0); ny <= lastY; ++ny) {
            for (int64_t nx = std::max<int64_t>(x - 1, 0); nx <= lastX; ++nx) {
                const size_t next = static_cast<size_t>(ny * width + nx);
                if (closed[next] != 0) { // the pixel itself among them
                    continue;
                }
                const double dd = nx != x && ny != y ? diagonal : 1.0;
                const double di = differs ? std::min(plane[next], ceiling) - sample : 0.0;
                const double candidate = cost + std::sqrt(dd * dd + (weight * di) * (weight * di));
                const auto nextPixel = static_cast<uint32_t>(next);
                if (candidate <= maximum && heap.improves(nextPixel, candidate, anchor)) {
                    labels[next] = anchor;
                    heap.offer(nextPixel, candidate);
                }
            }
        }
    }
}

} // namespace slideio::processor::detail
