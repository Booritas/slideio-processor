// Requirements: UR-CLS-2, UR-SPA-1, UR-SPA-2, UR-SPA-4
#include <workspace/detail/classifier_check.hpp>

#include <slideio/processor/core/ids.hpp>
#include <slideio/processor/pipeline/object_rule.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>

#include <cstring>
#include <vector>

namespace slideio::processor::detail {

namespace {

constexpr const char* kClassifier = "object.threshold_classes";

} // namespace

ClassifierMismatch classifierMismatch(const char* rule, const OperationParameters& parameters,
                                      const char* classifier, const char* classMeasurement, int64_t bins) {
    if (rule == nullptr || std::strcmp(rule, kClassifier) != 0) return {};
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

ClassifierMismatch undeclaredClassifier(const RuleContext& context, const StageDeclarationView& stage,
                                        const std::string& labelledBy) {
    const std::string named = "names stage \"" + labelledBy + "\", which ";
    if (!context.stageNamed(labelledBy.c_str()).isValid()) {
        return {"labelledBy", named + "the workspace does not have"};
    }
    if (!stage.dependsOnStage(labelledBy.c_str())) {
        return {"labelledBy", named + "the stage does not declare with dependsOn"};
    }
    return {};
}

ClassifierMismatch findClassBin(const RuleContext& context, const std::string& labelledBy, const std::string& label,
                                const std::string& classMeasurement, size_t& bin) {
    const char* rule = nullptr;
    OperationParameters parameters;
    if (!context.stageRule(context.stageNamed(labelledBy.c_str()), rule, parameters) ||
        std::strcmp(rule, kClassifier) != 0) {
        return {"labelledBy", "names stage \"" + labelledBy + "\", which does not run " + kClassifier};
    }
    const int32_t count = parameters.getStringArray("classes", nullptr, 0);
    std::vector<const char*> classes(static_cast<size_t>(count));
    parameters.getStringArray("classes", classes.data(), count);
    ClassifierMismatch mismatch =
        classifierMismatch(rule, parameters, labelledBy.c_str(), classMeasurement.c_str(), int64_t{count});
    if (mismatch.parameter != nullptr) return mismatch;

    std::string names;
    for (size_t i = 0; i < classes.size(); ++i) {
        if (label == classes[i]) {
            bin = i;
            return {};
        }
        names += (i == 0 ? "\"" : ", \"") + std::string(classes[i]) + "\"";
    }
    return {"label", "is \"" + label + "\" but stage \"" + labelledBy + "\" has the classes " + names};
}

} // namespace slideio::processor::detail
