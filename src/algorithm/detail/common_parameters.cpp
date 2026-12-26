// Requirements: UR-ALG-9
#include "detail/common_parameters.hpp"

#include "detail/histogram_threshold.hpp"

namespace slideio::processor::detail {

ParameterDescriptor targetLayerParameter() {
    return ParameterDescriptor::layerBinding("targetLayer")
        .defaultText("")
        .description("The layer the objects are written to; absent: the run's only bound layer");
}

ParameterDescriptor measurementsParameter(const char* defaultSelection) {
    return ParameterDescriptor::measurementSelection("measurements")
        .defaultText(defaultSelection)
        .description("The measurements recorded for each object");
}

void appendHistogramRange(std::vector<ParameterDescriptor>& parameters) {
    parameters.push_back(ParameterDescriptor::real("histogramMinimum")
                             .description("Lower end of the histogram range; given together with histogramMaximum"));
    parameters.push_back(ParameterDescriptor::real("histogramMaximum")
                             .description("Upper end of the histogram range, above histogramMinimum"));
    parameters.push_back(ParameterDescriptor::integer("binCount")
                             .defaultInt(HistogramRange{}.binCount)
                             .minimum(static_cast<double>(kMinimumBinCount))
                             .maximum(static_cast<double>(kMaximumBinCount))
                             .description("Number of bins of the histogram range; given only with a range"));
}

} // namespace slideio::processor::detail
