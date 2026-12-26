// Requirements: UR-PIX-7, UR-QA-2, UR-ALG-6, UR-SEG-11, UR-ALG-9
#include <slideio/processor/algorithm/pixel/filter.hpp>

#include <slideio/processor/core/error.hpp>

#include "detail/bag.hpp"
#include "detail/builtin_factory.hpp"
#include "detail/builtin_operations.hpp"
#include "detail/exact_distance.hpp"
#include "detail/sample_codec.hpp"
#include "detail/working_set.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>

namespace slideio::processor {

namespace {

constexpr const char* kName = "pixel.distance_weight";
constexpr const char* kMaximumRule = "must be from 1 to 4096";
constexpr int32_t kDefaultMaximum = 64;
constexpr int32_t kMinimumMaximum = 1;
constexpr int32_t kMaximumMaximum = 4096;

[[noreturn]] void throwInternal(const std::string& problem) {
    throw InternalError((std::string(kName) + ": " + problem).c_str());
}

bool validMaximum(int64_t maximum) {
    return maximum >= kMinimumMaximum && maximum <= kMaximumMaximum;
}

class DistanceWeightOperation : public Operation {
public:
    explicit DistanceWeightOperation(int32_t maximum) : maximum_(maximum) {
        parameters_.setInt("maximumDistancePx", maximum);
    }

    const char* name() const override { return kName; }
    ChannelArity arity() const override { return ChannelArity::PerChannel; }
    bool requiresUniformTypes() const override { return false; }
    DataTypeSet supportedTypes() const override { return DataTypeSet::all(); }
    Halo halo() const override { return Halo::uniform(maximum_); }
    DataType outputType(DataType) const override { return DataType::Float32; }
    const OperationParameters& parameters() const override { return parameters_; }
    // The distance transform's own memory (see pixel.distance_transform), plus
    // one float per pixel as headroom: the distance is written into the output
    // plane and weighed in place, so the declaration is an upper bound.
    int64_t workingSetBytesPerLevelPixel() const override {
        const int64_t side = 2 * static_cast<int64_t>(maximum_) + 1;
        return 2 + (10 + side - 1) / side + static_cast<int64_t>(sizeof(float));
    }
    int64_t workingSetBytesPerTile() const override { return 3 * detail::kAllocatorBlockOverhead; }

    void apply(OperationContext& context) override {
        const BlockView& in = context.input();
        BlockView& out = context.output();
        const Rect64 tile = context.tileRectAtLevel();
        const Rect64 haloRect = context.haloRectAtLevel();
        if (out.planeCount() != in.planeCount()) {
            throwInternal("the output has " + std::to_string(out.planeCount()) + " planes for " +
                          std::to_string(in.planeCount()) + " input planes");
        }
        if (out.width() != tile.width || out.height() != tile.height) {
            throwInternal("the output does not match the tile");
        }
        const int64_t originX = tile.x - haloRect.x;
        const int64_t originY = tile.y - haloRect.y;
        if (originX < 0 || originY < 0 || in.width() != haloRect.width || in.height() != haloRect.height ||
            originX + tile.width > in.width() || originY + tile.height > in.height()) {
            throwInternal("the input does not cover the tile");
        }
        for (int32_t plane = 0; plane < in.planeCount(); ++plane) {
            const DataType type = in.planeType(plane);
            if (!supportedTypes().contains(type)) {
                throw UnsupportedDataTypeError(
                    (std::string(kName) + ": input plane " + std::to_string(plane) + " has an unsupported type")
                        .c_str(),
                    type, supportedTypes());
            }
            if (out.planeType(plane) != DataType::Float32) {
                throwInternal("output plane " + std::to_string(plane) + " has the wrong type");
            }
            if (tile.width <= 0 || tile.height <= 0) {
                continue;
            }
            weighPlane(in, out, plane, originX, originY, tile.width, tile.height);
        }
    }

private:
    // out = in * min(edt(foreground(in)), maximum); NaN gives 0, as a
    // background pixel's distance is 0 and NaN * 0 is not.
    void weighPlane(const BlockView& in, BlockView& out, int32_t plane, int64_t originX, int64_t originY,
                    int64_t width, int64_t height) const {
        auto* outBase = static_cast<unsigned char*>(out.planeData(plane));
        const int64_t outStride = out.planeRowStrideBytes(plane);
        detail::exactDistance(name(), in, plane, maximum_, originX, originY, width, height, outBase, outStride);
        const DataType type = in.planeType(plane);
        const auto* inBase = static_cast<const unsigned char*>(in.planeData(plane));
        const int64_t inStride = in.planeRowStrideBytes(plane);
        for (int64_t y = 0; y < height; ++y) {
            const unsigned char* inRow = inBase + (y + originY) * inStride;
            unsigned char* outRow = outBase + y * outStride;
            for (int64_t x = 0; x < width; ++x) {
                const double value = detail::sampleAsDouble(detail::readSample(inRow, x + originX, type));
                float result = 0.0f;
                if (!std::isnan(value)) {
                    float distance = 0.0f;
                    std::memcpy(&distance, outRow + x * static_cast<int64_t>(sizeof(float)), sizeof(float));
                    result = distance == 0.0f ? 0.0f : static_cast<float>(value * static_cast<double>(distance));
                }
                std::memcpy(outRow + x * static_cast<int64_t>(sizeof(float)), &result, sizeof(float));
            }
        }
    }

    int32_t maximum_;
    OperationParameters parameters_;
};

OperationPtr distanceWeightFromParameters(const OperationParameters& parameters) {
    detail::BagReader bag(kName, parameters);
    const int64_t maximum = bag.getInt("maximumDistancePx", kDefaultMaximum);
    if (!validMaximum(maximum)) {
        bag.throwBadValue("maximumDistancePx", kMaximumRule);
    }
    bag.finish();
    return makeDistanceWeight(static_cast<int32_t>(maximum));
}

} // namespace

OperationPtr makeDistanceWeight(int32_t maximumDistancePx) {
    if (!validMaximum(maximumDistancePx)) {
        throw InvalidArgumentError(
            (std::string(kName) + ": parameter 'maximumDistancePx' " + kMaximumRule).c_str());
    }
    return std::make_shared<DistanceWeightOperation>(maximumDistancePx);
}

namespace detail {

OperationFactoryPtr makeDistanceWeightFactory() {
    return std::make_shared<BuiltinFactory>(
        BuiltinDescription{"Multiplies each sample by its Euclidean distance to the nearest background pixel.",
                           {ParameterDescriptor::integer("maximumDistancePx")
                                .defaultInt(kDefaultMaximum)
                                .minimum(kMinimumMaximum)
                                .maximum(kMaximumMaximum)
                                .unit("px")
                                .description("Distance at which the result is clamped")}},
        &distanceWeightFromParameters,
        "Published definition: exact Euclidean distance (Felzenszwalb and Huttenlocher) times the sample; checked "
        "against brute force",
        "O(n) in the number of samples of the halo'd tile");
}

} // namespace detail

} // namespace slideio::processor
