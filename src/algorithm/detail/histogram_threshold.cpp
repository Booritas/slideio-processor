// Requirements: UR-PIX-5, UR-QA-3, UR-EXE-1, UR-ALG-6, UR-ALG-8
#include "histogram_threshold.hpp"

#include <slideio/processor/core/error.hpp>

#include "working_set.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace slideio::processor::detail {

namespace {

constexpr const char* const kDirectionSpellings[] = {"Above", "Below"};
constexpr int64_t kMaxBinCount = 1048576;
// The bins of a 16-bit type binned one bin per value.
constexpr int64_t kMaxPerValueBinCount = 65536;
// A new channel's map node, Histogram64 and histogram state (160 bytes under
// MSVC), whatever the number of channels; see workingSetBytesPerTile().
constexpr int64_t kBookkeepingBytes = 256;

} // namespace

namespace {

bool hasKey(const OperationParameters& parameters, const char* key) {
    for (int32_t i = 0; i < parameters.count(); ++i) {
        if (std::strcmp(parameters.keyAt(i), key) == 0) {
            return true;
        }
    }
    return false;
}

} // namespace

HistogramRange readHistogramRange(BagReader& bag, const OperationParameters& parameters) {
    HistogramRange range;
    const bool hasMinimum = hasKey(parameters, "histogramMinimum");
    const bool hasMaximum = hasKey(parameters, "histogramMaximum");
    const bool hasBinCount = hasKey(parameters, "binCount");
    range.minimum = bag.getDouble("histogramMinimum", 0.0);
    range.maximum = bag.getDouble("histogramMaximum", 0.0);
    range.binCount = bag.getInt("binCount", range.binCount);
    if (hasMinimum != hasMaximum) {
        bag.throwBadValue(hasMinimum ? "histogramMaximum" : "histogramMinimum",
                          "must be given together with the other end of the histogram range");
    }
    if (hasBinCount && !hasMinimum) {
        bag.throwBadValue("binCount", "needs 'histogramMinimum' and 'histogramMaximum'");
    }
    range.given = hasMinimum;
    return range;
}

// Otsu over bin indices. Counts are exact 64-bit integers; the class sums are
// formed in double in ascending bin order.
int64_t otsuThresholdBin(const std::vector<int64_t>& counts) {
    const auto n = static_cast<int32_t>(counts.size());
    int64_t total = 0;
    double sumAll = 0.0;
    for (int32_t i = 0; i < n; ++i) {
        const int64_t c = counts[static_cast<size_t>(i)];
        total += c;
        sumAll += static_cast<double>(i) * static_cast<double>(c);
    }
    int64_t best = -1;
    double bestValue = -1.0;
    int64_t c0 = 0;
    double s0 = 0.0;
    for (int32_t k = 0; k <= n - 2; ++k) {
        const int64_t c = counts[static_cast<size_t>(k)];
        c0 += c;
        s0 += static_cast<double>(k) * static_cast<double>(c);
        const int64_t c1 = total - c0;
        if (c0 == 0 || c1 == 0) {
            continue;
        }
        const double w0 = static_cast<double>(c0) / static_cast<double>(total);
        const double w1 = static_cast<double>(c1) / static_cast<double>(total);
        const double d = s0 / static_cast<double>(c0) - (sumAll - s0) / static_cast<double>(c1);
        const double value = w0 * w1 * d * d;
        if (value > bestValue) {
            bestValue = value;
            best = k;
        }
    }
    if (best < 0) {
        // A single non-empty bin: no split has two non-empty classes.
        for (int32_t i = n - 1; i >= 0; --i) {
            if (counts[static_cast<size_t>(i)] != 0) {
                best = i;
                break;
            }
        }
    }
    return best;
}

HistogramThresholdOperation::HistogramThresholdOperation(const char* name, ThresholdDirection direction,
                                                         const HistogramRange& range)
    : name_(name), direction_(direction), hasRange_(range.given), minimum_(range.minimum), maximum_(range.maximum) {
    if (direction != ThresholdDirection::Above && direction != ThresholdDirection::Below) {
        fail("parameter 'direction' is not a ThresholdDirection");
    }
    parameters_.setString("direction", kDirectionSpellings[static_cast<int32_t>(direction)]);
    if (range.given) {
        if (!std::isfinite(range.minimum)) {
            fail("parameter 'histogramMinimum' must be finite");
        }
        if (!std::isfinite(range.maximum)) {
            fail("parameter 'histogramMaximum' must be finite");
        }
        if (!(range.minimum < range.maximum)) {
            fail("parameter 'histogramMinimum' must be less than 'histogramMaximum'");
        }
        if (!std::isfinite(range.maximum - range.minimum)) {
            fail("parameters 'histogramMinimum' and 'histogramMaximum' span more than a double can hold");
        }
        if (range.binCount < 2 || range.binCount > kMaxBinCount) {
            fail("parameter 'binCount' must be from 2 to 1048576");
        }
        binCount_ = static_cast<int32_t>(range.binCount);
        parameters_.setDouble("histogramMinimum", range.minimum)
            .setDouble("histogramMaximum", range.maximum)
            .setInt("binCount", range.binCount);
    }
}

