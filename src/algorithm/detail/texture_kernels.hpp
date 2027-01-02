// Requirements: UR-SEG-19, UR-SEG-20
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

/// The texture kernels that measure.texture and pixel.texture share.
namespace slideio::processor::detail::texture {

/// The co-occurrence statistics of Haralick et al., in the order of Statistics.
inline constexpr std::array<const char*, 13> kStatisticNames = {
    "angularSecondMoment", "contrast",            "correlation",        "variance",   "inverseDifferenceMoment",
    "sumAverage",          "sumVariance",         "sumEntropy",         "entropy",    "differenceVariance",
    "differenceEntropy",   "informationMeasure1", "informationMeasure2"};
/// The value of each statistic, by its index in kStatisticNames.
using Statistics = std::array<double, kStatisticNames.size()>;

/// A step between two pixels, y pointing down.
struct Direction {
    int32_t dx;
    int32_t dy;
};
/// The directions of the pixel pairs, each scaled by the offset distance.
inline constexpr std::array<Direction, 4> kDirections = {{{1, 0}, {1, 1}, {0, 1}, {-1, 1}}};
/// The neighbours of a pixel by their bit in its local binary pattern:
/// counter-clockwise from the right one, y pointing down.
inline constexpr std::array<Direction, 8> kNeighbours = {
    {{1, 0}, {1, -1}, {0, -1}, {-1, -1}, {-1, 0}, {-1, 1}, {0, 1}, {1, 1}}};

/// The bins of the local binary patterns: the uniform ones by their number of
/// set bits, 0 to 8, and one for every other pattern.
inline constexpr size_t kPatternBins = 10;

/// The bin of each pattern, the rotation-invariant uniform mapping of Ojala et
/// al.: uniform with at most two changes between neighbouring bits, around the
/// circle.
constexpr std::array<uint8_t, 256> binsOfPatterns() {
    constexpr uint8_t kNonUniformBin = kPatternBins - 1;
    std::array<uint8_t, 256> bins{};
    for (uint32_t pattern = 0; pattern < 256; ++pattern) {
        uint8_t setBits = 0;
        int32_t changes = 0;
        for (uint32_t bit = 0; bit < 8; ++bit) {
            const uint32_t here = (pattern >> bit) & 1u;
            const uint32_t next = (pattern >> ((bit + 1) % 8)) & 1u;
            setBits = static_cast<uint8_t>(setBits + here);
            changes += here != next ? 1 : 0;
        }
        bins[pattern] = changes <= 2 ? setBits : kNonUniformBin;
    }
    return bins;
}
inline constexpr std::array<uint8_t, 256> kBinOfPattern = binsOfPatterns();

/// The level of a pixel that is not a sample; above every level.
inline constexpr uint8_t kNoLevel = 255;

/// The buffers statisticsOf() reuses from call to call, each sized by the
/// levels of the matrix.
struct StatisticsScratch {
    std::vector<double> marginal;
    std::vector<double> sums;        ///< by i + j
    std::vector<double> differences; ///< by |i - j|
};

/// One term of a Shannon entropy in bits; 0 for a probability of 0.
double entropyTerm(double probability);

/// The statistics of the symmetric co-occurrence matrix @p p, levels x levels,
/// row-major and of sum 1. One that is undefined is not finite.
Statistics statisticsOf(const double* p, int32_t levels, StatisticsScratch& scratch);

/// The grey level, 0 to levels - 1, of the sample @p v in the range of @p span
/// above @p lo; a sample outside the range gets the level at that end. Not for a
/// NaN sample nor an empty range: span is above 0. Where the range is wider than
/// a double can hold, v, lo and span are all passed halved.
uint8_t levelOf(double v, double lo, double span, int32_t levels);

/// The items of a comma-separated list; an empty text is one empty item.
std::vector<std::string> splitList(const std::string& text);

/// The offset distances of @p list: one to eight increasing integers between 1
/// and 64. Throws InvalidArgumentError, its message naming @p operationName and
/// the parameter distancesPx, on any other list.
std::vector<int32_t> parseDistances(const std::string& list, const char* operationName);

} // namespace slideio::processor::detail::texture
