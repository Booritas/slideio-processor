// Requirements: UR-SEG-19, UR-SEG-20
#include "detail/texture_kernels.hpp"

#include <slideio/processor/core/error.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <system_error>

namespace slideio::processor::detail::texture {

namespace {

constexpr int32_t kMaximumDistancePx = 64;
constexpr size_t kMaximumDistances = 8;

} // namespace

double entropyTerm(double probability) {
    return probability > 0.0 ? -probability * std::log2(probability) : 0.0;
}

Statistics statisticsOf(const double* p, int32_t levels, StatisticsScratch& scratch) {
    const auto count = static_cast<size_t>(levels);
    std::vector<double>& marginal = scratch.marginal;
    std::vector<double>& sums = scratch.sums;
    std::vector<double>& differences = scratch.differences;
    marginal.assign(count, 0.0);
    sums.assign(2 * count - 1, 0.0);
    differences.assign(count, 0.0);

    double angularSecondMoment = 0.0;
    double contrast = 0.0;
    double inverseDifferenceMoment = 0.0;
    double meanProduct = 0.0;
    double entropy = 0.0;
    for (size_t i = 0; i < count; ++i) {
        for (size_t j = 0; j < count; ++j) {
            const double pij = p[i * count + j];
            if (pij == 0.0) {
                continue;
            }
            const size_t difference = i > j ? i - j : j - i;
            const auto squaredDifference = static_cast<double>(difference * difference);
            angularSecondMoment += pij * pij;
            contrast += squaredDifference * pij;
            inverseDifferenceMoment += pij / (1.0 + squaredDifference);
            meanProduct += static_cast<double>(i * j) * pij;
            entropy += entropyTerm(pij);
            marginal[i] += pij;
            sums[i + j] += pij;
            differences[difference] += pij;
        }
    }

    double mean = 0.0;
    double marginalEntropy = 0.0;
    for (size_t i = 0; i < count; ++i) {
        mean += static_cast<double>(i) * marginal[i];
        marginalEntropy += entropyTerm(marginal[i]);
    }
    double variance = 0.0;
    double crossEntropy1 = 0.0; // of the matrix against the product of its margins
    double crossEntropy2 = 0.0; // of that product
    for (size_t i = 0; i < count; ++i) {
        if (marginal[i] == 0.0) {
            continue;
        }
        const double deviation = static_cast<double>(i) - mean;
        variance += deviation * deviation * marginal[i];
        for (size_t j = 0; j < count; ++j) {
            const double product = marginal[i] * marginal[j];
            if (product > 0.0) {
                const double bits = -std::log2(product);
                crossEntropy1 += p[i * count + j] * bits;
                crossEntropy2 += product * bits;
            }
        }
    }

    double sumAverage = 0.0;
    double sumEntropy = 0.0;
    for (size_t k = 0; k < sums.size(); ++k) {
        sumAverage += static_cast<double>(k) * sums[k];
        sumEntropy += entropyTerm(sums[k]);
    }
    double sumVariance = 0.0;
    for (size_t k = 0; k < sums.size(); ++k) {
        const double deviation = static_cast<double>(k) - sumAverage;
        sumVariance += deviation * deviation * sums[k];
    }

    double differenceAverage = 0.0;
    double differenceEntropy = 0.0;
    for (size_t k = 0; k < count; ++k) {
        differenceAverage += static_cast<double>(k) * differences[k];
        differenceEntropy += entropyTerm(differences[k]);
    }
    double differenceVariance = 0.0;
    for (size_t k = 0; k < count; ++k) {
        const double deviation = static_cast<double>(k) - differenceAverage;
        differenceVariance += deviation * deviation * differences[k];
    }

    // Of one level only, the variance and the marginal entropy are exactly 0.
    constexpr double kUndefined = std::numeric_limits<double>::quiet_NaN();
    const double correlation = variance > 0.0 ? (meanProduct - mean * mean) / variance : kUndefined;
    const double informationMeasure1 =
        marginalEntropy > 0.0 ? (entropy - crossEntropy1) / marginalEntropy : kUndefined;
    // Not negative but for rounding.
    const double information = std::max(0.0, crossEntropy2 - entropy);
    const double informationMeasure2 = std::sqrt(1.0 - std::exp(-2.0 * information));
    return {angularSecondMoment, contrast,            correlation,        variance, inverseDifferenceMoment,
            sumAverage,          sumVariance,         sumEntropy,         entropy,  differenceVariance,
            differenceEntropy,   informationMeasure1, informationMeasure2};
}

uint8_t levelOf(double v, double lo, double span, int32_t levels) {
    const double above = v - lo;
    // Multiplied first, so a sample on a level's lower boundary is not rounded
    // below it; divided first where the product is more than a double can hold.
    const double product = above * levels;
    const double position = std::isfinite(product) ? product / span : above / span * levels;
    // Tested before the conversion, which a position outside int32_t would not
    // survive. Between the ends it is positive, so the conversion rounds down.
    if (!(position > 0.0)) {
        return 0;
    }
    return static_cast<uint8_t>(position < levels ? static_cast<int32_t>(position) : levels - 1);
}

// The items of a comma-separated list; an empty text is one empty item.
std::vector<std::string> splitList(const std::string& text) {
    std::vector<std::string> items;
    size_t begin = 0;
    for (size_t end = text.find(','); end != std::string::npos; end = text.find(',', begin)) {
        items.push_back(text.substr(begin, end - begin));
        begin = end + 1;
    }
    items.push_back(text.substr(begin));
    return items;
}

std::vector<int32_t> parseDistances(const std::string& list, const char* operationName) {
    std::vector<int32_t> distances;
    for (const std::string& item : splitList(list)) {
        int32_t distance = 0;
        const char* end = item.data() + item.size();
        const std::from_chars_result parsed = std::from_chars(item.data(), end, distance);
        const int32_t previous = distances.empty() ? 0 : distances.back();
        if (parsed.ec != std::errc() || parsed.ptr != end || distance <= previous || distance > kMaximumDistancePx ||
            distances.size() == kMaximumDistances) {
            throw InvalidArgumentError((std::string(operationName) +
                                        ": parameter 'distancesPx' must list one to eight increasing integers "
                                        "between 1 and 64")
                                           .c_str());
        }
        distances.push_back(distance);
    }
    return distances;
}

} // namespace slideio::processor::detail::texture
