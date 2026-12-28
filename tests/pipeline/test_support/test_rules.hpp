#pragma once

#include <slideio/processor/pipeline/object_rule.hpp>
#include <slideio/processor/pipeline/operation_catalog.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/pipeline/parameter_descriptor.hpp>

#include <memory>
#include <string>
#include <utility>

/// Test-only object rules, built on the public headers alone.
namespace slideio::processor::testing_support {

/// The rule testRuleFactory() creates: labels every object it is given.
class FlagRule : public ObjectRule {
public:
    FlagRule(std::string name, std::string label) : name_(std::move(name)), label_(std::move(label)) {}
    const char* name() const noexcept override { return name_.c_str(); }
    void validate(const RuleContext&, const StageDeclarationView&) override {}
    void prepare(RuleContext& context, const ObjectQuery&) override {
        id_ = context.labels().find(label_.c_str());
        if (!id_.isValid()) {
            id_ = context.labels().add(label_.c_str());
        }
    }
    bool apply(const ObjectView& object, AnnotationSink& sink) override {
        sink.assertLabel(object.id(), id_);
        return true;
    }

private:
    std::string name_;
    std::string label_;
    LabelId id_;
};

/// A factory of FlagRule with one required string parameter, `label`.
class FlagRuleFactory : public ObjectRuleFactory {
public:
    explicit FlagRuleFactory(std::string name, const char* reference = "Analytic")
        : name_(std::move(name)), reference_(reference), label_(ParameterDescriptor::text("label").required()) {}
    const char* name() const override { return name_.c_str(); }
    ObjectRulePtr create(const OperationParameters& parameters) const override {
        return std::make_unique<FlagRule>(name_, parameters.getString("label", ""));
    }
    const char* description() const override { return "Flags."; }
    void forEachParameter(void (*visit)(const ParameterDescriptor&, void*), void* context) const override {
        visit(label_, context);
    }
    const char* correctnessReference() const override { return reference_; }

private:
    std::string name_;
    const char* reference_;
    ParameterDescriptor label_;
};

/// Registers a rule factory unless its name is a rule already: the catalog is a
/// process singleton and tests may repeat.
inline void registerRuleOnce(const ObjectRuleFactoryPtr& factory) {
    if (!OperationCatalog::instance().isRule(factory->name())) {
        OperationCatalog::instance().registerRuleFactory(factory);
    }
}

/// Registers FlagRuleFactory as `object.test.flag` and returns that name.
inline const char* registerTestRule() {
    registerRuleOnce(std::make_shared<FlagRuleFactory>("object.test.flag"));
    return "object.test.flag";
}

} // namespace slideio::processor::testing_support
