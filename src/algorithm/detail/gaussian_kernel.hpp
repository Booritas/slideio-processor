// Requirements: UR-PIX-3, UR-PIX-13
#pragma once

#include <cstdint>
#include <vector>

namespace slideio::processor::detail {

/// The largest side of a Gaussian kernel the filters accept.
constexpr int32_t kMaximumGaussianKernel = 1025;

/// The size a sigma derives, 2 * ceil(3 * sigma) + 1, or 0 when that exceeds
/// kMaximumGaussianKernel. @p sigma must be finite and above 0.
int32_t derivedGaussianSize(double sigma);

/// exp(-d^2 / 2 sigma^2) for d from -size / 2 to size / 2, normalised to sum 1.
/// @p size must be odd and @p sigma large enough that sigma^2 does not underflow.
std::vector<double> gaussianKernel(double sigma, int32_t size);

/// The second derivative of the Gaussian at the same samples,
/// (d^2 - sigma^2) / sigma^4 times gaussianKernel()'s weight, with its sum
/// taken from the centre weight, so the kernel sums to zero up to rounding.
std::vector<double> gaussianSecondDerivativeKernel(double sigma, int32_t size);

} // namespace slideio::processor::detail
