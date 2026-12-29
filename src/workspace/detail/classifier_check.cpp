// Requirements: UR-CLS-2
#include <workspace/detail/classifier_check.hpp>

#include <slideio/processor/pipeline/operation_parameters.hpp>

#include <cstring>

namespace slideio::processor::detail {

ClassifierMismatch classifierMismatch(const char* rule, const OperationParameters& parameters,
                                      const char* classifier, const char* classMeasurement, int64_t bins) {
    if (rule == nullptr || std::strcmp(rule, "object.threshold_classes") != 0) return {};
    const std::string stage = " but stage \"" + std::string(classifier) + "\" ";
    if (std::strcmp(classMeasurement, "class") != 0) {
        return {"classMeasurement", "is \"" + std::string(classMeasurement) + "\"" + stage + "asserts \"class\""};
    }
    const int64_t produced = int64_t{parameters.getDoubleArray("cutoffs", nullptr, 0)} + 1;
    if (bins != produced) {
        return {"bins", "is " + std::to_string(bins) + stage + "produces " + std::to_string(produced) + " bins"};
    }
    return {};
}

} // namespace slideio::processor::detail
