// Requirements: UR-CLS-2, UR-SPA-1, UR-SPA-2, UR-SPA-4
#pragma once

// Whether the classes a stage asserts are the ones a caller is about to read: the one check
// behind the rules object.score, object.neighbours, object.relate and object.overlap and
// Workspace::scoreSummary.
// Not installed.

#include <cstddef>
#include <cstdint>
#include <string>

namespace slideio::processor {
class OperationParameters;
class RuleContext;
class StageDeclarationView;
} // namespace slideio::processor

namespace slideio::processor::detail {

// The first parameter that does not fit, "classMeasurement" or "bins" from classifierMismatch(), and
// what is wrong with it, to follow the parameter's name in a message. `parameter` is null when
// everything fits.
struct ClassifierMismatch {
    const char* parameter = nullptr;
    std::string problem;
};

// Compares `classMeasurement` and `bins` with what the stage `classifier` asserts. Only
// object.threshold_classes is known: any other `rule`, or null for none, fits. `parameters` are
// the rule's. No pointer but `rule` may be null.
ClassifierMismatch classifierMismatch(const char* rule, const OperationParameters& parameters,
                                      const char* classifier, const char* classMeasurement, int64_t bins);

// Whether the stage `labelledBy` exists and `stage` declares it with dependsOn. For a rule with the
// parameters `labelledBy`, `label` and `classMeasurement`, which reads only the objects one
// classifier put in one class; a mismatch names `labelledBy`.
ClassifierMismatch undeclaredClassifier(const RuleContext& context, const StageDeclarationView& stage,
                                        const std::string& labelledBy);

// Sets `bin` to the index of `label` among the classes of the stage `labelledBy`, which exists, for
// the same rules. A stage that is not object.threshold_classes, a class it does not have and a
// measurement it does not assert are mismatches that name `labelledBy`, `label` or
// `classMeasurement`, and `bin` is then unchanged.
ClassifierMismatch findClassBin(const RuleContext& context, const std::string& labelledBy, const std::string& label,
                                const std::string& classMeasurement, size_t& bin);

} // namespace slideio::processor::detail
