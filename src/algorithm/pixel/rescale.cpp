// Requirements: UR-PIX-11, UR-QA-3, UR-EXE-1, UR-ALG-6, UR-ALG-8, UR-ALG-9
#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/data_type.hpp>
#include <slideio/processor/core/error.hpp>
#include <slideio/processor/pipeline/reduction.hpp>

#include "detail/bag.hpp"
#include "detail/builtin_factory.hpp"
#include "detail/builtin_operations.hpp"
#include "detail/common_parameters.hpp"
#include "detail/histogram_threshold.hpp"
#include "detail/sample_codec.hpp"
#include "detail/working_set.hpp"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace slideio::processor {

namespace {

constexpr const char* kName = "pixel.rescale";
// The bins of a 16-bit type binned one bin per value, the most without a range.
constexpr int64_t kMaxPerValueBinCount = 65536;
// A new channel's map node, its reduction and that reduction's state, bins
// apart, whatever the number of channels.
constexpr int64_t kBookkeepingBytes = 256;

enum class RescaleMode : int32_t { MinMax, Percentile, Fixed };
constexpr const char* const kModeSpellings[] = {"MinMax", "Percentile", "Fixed"};
constexpr int32_t kModeCount = 3;

enum class RescaleOutput : int32_t { Same, Float32, Float64 };
constexpr const char* const kOutputSpellings[] = {"Same", "Float32", "Float64"};
constexpr int32_t kOutputCount = 3;

struct RescaleParameters {
    RescaleMode mode = RescaleMode::MinMax;
    double lowPercentile = 1.0;
    double highPercentile = 99.0;
    std::optional<double> inputLow;
    std::optional<double> inputHigh;
    double outputLow = 0.0;
    double outputHigh = 1.0;
    RescaleOutput outputType = RescaleOutput::Float32;
    bool clip = true;
    detail::HistogramRange histogram;
};

[[noreturn]] void fail(const std::string& problem) {
    throw InvalidArgumentError((std::string(kName) + ": " + problem).c_str());
}

[[noreturn]] void internal(const std::string& problem) {
    throw InternalError((std::string(kName) + ": " + problem).c_str());
}

// The input range mapped onto the output range; one without low < high maps
// every sample to outputLow.
struct InputRange {
    double low = 0.0;
    double high = 0.0;
};

// One source channel: what the pass gathers and, once finalised, its range.
struct ChannelState {
    DataType type = DataType::Unknown;
    std::unique_ptr<Reduction> reduction; // a MinMax or a Histogram64, by the mode
    Rect64 countedTile{0, 0, -1, -1};     // the tile last counted
    InputRange range;
};

bool sameRect(const Rect64& a, const Rect64& b) {
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}

class RescaleOperation : public Operation {
public:
    explicit RescaleOperation(const RescaleParameters& settings) : settings_(settings) {
        requireValid();
        parameters_.setString("mode", kModeSpellings[static_cast<int32_t>(settings_.mode)])
            .setDouble("lowPercentile", settings_.lowPercentile)
            .setDouble("highPercentile", settings_.highPercentile)
            .setDouble("outputLow", settings_.outputLow)
            .setDouble("outputHigh", settings_.outputHigh)
            .setString("outputType", kOutputSpellings[static_cast<int32_t>(settings_.outputType)])
            .setBool("clip", settings_.clip);
        if (settings_.inputLow) {
            parameters_.setDouble("inputLow", *settings_.inputLow);
        }
        if (settings_.inputHigh) {
            parameters_.setDouble("inputHigh", *settings_.inputHigh);
        }
        if (settings_.histogram.given) {
            parameters_.setDouble("histogramMinimum", settings_.histogram.minimum)
                .setDouble("histogramMaximum", settings_.histogram.maximum)
                .setInt("binCount", settings_.histogram.binCount);
        }
    }

    const char* name() const override { return kName; }
    ChannelArity arity() const override { return ChannelArity::PerChannel; }
    bool requiresUniformTypes() const override { return false; }
    DataTypeSet supportedTypes() const override { return DataTypeSet::all(); }
    Halo halo() const override { return Halo::none(); }
    DataType outputType(DataType input) const override {
        switch (settings_.outputType) {
        case RescaleOutput::Float32: return DataType::Float32;
        case RescaleOutput::Float64: return DataType::Float64;
        case RescaleOutput::Same:
        default: return input;
        }
    }
    const OperationParameters& parameters() const override { return parameters_; }
    bool needsGlobalContext() const override { return settings_.mode != RescaleMode::Fixed; }

    // accumulate() packs the tile's admitted samples into one row: at most
    // 8 bytes per pixel, the widest sample type. apply() allocates nothing.
    int64_t workingSetBytesPerLevelPixel() const override { return needsGlobalContext() ? 8 : 0; }

