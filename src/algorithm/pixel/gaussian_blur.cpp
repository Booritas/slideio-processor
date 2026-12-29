// Requirements: UR-PIX-3, UR-QA-2, UR-IMG-11, UR-ALG-6, UR-ALG-9
#include <slideio/processor/algorithm/pixel/filter.hpp>

#include <slideio/processor/core/error.hpp>

#include "detail/bag.hpp"
#include "detail/builtin_factory.hpp"
#include "detail/builtin_operations.hpp"
#include "detail/gaussian_kernel.hpp"
#include "detail/separable.hpp"
#include "detail/working_set.hpp"

#include <cmath>
#include <memory>
#include <string>
#include <vector>

namespace slideio::processor {

namespace {

constexpr const char* kName = "pixel.gaussian_blur";
constexpr int32_t kMaximumKernel = detail::kMaximumGaussianKernel;
// The smallest sigma accepted. Below it 2 * sigma^2 may underflow to 0 and
// every weight become 0 / 0; at it every off-centre weight is already 0.
constexpr double kMinimumSigma = 1e-6;

[[noreturn]] void throwParameter(const char* key, const char* problem) {
    throw InvalidArgumentError((std::string(kName) + ": parameter '" + key + "' " + problem).c_str());
}

[[noreturn]] void throwInternal(const std::string& problem) {
    throw InternalError((std::string(kName) + ": " + problem).c_str());
}

// The kernel size the parameters give: kernelSize itself, or for 0 the size
// 2 * ceil(3 * sigma) + 1 derived from sigma. Throws for a value out of range.
int32_t checkedKernelSize(double sigma, int32_t kernelSize) {
    if (!std::isfinite(sigma) || !(sigma >= kMinimumSigma)) {
        throwParameter("sigma", "must be finite and at least 1e-6");
    }
    if (kernelSize == 0) {
        const int32_t derived = detail::derivedGaussianSize(sigma);
        if (derived == 0) {
            throwParameter("sigma", "with kernelSize 0 must derive a kernel no larger than 1025");
        }
        return derived;
    }
    if (kernelSize < 1 || kernelSize > kMaximumKernel || kernelSize % 2 == 0) {
        throwParameter("kernelSize", "must be an odd integer from 1 to 1025, or 0");
    }
    return kernelSize;
}

class GaussianBlurOperation : public Operation {
public:
    GaussianBlurOperation(double sigma, int32_t kernelSize)
        : size_(checkedKernelSize(sigma, kernelSize)),
          filter_(detail::gaussianKernel(sigma, size_), detail::gaussianKernel(sigma, size_)) {
        parameters_.setDouble("sigma", sigma).setInt("kernelSize", kernelSize);
    }

    const char* name() const override { return kName; }
    ChannelArity arity() const override { return ChannelArity::PerChannel; }
    bool requiresUniformTypes() const override { return false; }
    DataTypeSet supportedTypes() const override { return detail::floatFilterTypes(); }
    Halo halo() const override { return Halo::uniform(size_ / 2); }
    DataType outputType(DataType input) const override { return detail::floatFilterOutputType(input); }
    const OperationParameters& parameters() const override { return parameters_; }
    // The tile's values (one double per tile pixel, at most 8 bytes per pixel
    // of the halo'd rect) and the separable filter's samples and ring.
    int64_t workingSetBytesPerLevelPixel() const override { return 8 + filter_.workingSetBytesPerPixel(); }
    // The allocator's overhead on those three buffers.
    int64_t workingSetBytesPerTile() const override {
        return (1 + detail::SeparableFilter::kWorkingSetBlocks) * detail::kAllocatorBlockOverhead;
    }

    void apply(OperationContext& context) override {
        const BlockView& in = context.input();
        BlockView& out = context.output();
        const Rect64 tile = context.tileRectAtLevel();
        if (out.planeCount() != in.planeCount()) {
            throwInternal("the output has " + std::to_string(out.planeCount()) + " planes for " +
                          std::to_string(in.planeCount()) + " input planes");
        }
        if (out.width() != tile.width || out.height() != tile.height) {
            throwInternal("the output does not match the tile");
        }
        std::vector<double> values(static_cast<size_t>(tile.width * tile.height));
        for (int32_t plane = 0; plane < in.planeCount(); ++plane) {
            const DataType type = in.planeType(plane);
            if (!supportedTypes().contains(type)) {
                throw UnsupportedDataTypeError(
                    (std::string(kName) + ": input plane " + std::to_string(plane) + " has an unsupported type")
                        .c_str(),
                    type, supportedTypes());
            }
            if (out.planeType(plane) != outputType(type)) {
                throwInternal("output plane " + std::to_string(plane) + " has the wrong type");
            }
            filter_.apply(in, plane, context.haloRectAtLevel(), tile, values.data(), tile.width);
            detail::writeFloatResult(out, plane, values.data(), tile.width);
        }
    }

private:
    int32_t size_;
    detail::SeparableFilter filter_;
    OperationParameters parameters_;
};

OperationPtr gaussianBlurFromParameters(const OperationParameters& parameters) {
    detail::BagReader bag(kName, parameters);
    const double sigma = bag.getDouble("sigma", 1.0);
    const int64_t kernelSize = bag.getInt("kernelSize", 0);
    if (kernelSize < 0 || kernelSize > kMaximumKernel || (kernelSize != 0 && kernelSize % 2 == 0)) {
        bag.throwBadValue("kernelSize", "must be an odd integer from 1 to 1025, or 0");
    }
    bag.finish();
    return makeGaussianBlur(sigma, static_cast<int32_t>(kernelSize));
}

} // namespace

OperationPtr makeGaussianBlur(double sigma, int32_t kernelSize) {
    return std::make_shared<GaussianBlurOperation>(sigma, kernelSize);
}

namespace detail {

OperationFactoryPtr makeGaussianBlurFactory() {
    return std::make_shared<BuiltinFactory>(
        BuiltinDescription{"Smooths each channel with a Gaussian kernel.",
                           {ParameterDescriptor::real("sigma")
                                .defaultReal(1.0)
                                .minimum(kMinimumSigma)
                                .unit("px")
                                .description("Standard deviation of the Gaussian; with kernelSize 0 the derived "
                                             "kernel, 2 * ceil(3 * sigma) + 1, must not exceed 1025"),
                            ParameterDescriptor::integer("kernelSize")
                                .defaultInt(0)
                                .minimum(0)
                                .maximum(kMaximumKernel)
                                .unit("px")
                                .description("Side of the square kernel; odd, or 0 to derive it from sigma")}},
        &gaussianBlurFromParameters,
        "Analytic: a normalised Gaussian kernel's response to constant, linear and impulse images",
        "O(n * kernelSize) in the number of samples");
}

} // namespace detail

} // namespace slideio::processor
