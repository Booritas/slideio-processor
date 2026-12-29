// Requirements: UR-PIX-13, UR-QA-2, UR-IMG-11, UR-ALG-6, UR-ALG-9
#include <slideio/processor/algorithm/pixel/filter.hpp>

#include <slideio/processor/core/error.hpp>

#include "detail/bag.hpp"
#include "detail/builtin_factory.hpp"
#include "detail/builtin_operations.hpp"
#include "detail/gaussian_kernel.hpp"
#include "detail/separable.hpp"
#include "detail/working_set.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace slideio::processor {

namespace {

constexpr const char* kName = "pixel.blob_response";
constexpr double kMinimumSigma = 0.5;
constexpr double kDefaultSigma = 2.0;
constexpr int32_t kMaximumScales = 16;
constexpr const char* kScalesRule = "must be from 1 to 16";
// In enumerator order.
constexpr const char* const kPolaritySpellings[] = {"Bright", "Dark"};
constexpr int32_t kPolarityCount = 2;

[[noreturn]] void throwParameter(const char* key, const char* problem) {
    throw InvalidArgumentError((std::string(kName) + ": parameter '" + key + "' " + problem).c_str());
}

[[noreturn]] void throwInternal(const std::string& problem) {
    throw InternalError((std::string(kName) + ": " + problem).c_str());
}

// One scale: its sigma and the two passes whose sum is the Laplacian of the
// Gaussian, g''(x) g(y) and g(x) g''(y). The derivative passes subtract the
// window's centre, so equal samples give exactly 0.
struct Scale {
    explicit Scale(double sigmaPx)
        : sigma(sigmaPx),
          alongX(detail::gaussianSecondDerivativeKernel(sigmaPx, detail::derivedGaussianSize(sigmaPx)),
                 detail::gaussianKernel(sigmaPx, detail::derivedGaussianSize(sigmaPx)),
                 detail::PassMode::CentreSubtracting, detail::PassMode::Plain),
          alongY(detail::gaussianKernel(sigmaPx, detail::derivedGaussianSize(sigmaPx)),
                 detail::gaussianSecondDerivativeKernel(sigmaPx, detail::derivedGaussianSize(sigmaPx)),
                 detail::PassMode::Plain, detail::PassMode::CentreSubtracting) {}

    double sigma;
    detail::SeparableFilter alongX;
    detail::SeparableFilter alongY;
};

void checkParameters(double sigmaMin, double sigmaMax, int32_t scales, BlobPolarity polarity) {
    if (!std::isfinite(sigmaMin) || sigmaMin < kMinimumSigma) {
        throwParameter("sigmaMinPx", "must be finite and at least 0.5");
    }
    if (!std::isfinite(sigmaMax) || sigmaMax < sigmaMin) {
        throwParameter("sigmaMaxPx", "must be finite and at least 'sigmaMinPx'");
    }
    if (scales < 1 || scales > kMaximumScales) {
        throwParameter("scales", kScalesRule);
    }
    if (scales == 1 && sigmaMax != sigmaMin) {
        throwParameter("sigmaMaxPx", "must equal 'sigmaMinPx' when 'scales' is 1");
    }
    if (detail::derivedGaussianSize(sigmaMax) == 0) {
        throwParameter("sigmaMaxPx", "must derive a kernel no larger than 1025");
    }
    if (polarity != BlobPolarity::Bright && polarity != BlobPolarity::Dark) {
        throwParameter("polarity", "is not a BlobPolarity");
    }
}

// The sigmas from the smallest to the largest, spaced geometrically. The ends
// are the values given and none exceeds the largest, whatever pow() rounds to,
// so no kernel is wider than the halo.
std::vector<Scale> makeScales(double sigmaMin, double sigmaMax, int32_t count) {
    std::vector<Scale> scales;
    scales.reserve(static_cast<size_t>(count));
    scales.emplace_back(sigmaMin);
    for (int32_t k = 1; k < count; ++k) {
        const double sigma =
            k == count - 1 ? sigmaMax
                           : sigmaMin * std::pow(sigmaMax / sigmaMin, static_cast<double>(k) / (count - 1));
        scales.emplace_back(std::min(sigma, sigmaMax));
    }
    return scales;
}

class BlobResponseOperation : public Operation {
public:
    BlobResponseOperation(double sigmaMin, double sigmaMax, int32_t scales, BlobPolarity polarity)
        : polarity_(polarity) {
        checkParameters(sigmaMin, sigmaMax, scales, polarity);
        scales_ = makeScales(sigmaMin, sigmaMax, scales);
        parameters_.setDouble("sigmaMinPx", sigmaMin)
            .setDouble("sigmaMaxPx", sigmaMax)
            .setInt("scales", scales)
            .setString("polarity", kPolaritySpellings[static_cast<int32_t>(polarity)]);
    }

    const char* name() const override { return kName; }
    ChannelArity arity() const override { return ChannelArity::Joint; }
    bool requiresUniformTypes() const override { return false; }
    DataTypeSet supportedTypes() const override { return detail::floatFilterTypes(); }
    Halo halo() const override { return Halo::uniform(scales_.back().alongX.horizontalRadius()); }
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
        std::vector<double> alongX(count);
        std::vector<double> alongY(count);
        std::vector<uint8_t> winner(count, uint8_t{0});
        for (size_t k = 0; k < scales_.size(); ++k) {
            const Scale& scale = scales_[k];
            scale.alongX.apply(in, 0, haloRect, tile, alongX.data(), tile.width);
            scale.alongY.apply(in, 0, haloRect, tile, alongY.data(), tile.width);
            const double variance = scale.sigma * scale.sigma;
            for (size_t i = 0; i < count; ++i) {
                const double laplacian = alongX[i] + alongY[i];
                // Subtracted from 0 rather than negated, so a response of 0 is never -0.
                const double response = variance * (polarity_ == BlobPolarity::Bright ? 0.0 - laplacian : laplacian);
                // Strictly greater, so the smallest scale wins a tie. A NaN
                // compares false, so the first is taken explicitly, and then
                // nothing is greater than it.
                if (k == 0 || response > best[i] || (std::isnan(response) && !std::isnan(best[i]))) {
                    best[i] = response;
                    winner[i] = static_cast<uint8_t>(k);
                }
            }
        }
        detail::writeFloatResult(out, 0, best.data(), tile.width);
        for (size_t i = 0; i < count; ++i) {
            best[i] = scales_[winner[i]].sigma;
        }
        detail::writeFloatResult(out, 1, best.data(), tile.width);
    }

private:
    static constexpr int32_t kOutputPlanes = 2;

    BlobPolarity polarity_;
    std::vector<Scale> scales_; // by sigma, the smallest first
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
                 .minimum(kMinimumSigma)
                 .unit("px")
                 .description("Smallest scale; a disc of radius R responds most at R / sqrt(2)"),
             ParameterDescriptor::real("sigmaMaxPx")
                 .defaultReal(kDefaultSigma)
                 .minimum(kMinimumSigma)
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