    // One accumulate() call creates at most one channel, whose histogram takes
    // 8 bytes per bin, while Histogram64::accumulate counts into a local copy
    // of as many; then the allocator's overhead on the packed row and that copy.
    int64_t workingSetBytesPerTile() const override {
        return needsGlobalContext() ? binBytes() * 2 + 2 * detail::kAllocatorBlockOverhead + kBookkeepingBytes : 0;
    }

    // Per channel its bins, the allocator's overhead on them and
    // kBookkeepingBytes; then the instance itself, its parameter bag's entries,
    // and kBookkeepingBytes for the bag and the control block the instance is
    // made in. Finalising allocates nothing.
    int64_t accumulatedStateBytes(int32_t planeCount) const override {
        if (!needsGlobalContext()) {
            return 0;
        }
        const int64_t perChannel = binBytes() + detail::kAllocatorBlockOverhead + kBookkeepingBytes;
        return std::max<int64_t>(planeCount, 0) * perChannel + static_cast<int64_t>(sizeof(RescaleOperation)) +
               parameters_.count() * detail::kBagEntryBytes + kBookkeepingBytes;
    }

    // The framework hands a PerChannel operation one plane per call, told apart
    // by its source channel only, so two planes of one channel in a tile would
    // share a range: they are refused.
    void accumulate(const OperationContext& context) override {
        const BlockView& in = context.input();
        const Rect64 tile = context.tileRectAtLevel();
        for (int32_t plane = 0; plane < in.planeCount(); ++plane) {
            const int32_t channel = in.planeSourceChannel(plane);
            ChannelState& state = stateFor(channel, in.planeType(plane));
            if (sameRect(state.countedTile, tile)) {
                fail("input planes repeat source channel " + std::to_string(channel) +
                     "; the planes' source channels must be distinct unless mode is Fixed");
            }
            state.countedTile = tile;
            detail::accumulateAdmitted(in, plane, tile, context.haloRectAtLevel(), context.mask(), *state.reduction);
        }
    }

    void combine(const Operation& other) override {
        const auto* o = dynamic_cast<const RescaleOperation*>(&other);
        if (o == nullptr) {
            fail("cannot combine with an operation of another kind");
        }
        for (const auto& entry : o->channels_) {
            stateFor(entry.first, entry.second.type).reduction->combine(*entry.second.reduction);
        }
    }

    void finalizeAccumulation() override {
        for (auto& entry : channels_) {
            ChannelState& state = entry.second;
            state.range = settings_.mode == RescaleMode::MinMax ? minMaxRange(entry.first, state)
                                                                : percentileRange(state);
        }
    }

    void apply(OperationContext& context) override {
        const BlockView& in = context.input();
        BlockView& out = context.output();
        if (out.planeCount() != in.planeCount()) {
            internal("the output has " + std::to_string(out.planeCount()) + " planes for " +
                     std::to_string(in.planeCount()) + " input planes");
        }
        const Point64 offset{context.tileRectAtLevel().x - context.haloRectAtLevel().x,
                             context.tileRectAtLevel().y - context.haloRectAtLevel().y};
        for (int32_t plane = 0; plane < in.planeCount(); ++plane) {
            if (out.planeType(plane) != outputType(in.planeType(plane))) {
                internal("output plane " + std::to_string(plane) + " is not of the declared type");
            }
            applyPlane(in, out, plane, offset, rangeOf(in.planeSourceChannel(plane)));
        }
    }

private:
    void requireValid() const {
        const double low = settings_.lowPercentile;
        const double high = settings_.highPercentile;
        if (!(low >= 0.0 && low <= 100.0)) {
            fail("parameter 'lowPercentile' must be from 0 to 100");
        }
        if (!(high >= 0.0 && high <= 100.0)) {
            fail("parameter 'highPercentile' must be from 0 to 100");
        }
        if (!(low < high)) {
            fail("parameter 'lowPercentile' must be less than 'highPercentile'");
        }
        if (settings_.mode == RescaleMode::Fixed) {
            if (!settings_.inputLow || !settings_.inputHigh) {
                fail(std::string("parameter '") + (settings_.inputLow ? "inputHigh" : "inputLow") +
                     "' is required when mode is Fixed");
            }
            if (*settings_.inputLow > *settings_.inputHigh) {
                fail("parameter 'inputLow' must not be above 'inputHigh'");
            }
            if (!std::isfinite(*settings_.inputHigh - *settings_.inputLow)) {
                fail("parameters 'inputLow' and 'inputHigh' span more than a double can hold");
            }
        }
        if (!std::isfinite(settings_.outputHigh - settings_.outputLow)) {
            fail("parameters 'outputLow' and 'outputHigh' span more than a double can hold");
        }
        detail::requireValidHistogramRange(settings_.histogram, kName);
    }

