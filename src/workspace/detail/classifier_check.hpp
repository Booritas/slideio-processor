// Requirements: UR-CLS-2
#pragma once

// Whether the classes a stage asserts are the ones a caller is about to read: the one check
// behind the rules object.score and object.neighbours and Workspace::scoreSummary. Not installed.

#include <cstdint>
#include <string>

namespace slideio::processor {
class OperationParameters;
} // namespace slideio::processor

namespace slideio::processor::detail {

// The first parameter that does not fit, "classMeasurement" or "bins", and what is wrong with it,
// to follow the parameter's name in a message. `parameter` is null when everything fits.
struct ClassifierMismatch {
    const char* parameter = nullptr;
    std::string problem;
};

// Compares `classMeasurement` and `bins` with what the stage `classifier` asserts. Only
// object.threshold_classes is known: any other `rule`, or null for none, fits. `parameters` are
// the rule's. No pointer but `rule` may be null.
ClassifierMismatch classifierMismatch(const char* rule, const OperationParameters& parameters,
                                      const char* classifier, const char* classMeasurement, int64_t bins);

} // namespace slideio::processor::detail
