// Requirements: UR-PIX-3, UR-PIX-13
#include "detail/gaussian_kernel.hpp"

#include <cmath>
#include <cstddef>

namespace slideio::processor::detail {

int32_t derivedGaussianSize(double sigma) {
    // Compared before the conversion, so a large sigma cannot overflow it.
    const double reach = std::ceil(3.0 * sigma);
    if (reach > (kMaximumGaussianKernel - 1) / 2) {
        return 0;
    }
    return 2 * static_cast<int32_t>(reach) + 1;
}

std::vector<double> gaussianKernel(double sigma, int32_t size) {
    const int32_t r = size / 2;
    std::vector<double> weights(static_cast<size_t>(size));
    double sum = 0.0;
    for (int32_t d = -r; d <= r; ++d) {
        const double w = std::exp(-static_cast<double>(d) * d / (2.0 * sigma * sigma));
        weights[static_cast<size_t>(d + r)] = w;
        sum += w;
    }
    for (double& w : weights) {
        w /= sum;
    }
    return weights;
}

std::vector<double> gaussianSecondDerivativeKernel(double sigma, int32_t size) {
    const int32_t r = size / 2;
    const double variance = sigma * sigma;
    std::vector<double> weights = gaussianKernel(sigma, size);
    double sum = 0.0;
    for (int32_t d = -r; d <= r; ++d) {
        double& w = weights[static_cast<size_t>(d + r)];
        w *= (static_cast<double>(d) * d - variance) / (variance * variance);
        sum += w;
    }
    weights[static_cast<size_t>(r)] -= sum;
    return weights;
}

} // namespace slideio::processor::detail