    // The bins of one channel: none for MinMax, else the range's or, without
    // one, the most a type binned per value has.
    int64_t binBytes() const {
        if (settings_.mode != RescaleMode::Percentile) {
            return 0;
        }
        return 8 * (settings_.histogram.given ? settings_.histogram.binCount : kMaxPerValueBinCount);
    }

    // The channel's state, created empty on first sight.
    ChannelState& stateFor(int32_t channel, DataType type) {
        const auto found = channels_.find(channel);
        if (found != channels_.end()) {
            if (found->second.type != type) {
                fail("channel " + std::to_string(channel) + " changed type between planes");
            }
            return found->second;
        }
        ChannelState state;
        state.type = type;
        if (settings_.mode == RescaleMode::Percentile) {
            const detail::BinShape shape = detail::binShapeFor(type, settings_.histogram, kName);
            state.reduction = std::make_unique<Histogram64>(shape.binCount, shape.minValue, shape.maxValue);
        } else {
            state.reduction = std::make_unique<MinMax>();
        }
        return channels_.emplace(channel, std::move(state)).first->second;
    }

    static InputRange minMaxRange(int32_t channel, const ChannelState& state) {
        const auto& samples = static_cast<const MinMax&>(*state.reduction);
        if (samples.isEmpty()) {
            return InputRange{};
        }
        const InputRange range{samples.minimum(), samples.maximum()};
        if (!std::isfinite(range.low) || !std::isfinite(range.high)) {
            fail("channel " + std::to_string(channel) +
                 " holds infinite samples, so mode MinMax finds no finite range; use mode Percentile or Fixed");
        }
        return range;
    }

    InputRange percentileRange(const ChannelState& state) const {
        const auto& histogram = static_cast<const Histogram64&>(*state.reduction);
        const int64_t total = histogram.totalCount();
        if (total == 0) {
            return InputRange{};
        }
        const detail::BinShape shape = detail::binShapeFor(state.type, settings_.histogram, kName);
        return InputRange{percentileEdge(histogram, shape, total, settings_.lowPercentile),
                          percentileEdge(histogram, shape, total, settings_.highPercentile)};
    }

    // The lower edge of the smallest bin whose cumulative count reaches the
    // percentile's target, the rule of pixel.threshold_percentile. With one bin
    // per value the edge is exactly that value.
    static double percentileEdge(const Histogram64& histogram, const detail::BinShape& shape, int64_t total,
                                 double percentile) {
        const int64_t target = detail::percentileTarget(percentile, total);
        int32_t bin = 0;
        int64_t cumulative = histogram.bin(0);
        while (cumulative < target && bin < shape.binCount - 1) {
            cumulative += histogram.bin(++bin);
        }
        return shape.minValue + (shape.maxValue - shape.minValue) * (static_cast<double>(bin) / shape.binCount);
    }

    // A channel the pass never saw has the empty range.
    InputRange rangeOf(int32_t channel) const {
        if (settings_.mode == RescaleMode::Fixed) {
            return InputRange{*settings_.inputLow, *settings_.inputHigh};
        }
        const auto found = channels_.find(channel);
        return found == channels_.end() ? InputRange{} : found->second.range;
    }

    void applyPlane(const BlockView& in, BlockView& out, int32_t plane, const Point64& offset,
                    const InputRange& range) const {
        const DataType inType = in.planeType(plane);
        const DataType outType = out.planeType(plane);
        const bool integral = !dataTypeIsFloat(outType);
        const double outputLow = settings_.outputLow;
        const double outputSpan = settings_.outputHigh - outputLow;
        const double lowest = std::min(outputLow, settings_.outputHigh);
        const double highest = std::max(outputLow, settings_.outputHigh);
        const bool constant = !(range.low < range.high) || outputSpan == 0.0;
        // Halved when the slide's range is wider than a double can hold.
        const double scale = std::isfinite(range.high - range.low) ? 1.0 : 0.5;
        const double low = range.low * scale;
        const double span = range.high * scale - low;
        const auto* inBase = static_cast<const unsigned char*>(in.planeData(plane));
        auto* outBase = static_cast<unsigned char*>(out.planeData(plane));
        for (int64_t y = 0; y < out.height(); ++y) {
            const unsigned char* inRow = inBase + (y + offset.y) * in.planeRowStrideBytes(plane);
            unsigned char* outRow = outBase + y * out.planeRowStrideBytes(plane);
            for (int64_t x = 0; x < out.width(); ++x) {
                double v = outputLow;
                if (!constant) {
                    const double sample = detail::sampleAsDouble(detail::readSample(inRow, x + offset.x, inType));
                    v = outputLow + (sample * scale - low) / span * outputSpan;
                    if (settings_.clip) {
                        v = v < lowest ? lowest : v > highest ? highest : v; // NaN stays NaN
                    } else if (std::isinf(v) && std::isfinite(sample)) {
                        v = std::copysign(DBL_MAX, v); // saturated, as beyond any other type's range
                    }
                }
                if (integral) {
                    v = std::round(v); // half away from zero
                }
                bool overflowed = false;
                detail::writeSample(outRow, x, outType, detail::Sample{detail::Sample::Kind::Float, 0, 0, v},
                                    RoundingMode::Nearest, OverflowMode::Saturate, overflowed);
            }
        }
    }

