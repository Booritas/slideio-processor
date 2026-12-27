// Requirements: UR-PIX-12, UR-ALG-6, UR-ALG-8, UR-ALG-9
#include <slideio/processor/algorithm/pixel/from_auxiliary.hpp>

#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/error.hpp>

#include "detail/bag.hpp"
#include "detail/builtin_factory.hpp"
#include "detail/builtin_operations.hpp"
#include "detail/common_parameters.hpp"
#include "detail/sample_codec.hpp"

#include <cstring>
#include <limits>
#include <memory>
#include <string>

namespace slideio::processor {

namespace {

constexpr const char* kName = "pixel.from_auxiliary";
constexpr int32_t kAllPlanes = -1;
constexpr int64_t kMaximumPlane = std::numeric_limits<int32_t>::max() - 1;
// Far above any stored raster's plane count; it bounds the per-plane lists a
// run builds before its budget check.
constexpr int64_t kMaximumPlaneCount = 4096;

[[noreturn]] void fail(const std::string& problem) {
    throw InvalidArgumentError((std::string(kName) + ": " + problem).c_str());
}

void checkPlaneCount(int64_t planeCount) {
    if (planeCount < 1) {
        fail("parameter 'planeCount' must be from 1 to " + std::to_string(kMaximumPlaneCount));
    }
    if (planeCount > kMaximumPlaneCount) {
        fail("planeCount " + std::to_string(planeCount) + " is above " + std::to_string(kMaximumPlaneCount));
    }
}

class FromAuxiliaryOperation : public Operation {
public:
    FromAuxiliaryOperation(const char* auxiliaryName, DataType outputType, int32_t plane, int32_t planeCount)
        : auxiliaryName_(auxiliaryName), outputType_(outputType), plane_(plane), planeCount_(planeCount) {
        parameters_.setString("auxiliaryName", auxiliaryName)
            .setInt("plane", plane)
            .setInt("planeCount", planeCount)
            .setString("outputType", dataTypeName(outputType));
    }

    const char* name() const override { return kName; }
    ChannelArity arity() const override { return ChannelArity::Joint; }
    bool requiresUniformTypes() const override { return false; }
    DataTypeSet supportedTypes() const override { return DataTypeSet::all(); }
    Halo halo() const override { return Halo::none(); }
    DataType outputType(DataType) const override { return outputType_; }
    // 1 when one plane is copied: planeCount is held to 1 then.
    int32_t outputPlaneCount(int32_t) const override { return planeCount_; }
    bool readsSceneInput() const override { return false; }
    const OperationParameters& parameters() const override { return parameters_; }
    // None: the rows are copied straight from the bound raster to the output.
    int64_t workingSetBytesPerLevelPixel() const override { return 0; }
    int64_t workingSetBytesPerTile() const override { return 0; }

    void apply(OperationContext& context) override {
        const BlockView& raster = boundRaster(context);
        BlockView& out = context.output();
        if (out.planeCount() != planeCount_) {
            throw InternalError((std::string(kName) + ": the output has " + std::to_string(out.planeCount()) +
                                 " planes for " + std::to_string(planeCount_) + " copied planes")
                                    .c_str());
        }
        const Point64 offset{context.tileRectAtLevel().x - context.haloRectAtLevel().x,
                             context.tileRectAtLevel().y - context.haloRectAtLevel().y};
        const int64_t size = dataTypeSizeBytes(outputType_);
        const int32_t first = plane_ == kAllPlanes ? 0 : plane_;
        for (int32_t p = 0; p < planeCount_; ++p) {
            if (out.planeType(p) != outputType_) {
                throw InternalError((std::string(kName) + ": output plane " + std::to_string(p) +
                                     " is not of the declared type")
                                        .c_str());
            }
            const auto* from = static_cast<const unsigned char*>(raster.planeData(first + p));
            auto* to = static_cast<unsigned char*>(out.planeData(p));
            for (int64_t y = 0; y < out.height(); ++y) {
                std::memcpy(to + y * out.planeRowStrideBytes(p),
                            from + (y + offset.y) * raster.planeRowStrideBytes(first + p) + offset.x * size,
                            static_cast<size_t>(out.width() * size));
            }
        }
    }

private:
    // The raster bound under auxiliaryName, checked to hold the planes copied,
    // of the declared type, over the halo rect.
    const BlockView& boundRaster(const OperationContext& context) const {
        const BlockView* raster = context.auxiliary(auxiliaryName_.c_str());
        if (raster == nullptr) {
            fail("binding '" + auxiliaryName_ + "' is not bound");
        }
        // A bound raster's planes share one type (TileRasterSource::planeType()).
        const DataType type = raster->planeType(0);
        if (type != outputType_) {
            fail("binding '" + auxiliaryName_ + "' has type " + dataTypeName(type) + ", the operation declares " +
                 dataTypeName(outputType_));
        }
        const int32_t planes = raster->planeCount();
        if (plane_ == kAllPlanes ? planes != planeCount_ : plane_ >= planes) {
            fail("binding '" + auxiliaryName_ + "' has " + std::to_string(planes) +
                 (planes == 1 ? " plane" : " planes") + ", parameter " +
                 (plane_ == kAllPlanes ? "'planeCount' is " + std::to_string(planeCount_)
                                       : "'plane' is " + std::to_string(plane_)));
        }
        const Rect64 halo = context.haloRectAtLevel();
        if (raster->width() != halo.width || raster->height() != halo.height) {
            throw InternalError((std::string(kName) + ": the raster bound under '" + auxiliaryName_ +
                                 "' does not cover the halo rect")
                                    .c_str());
        }
        return *raster;
    }

