// Requirements: UR-PIX-13, UR-QA-2, UR-IMG-11, UR-ALG-6, UR-ALG-9
#include <slideio/processor/algorithm/pixel/filter.hpp>

#include <slideio/processor/core/error.hpp>

#include "detail/bag.hpp"
#include "detail/blob_scales.hpp"
#include "detail/builtin_factory.hpp"
#include "detail/builtin_operations.hpp"
#include "detail/separable.hpp"
#include "detail/working_set.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace slideio::processor {

namespace {

constexpr const char* kName = "pixel.blob_response";
constexpr double kDefaultSigma = 2.0;
constexpr int32_t kMaximumScales = detail::kMaximumBlobScales;
constexpr const char* kScalesRule = detail::kBlobScalesRule;
// In enumerator order.
constexpr const char* const kPolaritySpellings[] = {"Bright", "Dark"};
constexpr int32_t kPolarityCount = 2;

[[noreturn]] void throwInternal(const std::string& problem) {
    throw InternalError((std::string(kName) + ": " + problem).c_str());
}

class BlobResponseOperation : public Operation {
public:
    BlobResponseOperation(double sigmaMin, double sigmaMax, int32_t scales, BlobPolarity polarity)
        : polarity_(polarity) {
        detail::checkBlobParameters(kName, sigmaMin, sigmaMax, scales, polarity);
        scales_ = detail::makeBlobScales(sigmaMin, sigmaMax, scales);
        parameters_.setDouble("sigmaMinPx", sigmaMin)
            .setDouble("sigmaMaxPx", sigmaMax)
            .setInt("scales", scales)
            .setString("polarity", kPolaritySpellings[static_cast<int32_t>(polarity)]);
    }

    const char* name() const override { return kName; }
    ChannelArity arity() const override { return ChannelArity::Joint; }
    bool requiresUniformTypes() const override { return false; }
    DataTypeSet supportedTypes() const override { return detail::floatFilterTypes(); }
    Halo halo() const override { return Halo::uniform(detail::blobReach(scales_)); }
    DataType outputType(DataType input) const override { return detail::floatFilterOutputType(input); }
    const OperationParameters& parameters() const override { return parameters_; }
    int32_t outputPlaneCount(int32_t) const override { return kOutputPlanes; }
    // Per tile pixel, at most a pixel of the halo'd rect: the running maximum
    // and the two passes' values, a double each, and the index of the winning
    // scale, a byte; and one pass's samples and ring at a time, largest for the
    // last scale, whose kernel fills the halo.
    int64_t workingSetBytesPerLevelPixel() const override {
        return 3 * static_cast<int64_t>(sizeof(double)) + 1 + scales_.back().alongX.workingSetBytesPerPixel();
    }
    // The allocator's overhead on those four buffers and the pass's own.
    int64_t workingSetBytesPerTile() const override {
        return (4 + detail::SeparableFilter::kWorkingSetBlocks) * detail::kAllocatorBlockOverhead;
    }

    void apply(OperationContext& context) override {
        const BlockView& in = context.input();
        BlockView& out = context.output();
        const Rect64 tile = context.tileRectAtLevel();
        const Rect64 haloRect = context.haloRectAtLevel();
        if (out.planeCount() != kOutputPlanes) {
            throwInternal("the output has " + std::to_string(out.planeCount()) + " planes, not " +
                          std::to_string(kOutputPlanes));
        }
        if (out.width() != tile.width || out.height() != tile.height) {
            throwInternal("the output does not match the tile");
        }
        const DataType type = in.planeType(0);
        if (!supportedTypes().contains(type)) {
            throw UnsupportedDataTypeError((std::string(kName) + ": input plane 0 has an unsupported type").c_str(),
                                           type, supportedTypes());
        }
        for (int32_t plane = 0; plane < kOutputPlanes; ++plane) {
            if (out.planeType(plane) != outputType(type)) {
                throwInternal("output plane " + std::to_string(plane) + " has the wrong type");
            }
        }

        const size_t count = static_cast<size_t>(tile.width * tile.height);
        std::vector<double> best(count);
        std::vector<double> alongX;
        std::vector<double> alongY;
        std::vector<uint8_t> winner(count);
        detail::blobResponse(scales_, polarity_, in, 0, haloRect, tile, best.data(), winner.data(), alongX, alongY);
        detail::writeFloatResult(out, 0, best.data(), tile.width);
        for (size_t i = 0; i < count; ++i) {
            best[i] = scales_[winner[i]].sigma;
        }
        detail::writeFloatResult(out, 1, best.data(), tile.width);
    }

private:
    static constexpr int32_t kOutputPlanes = 2;

    BlobPolarity polarity_;
    std::vector<detail::BlobScale> scales_; // by sigma, the smallest first
    OperationParameters parameters_;
};

OperationPtr blobResponseFromParameters(const OperationParameters& parameters) {
    detail::BagReader bag(kName, parameters);
    const double sigmaMin = bag.getDouble("sigmaMinPx", kDefaultSigma);
    const double sigmaMax = bag.getDouble("sigmaMaxPx", kDefaultSigma);
    const int64_t scales = bag.getInt("scales", 1);
    if (scales < 1 || scales > kMaximumScales) {
        bag.throwBadValue("scales", kScalesRule);
    }
    const BlobPolarity polarity = bag.getEnum("polarity", BlobPolarity::Bright, kPolaritySpellings, kPolarityCount);
    bag.finish();
    return makeBlobResponse(sigmaMin, sigmaMax, static_cast<int32_t>(scales), polarity);
}

} // namespace

OperationPtr makeBlobResponse(double sigmaMinPx, double sigmaMaxPx, int32_t scales, BlobPolarity polarity) {
    return std::make_shared<BlobResponseOperation>(sigmaMinPx, sigmaMaxPx, scales, polarity);
}

namespace detail {

OperationFactoryPtr makeBlobResponseFactory() {
    return std::make_shared<BuiltinFactory>(
        BuiltinDescription{
            "Measures how strongly each pixel of the first plane looks like the centre of a blob, over one or more "
            "sizes, and gives the size that responds most.",
            {ParameterDescriptor::real("sigmaMinPx")
                 .defaultReal(kDefaultSigma)
                 .minimum(detail::kMinimumBlobSigma)
                 .unit("px")
                 .description("Smallest scale; a disc of radius R responds most at R / sqrt(2)"),
             ParameterDescriptor::real("sigmaMaxPx")
                 .defaultReal(kDefaultSigma)
                 .minimum(detail::kMinimumBlobSigma)
                 .unit("px")
                 .description("Largest scale, at least sigmaMinPx and equal to it when scales is 1; the derived "
                              "kernel, 2 * ceil(3 * sigmaMaxPx) + 1, must not exceed 1025"),
             ParameterDescriptor::integer("scales")
                 .defaultInt(1)
                 .minimum(1)
                 .maximum(kMaximumScales)
                 .description("Number of scales, spaced geometrically from sigmaMinPx to sigmaMaxPx inclusive"),
             ParameterDescriptor::enumeration("polarity", kPolaritySpellings, kPolarityCount)
                 .defaultText("Bright")
                 .description("Which blobs give a positive response: bright ones on a darker background, or dark "
                              "ones on a brighter background")}},
        &blobResponseFromParameters,
        "Analytic: the scale-normalised Laplacian of Gaussian of a Gaussian blob and of a disc (Lindeberg T. Feature "
        "detection with automatic scale selection. Int J Comput Vis 1998;30:79-116)",
        "O(n * scales * sigmaMaxPx) in the number of pixels");
}

} // namespace detail

} // namespace slideio::processor
