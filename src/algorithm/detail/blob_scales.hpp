// Requirements: UR-PIX-13, UR-SEG-21
#pragma once

#include <slideio/processor/algorithm/pixel/filter.hpp>
#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/geometry.hpp>

#include "detail/separable.hpp"

#include <cstdint>
#include <vector>

namespace slideio::processor::detail {

constexpr double kMinimumBlobSigma = 0.5;
constexpr int32_t kMaximumBlobScales = 16;
constexpr const char* kBlobScalesRule = "must be from 1 to 16";
/// The values of BlobPolarity as parameters spell them, in enumerator order.
constexpr const char* const kPolaritySpellings[] = {"Bright", "Dark"};
constexpr int32_t kPolarityCount = 2;

/// One scale: its sigma and the two passes whose sum is the Laplacian of the
/// Gaussian, g''(x) g(y) and g(x) g''(y). The derivative passes subtract the
/// window's centre, so equal samples give exactly 0.
struct BlobScale {
    double sigma;
    SeparableFilter alongX;
    SeparableFilter alongY;
};

/// Throws InvalidArgumentError, its message starting with @p operationName,
/// for the first value of a scale set or polarity that is out of range. The
/// parameters are named sigmaMinPx, sigmaMaxPx, scales and polarity.
void checkBlobParameters(const char* operationName, double sigmaMin, double sigmaMax, int32_t scales,
                         BlobPolarity polarity);

/// The scales from the smallest sigma to the largest, spaced geometrically, for
/// values checkBlobParameters() accepts. The ends are the values given and none
/// exceeds the largest, so no kernel is wider than blobReach().
std::vector<BlobScale> makeBlobScales(double sigmaMin, double sigmaMax, int32_t count);

/// How far from a pixel its response reads: the last scale's kernel radius.
int32_t blobReach(const std::vector<BlobScale>& scales);

/// The largest scale-normalised response over @p scales of plane @p plane of
/// @p input, which covers @p haloRectAtLevel, at every pixel of
/// @p outRectAtLevel; the smallest scale wins a tie, and a NaN at any scale
/// gives NaN. The input must hold the out rect grown by blobReach(), else
/// InternalError. @p best and @p winner hold a value per pixel of the out rect,
/// row-major; @p winner takes the index of the winning scale and may be null.
/// @p alongX and @p alongY are scratch, resized here to the out rect.
void blobResponse(const std::vector<BlobScale>& scales, BlobPolarity polarity, const BlockView& input, int32_t plane,
                  const Rect64& haloRectAtLevel, const Rect64& outRectAtLevel, double* best, uint8_t* winner,
                  std::vector<double>& alongX, std::vector<double>& alongY);

} // namespace slideio::processor::detail
