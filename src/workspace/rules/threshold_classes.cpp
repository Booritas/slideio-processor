// Requirements: UR-CLS-1, UR-STG-14, UR-ALG-9
#include <workspace/rules/builtin_rules.hpp>

#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/measurement.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/pipeline/parameter_descriptor.hpp>

#include <algorithm/detail/bag.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace slideio::processor::detail {

namespace {

constexpr const char* kName = "object.threshold_classes";
constexpr const char* kSkip = "skip";

struct Values {
    std::string measurement;
    std::vector<double> cutoffs;
    std::vector<std::string> classes;
    std::string missing;
    std::string source;
};

[[noreturn]] void refuse(const char* key, const std::string& problem) {
    throw InvalidArgumentError((std::string(kName) + ": parameter '" + key + "' " + problem).c_str());
}

// ASCII case folded, as the vocabulary compares label names.
std::string folded(std::string name) {
    for (char& c : name) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return name;
}

// The index of the class `missing` names; the number of classes when it names none.
size_t missingBin(const Values& values) {
    const std::vector<std::string>& classes = values.classes;
    return static_cast<size_t>(std::find(classes.begin(), classes.end(), values.missing) - classes.begin());
}

// What the values may be, as far as they tell without a workspace.
void checkValues(const Values& values) {
    const std::vector<double>& cutoffs = values.cutoffs;
    const std::vector<std::string>& classes = values.classes;
    if (values.measurement.empty()) refuse("measurement", "must not be empty");
    if (cutoffs.empty()) refuse("cutoffs", "must hold at least one value");
    for (size_t i = 0; i < cutoffs.size(); ++i) {
        if (!std::isfinite(cutoffs[i]) || (i > 0 && !(cutoffs[i - 1] < cutoffs[i]))) {
            refuse("cutoffs", "must be finite and strictly ascending");
        }
    }
    if (classes.size() != cutoffs.size() + 1) {
        refuse("classes", "must name one class more than there are cutoffs");
    }
    std::set<std::string> seen;
    for (const std::string& name : classes) {
        if (name.empty()) refuse("classes", "must not hold an empty name");
        if (name == kSkip) refuse("classes", "must not name a class \"skip\", which `missing` reserves");
        if (!seen.insert(folded(name)).second) refuse("classes", "must not name a class twice");
    }
    if (values.missing != kSkip && missingBin(values) == classes.size()) {
        refuse("missing", "must be \"skip\" or one of the classes");
    }
}

// Takes values checkValues() has passed.
class ThresholdClassesRule : public ObjectRule {
public:
    explicit ThresholdClassesRule(Values values) : values_(std::move(values)) {}

    const char* name() const noexcept override { return kName; }

    void validate(const RuleContext& context, const StageDeclarationView& stage) override {
        if (values_.source.empty()) return;
        const std::string named = "names stage \"" + values_.source + "\", which ";
        if (!stage.dependsOnStage(values_.source.c_str())) {
            refuse("source", named + "the stage does not declare with dependsOn");
        }
        if (!context.stageNamed(values_.source.c_str()).isValid()) {
            refuse("source", named + "the workspace does not have");
        }
    }

    void prepare(RuleContext& context, const ObjectQuery&) override {
        labels_.clear();
        for (const std::string& name : values_.classes) {
            LabelId label = context.labels().find(name.c_str());
            if (!label.isValid()) label = context.labels().add(name.c_str());
            labels_.push_back(label);
        }
        if (!values_.source.empty()) sourceStage_ = context.stageNamed(values_.source.c_str());
    }

    bool apply(const ObjectView& object, AnnotationSink& sink) override {
        const char* const measurement = values_.measurement.c_str();
        double value = 0.0;
        const bool found = values_.source.empty() ? object.measurement(measurement, value)
                                                  : object.assertedMeasurement(measurement, sourceStage_, value);
        size_t bin = 0;
        if (found && !std::isnan(value)) {  // a NaN is in no bin
            const std::vector<double>& cutoffs = values_.cutoffs;
            bin = static_cast<size_t>(std::upper_bound(cutoffs.begin(), cutoffs.end(), value) - cutoffs.begin());
        } else if (values_.missing == kSkip) {
            return false;
        } else {
            bin = missingBin(values_);
        }
        sink.assertLabel(object.id(), labels_[bin]);
        sink.assertMeasurement(object.id(), "class", static_cast<double>(bin), MeasurementUnit::Dimensionless);
        return true;
    }

private:
    Values values_;
    std::vector<LabelId> labels_;  // of the classes, in their order
    StageId sourceStage_;          // of `source`, when it is not empty
};

class ThresholdClassesFactory : public ObjectRuleFactory {
public:
    const char* name() const override { return kName; }

    // Refuses every value it can tell is wrong without a workspace, so that a SlideRun refuses
    // it before anything is created; whether `source` names a usable stage is validate()'s.
    ObjectRulePtr create(const OperationParameters& parameters) const override {
        BagReader bag(kName, parameters);
        Values values;
        const char* const measurement = bag.getString("measurement", nullptr);
        if (measurement == nullptr) bag.throwBadValue("measurement", "is required");
        values.measurement = measurement;
        if (!bag.getDoubleArray("cutoffs", values.cutoffs)) bag.throwBadValue("cutoffs", "is required");
        if (!bag.getStringArray("classes", values.classes)) bag.throwBadValue("classes", "is required");
        values.missing = bag.getString("missing", kSkip);
        values.source = bag.getString("source", "");
        bag.finish();
        checkValues(values);
        return std::make_unique<ThresholdClassesRule>(std::move(values));
    }

    const char* description() const override {
        return "Bins a measurement by ascending cut-offs and asserts the bin's class label and the bin index as "
               "`class`.";
    }

    void forEachParameter(void (*visit)(const ParameterDescriptor&, void*), void* context) const override {
        for (const ParameterDescriptor& parameter : parameters_) visit(parameter, context);
    }

    const char* correctnessReference() const override {
        return "Analytic: bin k holds cutoffs[k-1] <= v < cutoffs[k]";
    }

private:
    const std::vector<ParameterDescriptor> parameters_ = {
        ParameterDescriptor::text("measurement").required().description("Name of the measurement read from each object"),
        ParameterDescriptor::realArray("cutoffs")
            .required()
            .description("Bin boundaries, strictly ascending, at least one; a value on a boundary is in the upper bin"),
        ParameterDescriptor::stringArray("classes")
            .required()
            .description("Label of each bin, one more than there are cutoffs, no name twice, none \"skip\""),
        ParameterDescriptor::text("missing").defaultText(kSkip).description(
            "What an object without the measurement gets: \"skip\" leaves it unannotated and counts it, a name from "
            "classes gives it that class"),
        ParameterDescriptor::text("source").defaultText("").description(
            "The stage whose asserted measurement is read, named with dependsOn too; empty: the value the object's "
            "producer wrote")};
};

} // namespace

ObjectRuleFactoryPtr makeThresholdClassesFactory() { return std::make_shared<ThresholdClassesFactory>(); }

} // namespace slideio::processor::detail
