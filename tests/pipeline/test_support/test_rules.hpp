#pragma once

#include <slideio/processor/core/block_view.hpp>
#include <slideio/processor/core/error.hpp>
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

/// The rule RasterRuleFactory creates: annotates nothing and writes one 2 x 2 Float64
/// tile of `value` in finish(), and then throws there when `failInFinish`.
class RasterRule : public ObjectRule {
public:
    RasterRule(double value, bool failInFinish) : value_(value), failInFinish_(failInFinish) {}
    const char* name() const noexcept override { return "object.test.raster"; }
    void validate(const RuleContext&, const StageDeclarationView&) override {}
    void prepare(RuleContext&, const ObjectQuery&) override {}
    bool apply(const ObjectView&, AnnotationSink&) override { return true; }
    void finish(RuleContext& context) override {
        RasterSink* sink = context.raster();
        if (sink == nullptr) {
            throw InternalError("object.test.raster: no raster sink");
        }
        double samples[] = {value_, value_, value_, value_};
        const BlockPlane plane{samples, DataType::Float64, 2 * sizeof(double), 0};
        sink->writeTile(BlockView(2, 2, Rect64{0, 0, 2, 2}, 0, &plane, 1));
        if (failInFinish_) {
            throw InvalidArgumentError("object.test.raster: failed in finish");
        }
    }

private:
    double value_;
    bool failInFinish_;
};

/// A factory of RasterRule, with the parameters `value` (7.0) and `failInFinish` (false).
class RasterRuleFactory : public ObjectRuleFactory {
public:
    RasterRuleFactory()
        : value_(ParameterDescriptor::real("value").defaultReal(7.0)),
          failInFinish_(ParameterDescriptor::boolean("failInFinish").defaultBool(false)) {}
    const char* name() const override { return "object.test.raster"; }
    ObjectRulePtr create(const OperationParameters& parameters) const override {
        double value = 7.0;
        bool failInFinish = false;
        parameters.getDouble("value", value);  // unchanged when absent
        parameters.getBool("failInFinish", failInFinish);
        return std::make_unique<RasterRule>(value, failInFinish);
    }
    const char* description() const override { return "Writes a raster."; }
    void forEachParameter(void (*visit)(const ParameterDescriptor&, void*), void* context) const override {
        visit(value_, context);
        visit(failInFinish_, context);
    }
    const char* correctnessReference() const override { return "Analytic"; }
    bool writtenRasterFormat(DataType& type, int32_t& planeCount) const override {
        type = DataType::Float64;
        planeCount = 1;
        return true;
    }

private:
    ParameterDescriptor value_;
    ParameterDescriptor failInFinish_;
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

/// Registers RasterRuleFactory as `object.test.raster` and returns that name.
inline const char* registerRasterTestRule() {
    registerRuleOnce(std::make_shared<RasterRuleFactory>());
    return "object.test.raster";
}

} // namespace slideio::processor::testing_support