void HistogramThresholdOperation::fail(const std::string& problem) const {
    throw InvalidArgumentError((std::string(name_) + ": " + problem).c_str());
}

// accumulate() packs the tile's admitted samples into one row: at most
// 8 bytes per pixel, the widest sample type. apply() allocates nothing.
int64_t HistogramThresholdOperation::workingSetBytesPerLevelPixel() const {
    return 8;
}

// One accumulate() call creates at most one channel's histogram, 8 bytes
// per bin, while Histogram64::accumulate counts into a local copy of
// 8 bytes per bin; without a range the largest per-value histogram has
// 65536 bins. Then the allocator's overhead on the packed row and the
// local copy, and kBookkeepingBytes for the channel's map node, its
// Histogram64 and that histogram's state. The check that a tile's
// channels are distinct allocates nothing.
int64_t HistogramThresholdOperation::workingSetBytesPerTile() const {
    const int64_t bins = hasRange_ ? binCount_ : kMaxPerValueBinCount;
    return bins * 16 + 2 * kAllocatorBlockOverhead + kBookkeepingBytes;
}

// What an instance holds between calls, whatever the tiles it has counted
// or combined: per channel, one histogram of 8 bytes per bin (the largest,
// 65536 bins, when there is no range; the same bound as the per-tile
// figure), the allocator's overhead on its bin array, and
// kBookkeepingBytes for the channel's map node, its Histogram64 and that
// histogram's state. A tile of planeCount planes has at most planeCount
// channels, and combining adds a channel only when it is new. Then the
// instance itself: its object, then kBookkeepingBytes for the parameter
// bag's entries and kBookkeepingBytes for the control block it is made in
// and the allocator's overhead on each of those blocks. Then whatever a
// subclass's thresholdBin() allocates (finaliseScratchBytes()).
int64_t HistogramThresholdOperation::accumulatedStateBytes(int32_t planeCount) const {
    const int64_t bins = hasRange_ ? binCount_ : kMaxPerValueBinCount;
    const int64_t perChannel = bins * 8 + kBookkeepingBytes + kAllocatorBlockOverhead;
    return std::max<int64_t>(planeCount, 0) * perChannel + static_cast<int64_t>(sizeof(HistogramThresholdOperation)) +
           2 * kBookkeepingBytes + finaliseScratchBytes();
}

void HistogramThresholdOperation::accumulate(const OperationContext& context) {
    const BlockView& in = context.input();
    const Rect64 tile = context.tileRectAtLevel();
    const Rect64 haloRect = context.haloRectAtLevel();
    const RasterMask* mask = context.mask();
    requireDistinctChannels(in);
    // The framework hands a PerChannel operation one plane per call, so the
    // channels of a tile are gathered across the calls for that tile rect:
    // each channel's state records the tile it was last counted for, so
    // the check allocates nothing however many channels there are.
    if (!sameRect(tile, countedTile_)) {
        countedTile_ = tile;
        ++tileSerial_;
    }
    for (int32_t plane = 0; plane < in.planeCount(); ++plane) {
        const int32_t channel = in.planeSourceChannel(plane);
        const auto found = channels_.find(channel);
        if (found != channels_.end() && found->second.countedInTile == tileSerial_) {
            failRepeatedChannel(channel);
        }
    }
    for (int32_t plane = 0; plane < in.planeCount(); ++plane) {
        ChannelState& state = stateFor(in.planeSourceChannel(plane), in.planeType(plane));
        state.countedInTile = tileSerial_;
        accumulatePlane(in, plane, tile, haloRect, mask, state);
    }
}

