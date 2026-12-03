// Requirements: UR-PIX-5, UR-QA-3, UR-EXE-1, UR-ALG-6, UR-ALG-8
#include <slideio/processor/algorithm/pixel/threshold.hpp>

#include "detail/bag.hpp"
#include "detail/builtin_factory.hpp"
#include "detail/builtin_operations.hpp"
#include "detail/histogram_threshold.hpp"

#include <memory>
#include <vector>

namespace slideio::processor {

namespace {

constexpr const char* kName = "pixel.threshold_multi_otsu";

// The histogram machinery is detail::HistogramThresholdOperation; the
// multi-class rule is the whole of what this operation adds.
class MultiOtsuThresholdOperation : public detail::HistogramThresholdOperation {
public:
    // classes and cut arrive as read from a bag, so they are checked before
    // they are narrowed.
    MultiOtsuThresholdOperation(int64_t classes, int64_t cut, ThresholdDirection direction,
                                const detail::HistogramRange& range)
        : HistogramThresholdOperation(kName, direction, range) {
        if (classes < 2 || classes > 5) {
            fail("parameter 'classes' must be from 2 to 5");
        }
        if (cut < 1 || cut > classes - 1) {
            fail("parameter 'cut' must be from 1 to classes - 1");
        }
        classes_ = static_cast<int32_t>(classes);
        cut_ = static_cast<int32_t>(cut);
        parameters_.setInt("classes", classes).setInt("cut", cut);
    }

protected:
    int64_t thresholdBin(const std::vector<int64_t>& counts) const override {
        return detail::multiOtsuThresholdBin(counts, classes_, cut_);
    }

    // The classes_ and cut_ members, the "classes" and "cut" entries this
    // class adds to the parameter bag, and the search's scratch.
    int64_t finaliseScratchBytes() const override {
        return static_cast<int64_t>(2 * sizeof(int32_t)) + 2 * detail::kBagEntryBytes +
               detail::multiOtsuScratchBytes();
    }

private:
    int32_t classes_ = 3;
    int32_t cut_ = 2;
};

OperationPtr multiOtsuThresholdFromParameters(const OperationParameters& parameters) {
    detail::BagReader bag(kName, parameters);
    const int64_t classes = bag.getInt("classes", 3);
    // A missing cut is the top boundary of a valid classes; the constructor
    // refuses an invalid one, so it only needs a placeholder default here
    // (classes - 1 would overflow for INT64_MIN).
    const int64_t cut = bag.getInt("cut", (classes >= 2 && classes <= 5) ? classes - 1 : 1);
    const ThresholdDirection direction =
        bag.getEnum("direction", ThresholdDirection::Above, detail::kThresholdDirectionSpellings, 2);
    const detail::HistogramRange range = detail::readHistogramRange(bag, parameters);
    bag.finish();
    return std::make_shared<MultiOtsuThresholdOperation>(classes, cut, direction, range);
}

} // namespace

OperationPtr makeMultiOtsuThreshold(int32_t classes, int32_t cut, ThresholdDirection direction) {
    return std::make_shared<MultiOtsuThresholdOperation>(classes, cut, direction, detail::HistogramRange{});
}

namespace detail {

OperationFactoryPtr makeMultiOtsuThresholdFactory() {
    return std::make_shared<BuiltinFactory>(
        &multiOtsuThresholdFromParameters,
        "Liao P-S, Chen T-S, Chung P-C. A fast algorithm for multilevel thresholding. J Inf Sci Eng "
        "2001;17:713-727; equals the threshold of a full in-memory histogram of the same slide",
        "O(n) in the number of samples, plus O(bins) per tile per channel and O(bins + classes x min(bins, 1024)^2) "
        "per channel to finalise; two passes over the slide");
}

} // namespace detail

} // namespace slideio::processor
