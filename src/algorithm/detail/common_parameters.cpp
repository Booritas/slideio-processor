// Requirements: UR-ALG-9
#include "detail/common_parameters.hpp"

#include <slideio/processor/core/data_type.hpp>

#include "detail/histogram_threshold.hpp"

#include <cstdint>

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

ParameterDescriptor dataTypeParameter(const char* name) {
    std::vector<const char*> spellings;
    for (int32_t i = 0; i < static_cast<int32_t>(DataType::Unknown); ++i) {
        spellings.push_back(dataTypeName(static_cast<DataType>(i)));
    }
    return ParameterDescriptor::enumeration(name, spellings.data(), static_cast<int32_t>(spellings.size()));
}

void appendHistogramRange(std::vector<ParameterDescriptor>& parameters) {
    parameters.push_back(ParameterDescriptor::real("histogramMinimum")
                             .description("Lower end of the histogram range; given together with histogramMaximum"));
    parameters.push_back(ParameterDescriptor::real("histogramMaximum")
                             .description("Upper end of the histogram range, above histogramMinimum"));
    parameters.push_back(ParameterDescriptor::integer("binCount")
                             .minimum(static_cast<double>(kMinimumBinCount))
                             .maximum(static_cast<double>(kMaximumBinCount))
                             .description("Number of bins of the histogram range, given only with a range; absent: 256"));
}

} // namespace slideio::processor::detail
