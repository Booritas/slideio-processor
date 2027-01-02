// Requirements: UR-PIX-13, UR-SEG-21
#include "detail/blob_scales.hpp"

#include <slideio/processor/core/error.hpp>

#include "detail/gaussian_kernel.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>

namespace slideio::processor::detail {

namespace {

[[noreturn]] void throwParameter(const char* operationName, const char* key, const char* problem) {
    throw InvalidArgumentError((std::string(operationName) + ": parameter '" + key + "' " + problem).c_str());
}

BlobScale makeScale(double sigmaPx) {
    const int32_t size = derivedGaussianSize(sigmaPx);
    return BlobScale{sigmaPx,
                     SeparableFilter(gaussianSecondDerivativeKernel(sigmaPx, size), gaussianKernel(sigmaPx, size),
                                     PassMode::CentreSubtracting, PassMode::Plain),
                     SeparableFilter(gaussianKernel(sigmaPx, size), gaussianSecondDerivativeKernel(sigmaPx, size),
                                     PassMode::Plain, PassMode::CentreSubtracting)};
}

} // namespace

void checkBlobParameters(const char* operationName, double sigmaMin, double sigmaMax, int32_t scales,
                         BlobPolarity polarity) {
    if (!std::isfinite(sigmaMin) || sigmaMin < kMinimumBlobSigma) {
        throwParameter(operationName, "sigmaMinPx", "must be finite and at least 0.5");
    }
    if (!std::isfinite(sigmaMax) || sigmaMax < sigmaMin) {
        throwParameter(operationName, "sigmaMaxPx", "must be finite and at least 'sigmaMinPx'");
    }
    if (scales < 1 || scales > kMaximumBlobScales) {
        throwParameter(operationName, "scales", kBlobScalesRule);
    }
    if (scales == 1 && sigmaMax != sigmaMin) {
        throwParameter(operationName, "sigmaMaxPx", "must equal 'sigmaMinPx' when 'scales' is 1");
    }
    if (derivedGaussianSize(sigmaMax) == 0) {
        throwParameter(operationName, "sigmaMaxPx", "must derive a kernel no larger than 1025");
    }
    if (polarity != BlobPolarity::Bright && polarity != BlobPolarity::Dark) {
        throwParameter(operationName, "polarity", "is not a BlobPolarity");
    }
}

// The ends are the values given and none exceeds the largest, whatever pow()
// rounds to, so no kernel is wider than the halo.
std::vector<BlobScale> makeBlobScales(double sigmaMin, double sigmaMax, int32_t count) {
    std::vector<BlobScale> scales;
    scales.reserve(static_cast<size_t>(count));
    scales.push_back(makeScale(sigmaMin));
    for (int32_t k = 1; k < count; ++k) {
        const double sigma =
            k == count - 1 ? sigmaMax
                           : sigmaMin * std::pow(sigmaMax / sigmaMin, static_cast<double>(k) / (count - 1));
        scales.push_back(makeScale(std::min(sigma, sigmaMax)));
    }
    return scales;
}

int32_t blobReach(const std::vector<BlobScale>& scales) {
    return scales.back().alongX.horizontalRadius();
}

void blobResponse(const std::vector<BlobScale>& scales, BlobPolarity polarity, const BlockView& input, int32_t plane,
                  const Rect64& haloRectAtLevel, const Rect64& outRectAtLevel, double* best, uint8_t* winner,
                  std::vector<double>& alongX, std::vector<double>& alongY) {
    const size_t count = static_cast<size_t>(outRectAtLevel.width * outRectAtLevel.height);
    alongX.resize(count);
    alongY.resize(count);
    for (size_t k = 0; k < scales.size(); ++k) {
        const BlobScale& scale = scales[k];
        scale.alongX.apply(input, plane, haloRectAtLevel, outRectAtLevel, alongX.data(), outRectAtLevel.width);
        scale.alongY.apply(input, plane, haloRectAtLevel, outRectAtLevel, alongY.data(), outRectAtLevel.width);
        const double variance = scale.sigma * scale.sigma;
        for (size_t i = 0; i < count; ++i) {
            const double laplacian = alongX[i] + alongY[i];
            // Subtracted from 0 rather than negated, so a response of 0 is never -0.
            const double response = variance * (polarity == BlobPolarity::Bright ? 0.0 - laplacian : laplacian);
            // Strictly greater, so the smallest scale wins a tie. A NaN
            // compares false, so the first is taken explicitly, and then
            // nothing is greater than it.
            if (k == 0 || response > best[i] || (std::isnan(response) && !std::isnan(best[i]))) {
                best[i] = response;
                if (winner != nullptr) {
                    winner[i] = static_cast<uint8_t>(k);
                }
            }
        }
    }
}

} // namespace slideio::processor::detail
