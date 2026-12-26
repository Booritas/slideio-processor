// Requirements: UR-PIX-5, UR-QA-3, UR-EXE-1, UR-ALG-6, UR-ALG-8
#include <slideio/processor/algorithm/pixel/threshold.hpp>

#include "detail/bag.hpp"
#include "detail/builtin_factory.hpp"
#include "detail/builtin_operations.hpp"
#include "detail/common_parameters.hpp"
#include "detail/histogram_threshold.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

namespace slideio::processor {

namespace {

constexpr const char* kName = "pixel.threshold_percentile";

// The histogram machinery is detail::HistogramThresholdOperation; the
// empirical-quantile rule is the whole of what this operation adds.
class PercentileThresholdOperation : public detail::HistogramThresholdOperation {
public:
    PercentileThresholdOperation(double percentile, ThresholdDirection direction,
                                 const detail::HistogramRange& range)
        : HistogramThresholdOperation(kName, direction, range), percentile_(percentile) {
        if (!std::isfinite(percentile) || percentile < 0.0 || percentile > 100.0) {
            fail("parameter 'percentile' must be from 0 to 100");
        }
        parameters_.setDouble("percentile", percentile);
    }

protected:
    int64_t thresholdBin(const std::vector<int64_t>& counts) const override {
        int64_t total = 0;
        for (int64_t c : counts) {
            total += c;
        }
        // total > 0 here. Integer counts decide; the fraction becomes a count target once,
        // exact at every total (detail::percentileTarget).
        const int64_t target = detail::percentileTarget(percentile_, total);
        int64_t cumulative = 0;
        for (size_t k = 0; k < counts.size(); ++k) {
            cumulative += counts[k];
            if (cumulative >= target) {
                return static_cast<int64_t>(k);
            }
        }
        return static_cast<int64_t>(counts.size()) - 1;
    }

    // The percentile_ member and the "percentile" entry this class adds to
    // the parameter bag. thresholdBin() allocates nothing.
    int64_t finaliseScratchBytes() const override {
        return static_cast<int64_t>(sizeof(double)) + detail::kBagEntryBytes;
    }

private:
    double percentile_;
};

OperationPtr percentileThresholdFromParameters(const OperationParameters& parameters) {
    detail::BagReader bag(kName, parameters);
    const double percentile = bag.getDouble("percentile", 50.0);
    const ThresholdDirection direction =
        bag.getEnum("direction", ThresholdDirection::Above, detail::kThresholdDirectionSpellings, 2);
    const detail::HistogramRange range = detail::readHistogramRange(bag, parameters);
    bag.finish();
    return std::make_shared<PercentileThresholdOperation>(percentile, direction, range);
}

} // namespace

OperationPtr makePercentileThreshold(double percentile, ThresholdDirection direction) {
    return std::make_shared<PercentileThresholdOperation>(percentile, direction, detail::HistogramRange{});
}

namespace detail {

OperationFactoryPtr makePercentileThresholdFactory() {
    std::vector<ParameterDescriptor> parameters = {
        ParameterDescriptor::real("percentile")
            .defaultReal(50.0)
            .minimum(0.0)
            .maximum(100.0)
            .description("The percentile of the samples taken as the threshold"),
        ParameterDescriptor::enumeration("direction", kThresholdDirectionSpellings, 2)
            .defaultText("Above")
            .description("Which side of the threshold is foreground")};
    appendHistogramRange(parameters);
    return std::make_shared<BuiltinFactory>(
        BuiltinDescription{"Thresholds each channel at a percentile of its sample distribution over the whole slide.",
                           std::move(parameters)},
        &percentileThresholdFromParameters,
        "Empirical quantile of the sample distribution: the smallest histogram bin whose cumulative count reaches "
        "ceil(percentile * count / 100); equals the quantile bin of a full in-memory histogram of the same slide",
        "O(n) in the number of samples, plus O(bins) per tile per channel and O(bins) per channel to finalise; "
        "two passes over the slide");
}

} // namespace detail

} // namespace slideio::processor
