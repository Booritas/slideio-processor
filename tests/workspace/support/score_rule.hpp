#pragma once

#include "pipeline/test_support/test_rules.hpp"

#include <slideio/processor/core/error.hpp>

#include <limits>
#include <memory>
#include <string>
#include <utility>

/// A test-only object rule for the runs of an object stage, built on the public headers alone.
namespace slideio::processor::testing_support {

/// Labels every object whose measurement `score` is above a threshold and skips the others.
/// The score is the producer's, or the one the stage `source` asserted when that is not empty.
class ScoreFlagRule : public ObjectRule {
public:
    static constexpr const char* kName = "object.test.flag";

    ScoreFlagRule(std::string label, double threshold, std::string source)
        : label_(std::move(label)), threshold_(threshold), source_(std::move(source)) {}
    const char* name() const noexcept override { return kName; }
    void validate(const RuleContext&, const StageDeclarationView& stage) override {
        if (!source_.empty() && !stage.dependsOnStage(source_.c_str())) {
            throw InvalidArgumentError(("parameter 'source' names stage \"" + source_ +
                                        "\", which the stage does not declare with dependsOn")
                                           .c_str());
        }
    }
    void prepare(RuleContext& context, const ObjectQuery&) override {
        id_ = context.labels().find(label_.c_str());
        if (!id_.isValid()) id_ = context.labels().add(label_.c_str());
        if (!source_.empty()) sourceStage_ = context.stageNamed(source_.c_str());
    }
    bool apply(const ObjectView& object, AnnotationSink& sink) override {
        double score = 0.0;
        const bool found = source_.empty() ? object.measurement("score", score)
                                           : object.assertedMeasurement("score", sourceStage_, score);
        if (!found || !(score > threshold_)) return false;
        sink.assertLabel(object.id(), id_);
        return true;
    }

private:
    std::string label_;
    double threshold_;
    std::string source_;
    LabelId id_;
    StageId sourceStage_;
};

/// The factory of ScoreFlagRule.
class ScoreFlagRuleFactory : public ObjectRuleFactory {
public:
    const char* name() const override { return ScoreFlagRule::kName; }
    ObjectRulePtr create(const OperationParameters& parameters) const override {
        const std::string label = parameters.getString("label", "");
        if (label.empty()) throw InvalidArgumentError("object.test.flag: the parameter 'label' is missing");
        double threshold = -std::numeric_limits<double>::infinity();
        parameters.getDouble("threshold", threshold);
        return std::make_unique<ScoreFlagRule>(label, threshold, parameters.getString("source", ""));
    }
    const char* description() const override { return "Labels the objects scored above a threshold."; }
    void forEachParameter(void (*visit)(const ParameterDescriptor&, void*), void* context) const override {
        visit(label_, context);
        visit(threshold_, context);
        visit(source_, context);
    }
    const char* correctnessReference() const override { return "Analytic"; }

private:
    ParameterDescriptor label_ = ParameterDescriptor::text("label").required();
    ParameterDescriptor threshold_ = ParameterDescriptor::real("threshold");
    ParameterDescriptor source_ = ParameterDescriptor::text("source");
};

/// Registers the rule and returns its name.
inline const char* registerScoreFlagRule() {
    registerRuleOnce(std::make_shared<ScoreFlagRuleFactory>());
    return ScoreFlagRule::kName;
}

} // namespace slideio::processor::testing_support
