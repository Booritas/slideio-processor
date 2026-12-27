// Requirements: UR-ALG-9
#pragma once

#include <slideio/processor/pipeline/parameter_descriptor.hpp>

#include <vector>

namespace slideio::processor::detail {

/// The 'targetLayer' of an operation that produces objects.
ParameterDescriptor targetLayerParameter();

/// The 'measurements' of an operation that measures its objects;
/// @p defaultSelection is what its parser takes when the key is absent.
ParameterDescriptor measurementsParameter(const char* defaultSelection);

/// An enumeration named @p name of the sample types' dataTypeName() spellings,
/// which dataTypeFromName() reads; no default and no description yet.
ParameterDescriptor dataTypeParameter(const char* name);

/// Appends the three keys readHistogramRange() reads: 'histogramMinimum',
/// 'histogramMaximum' and 'binCount'.
void appendHistogramRange(std::vector<ParameterDescriptor>& parameters);

} // namespace slideio::processor::detail
