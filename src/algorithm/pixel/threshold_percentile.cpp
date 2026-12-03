// Requirements: UR-PIX-5, UR-QA-3, UR-EXE-1, UR-ALG-6, UR-ALG-8
#include <slideio/processor/algorithm/pixel/threshold.hpp>

#include "detail/bag.hpp"
#include "detail/builtin_factory.hpp"
#include "detail/builtin_operations.hpp"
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
        // total > 0 here. Integer counts decide; the fraction becomes a target count once.
        // percentile * total is exact for a whole-number percentile; dividing by 100 first
        // (0.07 * 100) can round past the exact target.
        const int64_t target = std::clamp<int64_t>(
            static_cast<int64_t>(std::ceil(percentile_ * static_cast<double>(total) / 100.0)), 1, total);
        int64_t cumulative = 0;
        for (size_t k = 0; k < counts.size(); ++k) {
            cumulative += counts[k];
            if (cumulative >= target) {
                return static_cast<int64_t>(k);
            }
        }
        return static_cast<int64_t>(counts.size()) - 1;
    }

    // The percentile_ member, and the "percentile" entry this class adds to the
    // parameter bag beyond the entries the base's accumulatedStateBytes()
    // counts: a map node holding a key and a value (112 bytes measured under
    // MSVC), budgeted as the base budgets a bag entry. thresholdBin() allocates
    // nothing.
    int64_t finaliseScratchBytes() const override {
        constexpr int64_t kBagEntryBytes = 256;
        return static_cast<int64_t>(sizeof(double)) + kBagEntryBytes;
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
    return std::make_shared<BuiltinFactory>(
        &percentileThresholdFromParameters,
        "Empirical quantile of the sample distribution: the smallest histogram bin whose cumulative count reaches "
        "ceil(percentile * count / 100); equals the quantile bin of a full in-memory histogram of the same slide",
        "O(n) in the number of samples, plus O(bins) per tile per channel and O(bins) per channel to finalise; "
        "two passes over the slide");
}

} // namespace detail

} // namespace slideio::processor