void HistogramThresholdOperation::combine(const Operation& other) {
    const auto* o = dynamic_cast<const HistogramThresholdOperation*>(&other);
    if (o == nullptr || std::strcmp(o->name(), name()) != 0) {
        fail("cannot combine with an operation of another kind");
    }
    for (const auto& entry : o->channels_) {
        const ChannelState& theirs = entry.second;
        auto found = channels_.find(entry.first);
        if (found == channels_.end()) {
            ChannelState copy;
            copy.type = theirs.type;
            copy.shape = theirs.shape;
            copy.histogram = std::make_unique<Histogram64>(*theirs.histogram);
            channels_.emplace(entry.first, std::move(copy));
            continue;
        }
        ChannelState& ours = found->second;
        if (!(ours.shape == theirs.shape) || ours.type != theirs.type) {
            fail("cannot combine histograms of different shapes for channel " + std::to_string(entry.first));
        }
        ours.histogram->combine(*theirs.histogram);
    }
}

void HistogramThresholdOperation::finalizeAccumulation() {
    for (auto& entry : channels_) {
        finalizeChannel(entry.second);
    }
}

void HistogramThresholdOperation::apply(OperationContext& context) {
    const BlockView& in = context.input();
    BlockView& out = context.output();
    if (out.planeCount() != in.planeCount()) {
        throw InternalError((std::string(name_) + ": the output has " + std::to_string(out.planeCount()) +
                             " planes for " + std::to_string(in.planeCount()) + " input planes")
                                .c_str());
    }
    requireDistinctChannels(in);
    const Rect64 tile = context.tileRectAtLevel();
    const Rect64 haloRect = context.haloRectAtLevel();
    const int64_t offsetX = tile.x - haloRect.x;
    const int64_t offsetY = tile.y - haloRect.y;
    for (int32_t plane = 0; plane < in.planeCount(); ++plane) {
        if (out.planeType(plane) != DataType::Byte) {
            throw InternalError(
                (std::string(name_) + ": output plane " + std::to_string(plane) + " is not Byte").c_str());
        }
        const DataType type = in.planeType(plane);
        if (dataTypeSizeBytes(type) <= 0) {
            throw UnsupportedDataTypeError(
                (std::string(name_) + ": input plane " + std::to_string(plane) + " has an unsupported type").c_str(),
                type, supportedTypes());
        }
        const auto found = channels_.find(in.planeSourceChannel(plane));
        const ChannelState* state = found == channels_.end() ? nullptr : &found->second;
        const auto* inBase = static_cast<const unsigned char*>(in.planeData(plane));
        auto* outBase = static_cast<unsigned char*>(out.planeData(plane));
        for (int64_t y = 0; y < out.height(); ++y) {
            unsigned char* outRow = outBase + y * out.planeRowStrideBytes(plane);
            if (state == nullptr || !state->counted || state->type != type) {
                // A channel that counted nothing is background throughout.
                std::memset(outRow, 0, static_cast<size_t>(out.width()));
                continue;
            }
            const unsigned char* inRow = inBase + (y + offsetY) * in.planeRowStrideBytes(plane);
            for (int64_t x = 0; x < out.width(); ++x) {
                outRow[x] = isForeground(*state, readSample(inRow, x + offsetX, type)) ? 255 : 0;
            }
        }
    }
}

// One histogram per source channel can count only one plane of each channel:
// a Joint operation that writes several planes from one source channel, as
// a conversion from grey to HSV does, gives them all that channel.
void HistogramThresholdOperation::failRepeatedChannel(int32_t channel) const {
    fail("input planes repeat source channel " + std::to_string(channel) +
         "; the planes' source channels must be distinct");
}

void HistogramThresholdOperation::requireDistinctChannels(const BlockView& in) const {
    for (int32_t plane = 1; plane < in.planeCount(); ++plane) {
        for (int32_t earlier = 0; earlier < plane; ++earlier) {
            if (in.planeSourceChannel(earlier) == in.planeSourceChannel(plane)) {
                failRepeatedChannel(in.planeSourceChannel(plane));
            }
        }
    }
}

// The channel's state, created with its bin shape on first sight.
ChannelState& HistogramThresholdOperation::stateFor(int32_t channel, DataType type) {
    auto found = channels_.find(channel);
    if (found != channels_.end()) {
        if (found->second.type != type) {
            fail("channel " + std::to_string(channel) + " changed type between planes");
        }
        return found->second;
    }
    ChannelState state;
    state.type = type;
    state.shape = shapeFor(type);
    state.histogram =
        std::make_unique<Histogram64>(state.shape.binCount, state.shape.minValue, state.shape.maxValue);
    return channels_.emplace(channel, std::move(state)).first->second;
}

