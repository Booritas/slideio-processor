// Requirements: UR-PIX-5, UR-QA-3, UR-EXE-1, UR-ALG-6, UR-ALG-8
#include <slideio/processor/algorithm/pixel/threshold.hpp>

#include "detail/bag.hpp"
#include "detail/builtin_factory.hpp"
#include "detail/builtin_operations.hpp"
#include "detail/common_parameters.hpp"
#include "detail/histogram_threshold.hpp"

#include <memory>
#include <vector>

namespace slideio::processor {

namespace {

constexpr const char* kName = "pixel.threshold_otsu";

// The histogram machinery is detail::HistogramThresholdOperation; Otsu's rule
// is the whole of what this operation adds.
class OtsuThresholdOperation : public detail::HistogramThresholdOperation {
public:
    OtsuThresholdOperation(ThresholdDirection direction, const detail::HistogramRange& range)
        : HistogramThresholdOperation(kName, direction, range) {}

protected:
    int64_t thresholdBin(const std::vector<int64_t>& counts) const override {
        return detail::otsuThresholdBin(counts);
    }
};

OperationPtr otsuThresholdFromParameters(const OperationParameters& parameters) {
    detail::BagReader bag(kName, parameters);
    const ThresholdDirection direction =
        bag.getEnum("direction", ThresholdDirection::Above, detail::kThresholdDirectionSpellings, 2);
    const detail::HistogramRange range = detail::readHistogramRange(bag, parameters);
    bag.finish();
    return std::make_shared<OtsuThresholdOperation>(direction, range);
}

} // namespace

OperationPtr makeOtsuThreshold(ThresholdDirection direction) {
    return std::make_shared<OtsuThresholdOperation>(direction, detail::HistogramRange{});
}

namespace detail {

OperationFactoryPtr makeOtsuThresholdFactory() {
    std::vector<ParameterDescriptor> parameters = {
        ParameterDescriptor::enumeration("direction", kThresholdDirectionSpellings, 2)
            .defaultText("Above")
            .description("Which side of the threshold is foreground")};
    appendHistogramRange(parameters);
    return std::make_shared<BuiltinFactory>(
        BuiltinDescription{"Thresholds each channel by Otsu's method on a histogram of the whole slide.",
                           std::move(parameters)},
        &otsuThresholdFromParameters,
        "Otsu N. A threshold selection method from gray-level histograms. IEEE Trans SMC 1979;9:62-66; equals the "
        "threshold of a full in-memory histogram of the same slide",
        "O(n) in the number of samples, plus O(bins) per tile per channel and O(bins) per channel to finalise; "
        "two passes over the slide");
}

} // namespace detail

} // namespace slideio::processor