    std::string auxiliaryName_;
    DataType outputType_;
    int32_t plane_;
    int32_t planeCount_;
    OperationParameters parameters_;
};

OperationPtr fromAuxiliaryFromParameters(const OperationParameters& parameters) {
    detail::BagReader bag(kName, parameters);
    const char* auxiliaryName = bag.getString("auxiliaryName", "");
    const int64_t plane = bag.getInt("plane", kAllPlanes);
    if (plane < kAllPlanes || plane > kMaximumPlane) {
        bag.throwBadValue("plane", "must be from -1 to 2147483646");
    }
    const int64_t planeCount = bag.getInt("planeCount", 1);
    // Before it is narrowed to 32 bits.
    checkPlaneCount(planeCount);
    if (!bag.contains("outputType")) {
        bag.throwBadValue("outputType", "is required");
    }
    const char* typeName = bag.getString("outputType", "");
    DataType outputType = DataType::Unknown;
    try {
        outputType = detail::dataTypeFromName(typeName);
    } catch (const InvalidArgumentError&) {
        bag.throwBadValue("outputType", "is not the name of a data type");
    }
    bag.finish();
    return makeFromAuxiliary(auxiliaryName, outputType, static_cast<int32_t>(plane), static_cast<int32_t>(planeCount));
}

} // namespace

OperationPtr makeFromAuxiliary(const char* auxiliaryName, DataType outputType, int32_t plane, int32_t planeCount) {
    if (auxiliaryName == nullptr || *auxiliaryName == '\0') {
        fail("parameter 'auxiliaryName' must not be empty");
    }
    if (dataTypeSizeBytes(outputType) <= 0) {
        fail("parameter 'outputType' is not a sample type");
    }
    if (plane < kAllPlanes || plane > kMaximumPlane) {
        fail("parameter 'plane' must be from -1 to 2147483646");
    }
    checkPlaneCount(planeCount);
    if (plane != kAllPlanes && planeCount != 1) {
        fail("parameter 'planeCount' must be 1 when parameter 'plane' names one plane");
    }
    return std::make_shared<FromAuxiliaryOperation>(auxiliaryName, outputType, plane, planeCount);
}

namespace detail {

OperationFactoryPtr makeFromAuxiliaryFactory() {
    // The default bag names no binding and no type, which the operation
    // refuses; the declarations are those of the defaults with them filled in.
    return std::make_shared<BuiltinFactory>(
        BuiltinDescription{
            "Replaces the chain's planes with an auxiliary raster's.",
            {ParameterDescriptor::rasterBinding("auxiliaryName")
                 .required()
                 .description("The raster whose planes are copied; not empty"),
             ParameterDescriptor::integer("plane")
                 .defaultInt(kAllPlanes)
                 .minimum(kAllPlanes)
                 .maximum(static_cast<double>(kMaximumPlane))
                 .description("The one plane to copy, counted from 0; -1: every plane. From 0 up, planeCount must be 1"),
             ParameterDescriptor::integer("planeCount")
                 .defaultInt(1)
                 .minimum(1)
                 .maximum(static_cast<double>(kMaximumPlaneCount))
                 .description("Number of planes copied: with plane -1, the number the raster has; must be 1 when "
                              "plane is 0 or more"),
             dataTypeParameter("outputType")
                 .required()
                 .description("The data type of the output, which must be the raster's own; nothing is converted")}},
        &fromAuxiliaryFromParameters, makeFromAuxiliary("raster", DataType::Byte),
        "Identity: output equals the bound raster", "O(n) in the samples copied");
}

} // namespace detail

} // namespace slideio::processor