BinShape HistogramThresholdOperation::shapeFor(DataType type) const {
    BinShape shape;
    if (hasRange_) {
        shape.binCount = binCount_;
        shape.minValue = minimum_;
        shape.maxValue = maximum_;
        return shape;
    }
    int64_t typeMinimum = 0;
    int32_t bins = 0;
    switch (type) {
    case DataType::Byte: bins = 256; typeMinimum = 0; break;
    case DataType::Int8: bins = 256; typeMinimum = -128; break;
    case DataType::UInt16: bins = 65536; typeMinimum = 0; break;
    case DataType::Int16: bins = 65536; typeMinimum = -32768; break;
    default:
        fail(std::string("a ") + dataTypeName(type) +
             " input needs the parameters 'histogramMinimum' and 'histogramMaximum'; only Byte, Int8, UInt16 "
             "and Int16 are binned one bin per value without them");
    }
    shape.perValue = true;
    shape.typeMinimum = typeMinimum;
    shape.binCount = bins;
    shape.minValue = static_cast<double>(typeMinimum);
    shape.maxValue = static_cast<double>(typeMinimum + bins);
    return shape;
}

// Packs the samples of the tile rect that the mask admits into one row and
// lets the channel's Histogram64 bin them.
void HistogramThresholdOperation::accumulatePlane(const BlockView& in, int32_t plane, const Rect64& tile,
                                                  const Rect64& haloRect, const RasterMask* mask,
                                                  ChannelState& state) {
    const DataType type = in.planeType(plane);
    const int64_t size = dataTypeSizeBytes(type);
    const int64_t offsetX = tile.x - haloRect.x;
    const int64_t offsetY = tile.y - haloRect.y;
    const auto* base = static_cast<const unsigned char*>(in.planeData(plane));
    std::vector<unsigned char> packed;
    packed.reserve(static_cast<size_t>(tile.width * tile.height * size));
    for (int64_t y = 0; y < tile.height; ++y) {
        const unsigned char* row = base + (y + offsetY) * in.planeRowStrideBytes(plane) + offsetX * size;
        if (mask == nullptr) {
            packed.insert(packed.end(), row, row + tile.width * size);
            continue;
        }
        for (int64_t x = 0; x < tile.width; ++x) {
            if (mask->test(Point64{tile.x + x, tile.y + y})) {
                packed.insert(packed.end(), row + x * size, row + (x + 1) * size);
            }
        }
    }
    const auto count = static_cast<int64_t>(packed.size()) / size;
    if (count == 0) {
        return;
    }
    BlockPlane packedPlane{packed.data(), type, count * size, in.planeSourceChannel(plane)};
    const BlockView view(count, 1, Rect64{0, 0, count, 1}, 0, &packedPlane, 1);
    state.histogram->accumulate(view, 0);
}

// The channel's counts as exact 64-bit integers, then the subclass's rule.
void HistogramThresholdOperation::finalizeChannel(ChannelState& state) const {
    const int32_t n = state.shape.binCount;
    std::vector<int64_t> counts(static_cast<size_t>(n));
    int64_t total = 0;
    for (int32_t i = 0; i < n; ++i) {
        const int64_t c = state.histogram->bin(i);
        counts[static_cast<size_t>(i)] = c;
        total += c;
    }
    state.counted = total != 0;
    if (!state.counted) {
        return;
    }
    state.thresholdBin = thresholdBin(counts);
}

// The sample's bin, as Histogram64 bins it: -1 below the range and binCount
// above it; false (background) for NaN.
bool HistogramThresholdOperation::isForeground(const ChannelState& state, const Sample& sample) const {
    const BinShape& shape = state.shape;
    int64_t bin = 0;
    if (shape.perValue) {
        bin = sample.s - shape.typeMinimum;
    } else {
        double v = 0.0;
        switch (sample.kind) {
        case Sample::Kind::Signed: v = static_cast<double>(sample.s); break;
        case Sample::Kind::Unsigned: v = static_cast<double>(sample.u); break;
        case Sample::Kind::Float: v = sample.f; break;
        }
        if (std::isnan(v)) {
            return false;
        }
        if (v < shape.minValue) {
            bin = -1;
        } else if (v > shape.maxValue) {
            bin = shape.binCount;
        } else {
            const double range = shape.maxValue - shape.minValue;
            bin = static_cast<int64_t>(std::floor((v - shape.minValue) / range * shape.binCount));
            if (bin >= shape.binCount) {
                bin = shape.binCount - 1;
            }
            if (bin < 0) {
                bin = 0;
            }
        }
    }
    return direction_ == ThresholdDirection::Above ? bin > state.thresholdBin : bin <= state.thresholdBin;
}

} // namespace slideio::processor::detail