    RescaleParameters settings_;
    OperationParameters parameters_;
    std::map<int32_t, ChannelState> channels_;
};

// A key without a default: read only when given.
std::optional<double> readOptional(detail::BagReader& bag, const char* key) {
    if (!bag.contains(key)) {
        return std::nullopt;
    }
    return bag.getDouble(key, 0.0);
}

OperationPtr rescaleFromParameters(const OperationParameters& parameters) {
    detail::BagReader bag(kName, parameters);
    RescaleParameters settings;
    settings.mode = bag.getEnum("mode", RescaleMode::MinMax, kModeSpellings, kModeCount);
    settings.lowPercentile = bag.getDouble("lowPercentile", 1.0);
    settings.highPercentile = bag.getDouble("highPercentile", 99.0);
    settings.inputLow = readOptional(bag, "inputLow");
    settings.inputHigh = readOptional(bag, "inputHigh");
    settings.outputLow = bag.getDouble("outputLow", 0.0);
    settings.outputHigh = bag.getDouble("outputHigh", 1.0);
    settings.outputType = bag.getEnum("outputType", RescaleOutput::Float32, kOutputSpellings, kOutputCount);
    settings.clip = bag.getBool("clip", true);
    settings.histogram = detail::readHistogramRange(bag, parameters);
    bag.finish();
    return std::make_shared<RescaleOperation>(settings);
}

} // namespace

namespace detail {

OperationFactoryPtr makeRescaleFactory() {
    std::vector<ParameterDescriptor> parameters = {
        ParameterDescriptor::enumeration("mode", kModeSpellings, kModeCount)
            .defaultText("MinMax")
            .description("Where each plane's input range comes from. MinMax: its smallest and largest sample over the "
                         "whole slide, NaN left out and infinite samples refused; Percentile: its lowPercentile and highPercentile over the whole slide; Fixed: "
                         "inputLow and inputHigh, the same for every plane. Percentile needs histogramMinimum and "
                         "histogramMaximum unless the input is Byte, Int8, UInt16 or Int16; the three histogram "
                         "parameters are used by Percentile only"),
        ParameterDescriptor::real("lowPercentile")
            .defaultReal(1.0)
            .minimum(0.0)
            .maximum(100.0)
            .description("The percentile mapped to outputLow, taken as the lower edge of its histogram bin; always "
                         "less than highPercentile; used only when mode is Percentile"),
        ParameterDescriptor::real("highPercentile")
            .defaultReal(99.0)
            .minimum(0.0)
            .maximum(100.0)
            .description("The percentile mapped to outputHigh, taken as the lower edge of its histogram bin; always "
                         "greater than lowPercentile; used only when mode is Percentile"),
        ParameterDescriptor::real("inputLow")
            .description("The sample mapped to outputLow; inputLow and inputHigh are required together when mode is "
                         "Fixed, and not used otherwise"),
        ParameterDescriptor::real("inputHigh")
            .description("The sample mapped to outputHigh, not below inputLow; inputLow and inputHigh are required "
                         "together when mode is Fixed, and not used otherwise"),
        ParameterDescriptor::real("outputLow")
            .defaultReal(0.0)
            .description("The value the low end of the input range maps to, and every sample of a plane whose range "
                         "is empty or a single value"),
        ParameterDescriptor::real("outputHigh")
            .defaultReal(1.0)
            .description("The value the high end of the input range maps to; below outputLow, it inverts the plane"),
        ParameterDescriptor::enumeration("outputType", kOutputSpellings, kOutputCount)
            .defaultText("Float32")
            .description("The data type of the output; Same: the input's. An integral output is rounded half away "
                         "from zero and saturated, so it needs an output range wider than the default 0 to 1"),
        ParameterDescriptor::boolean("clip").defaultBool(true).description(
            "Whether a sample outside the input range is limited to outputLow and outputHigh; otherwise the map "
            "extends beyond them")};
    appendHistogramRange(parameters);
    return std::make_shared<BuiltinFactory>(
        BuiltinDescription{"Maps each plane's input range, measured over the whole slide or given, onto an output "
                           "range.",
                           std::move(parameters)},
        &rescaleFromParameters,
        "Analytic: an affine map of the whole-slide range, the range from an exact min/max or a histogram bin edge",
        "O(n) twice in the samples, once for the pass");
}

} // namespace detail

} // namespace slideio::processor
