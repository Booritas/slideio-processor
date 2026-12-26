// Requirements: UR-PIX-7, UR-QA-2, UR-ALG-6, UR-SEG-11, UR-ALG-9
#include <slideio/processor/algorithm/pixel/filter.hpp>

#include <slideio/processor/core/error.hpp>

#include "detail/bag.hpp"
#include "detail/builtin_factory.hpp"
#include "detail/builtin_operations.hpp"
#include "detail/exact_distance.hpp"
#include "detail/sample_codec.hpp"
#include "detail/working_set.hpp"

#include <cstdint>
#include <memory>
#include <string>

namespace slideio::processor {

namespace {

constexpr const char* kName = "pixel.distance_transform";
constexpr const char* kMaximumRule = "must be from 1 to 4096";
constexpr int32_t kDefaultMaximum = 32;
constexpr int32_t kMinimumMaximum = 1;
constexpr int32_t kMaximumMaximum = 4096;

[[noreturn]] void throwInternal(const std::string& problem) {
    throw InternalError((std::string(kName) + ": " + problem).c_str());
}

bool validMaximum(int64_t maximum) {
    return maximum >= kMinimumMaximum && maximum <= kMaximumMaximum;
}

class DistanceTransformOperation : public Operation {
public:
    explicit DistanceTransformOperation(int32_t maximum) : maximum_(maximum) {
        parameters_.setInt("maximumDistancePx", maximum);
    }

    const char* name() const override { return kName; }
    ChannelArity arity() const override { return ChannelArity::PerChannel; }
    bool requiresUniformTypes() const override { return false; }
    DataTypeSet supportedTypes() const override { return DataTypeSet::all(); }
    Halo halo() const override { return Halo::uniform(maximum_); }
    DataType outputType(DataType) const override { return DataType::Float32; }
    const OperationParameters& parameters() const override { return parameters_; }
    // The module computes in its own memory, all through operator new, one plane
    // at a time. With n the halo'd rect's width, m its height and h <= m the
    // tile's height: the column distances of the tile's rows, uint16, 2 h n <=
    // 2 m n; and two rows of n, the running column distances (uint16) and the
    // envelope's columns (int64), 10 n = 10 m n / m. The rect's height is at
    // least 2 * maximum + 1, so that is at most 10 / (2 * maximum + 1) bytes per
    // pixel, taken rounded up.
    int64_t workingSetBytesPerLevelPixel() const override {
        const int64_t side = 2 * static_cast<int64_t>(maximum_) + 1;
        return 2 + (10 + side - 1) / side;
    }
    // The three vectors' allocator blocks.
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
            detail::exactDistance(name(), in, plane, maximum_, originX, originY, tile.width, tile.height,
                                  static_cast<unsigned char*>(out.planeData(plane)), out.planeRowStrideBytes(plane));
        }
    }

    int32_t maximum_;
    OperationParameters parameters_;
};

OperationPtr distanceTransformFromParameters(const OperationParameters& parameters) {
    detail::BagReader bag(kName, parameters);
    const int64_t maximum = bag.getInt("maximumDistancePx", kDefaultMaximum);
    if (!validMaximum(maximum)) {
        bag.throwBadValue("maximumDistancePx", kMaximumRule);
    }
    bag.finish();
    return makeDistanceTransform(static_cast<int32_t>(maximum));
}

} // namespace

OperationPtr makeDistanceTransform(int32_t maximumDistancePx) {
    if (!validMaximum(maximumDistancePx)) {
        throw InvalidArgumentError(
            (std::string(kName) + ": parameter 'maximumDistancePx' " + kMaximumRule).c_str());
    }
    return std::make_shared<DistanceTransformOperation>(maximumDistancePx);
}

namespace detail {

OperationFactoryPtr makeDistanceTransformFactory() {
    return std::make_shared<BuiltinFactory>(
        BuiltinDescription{"Gives each foreground pixel its Euclidean distance to the nearest background pixel.",
                           {ParameterDescriptor::integer("maximumDistancePx")
                                .defaultInt(kDefaultMaximum)
                                .minimum(kMinimumMaximum)
                                .maximum(kMaximumMaximum)
                                .unit("px")
                                .description("Distance at which the result is clamped")}},
        &distanceTransformFromParameters,
        "Published definition: exact Euclidean distance (Felzenszwalb and Huttenlocher); checked against brute "
        "force",
        "O(n) in the number of samples of the halo'd tile");
}

} // namespace detail

} // namespace slideio::processor
