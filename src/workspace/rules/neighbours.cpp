// Requirements: UR-SPA-1, UR-STG-14, UR-ALG-9
#include <workspace/rules/builtin_rules.hpp>

#include <workspace/detail/classifier_check.hpp>
#include <workspace/rules/detail/polygon_distance.hpp>

#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/core/measurement.hpp>
#include <slideio/processor/core/object_query.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/pipeline/parameter_descriptor.hpp>

#include <algorithm/detail/bag.hpp>
#include <algorithm/detail/polygon_centroid.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace slideio::processor::detail {

namespace {

constexpr const char* kName = "object.neighbours";
constexpr const char* kClassifier = "object.threshold_classes";
// More than any distance on a slide: an object's anchor fits 32 bits a coordinate. It keeps the
// grown box inside int64 whatever the radius.
constexpr double kMaxReach = 1099511627776.0;  // 2^40

struct Values {
    double radiusPx = 0.0;
    std::string layer;
    std::string label;
    std::string labelledBy;
    std::string classMeasurement;
    std::string prefix;
};

[[noreturn]] void refuse(const char* key, const std::string& problem) {
    throw InvalidArgumentError((std::string(kName) + ": parameter '" + key + "' " + problem).c_str());
}

// What the values may be, as far as they tell without a workspace.
void checkValues(const Values& values) {
    if (!std::isfinite(values.radiusPx) || values.radiusPx <= 0.0) {
        refuse("radiusPx", "must be finite and above 0");
    }
    if (!values.label.empty() && values.labelledBy.empty()) {
        refuse("label", "needs the stage that asserted it, in labelledBy");
    }
    if (values.label.empty() && !values.labelledBy.empty()) {
        refuse("labelledBy", "needs the class to count, in label");
    }
    if (values.classMeasurement.empty()) refuse("classMeasurement", "must not be empty");
    if (values.prefix.empty()) refuse("prefix", "must not be empty");
    if (values.prefix.back() == '.') refuse("prefix", "must not end with a dot");
}

// How far to grow a box so that the query returns every object within the radius. The query need
// not return an object that only touches the box, so the reach is the smallest whole number above
// the radius, not its ceiling: an object at exactly a whole radius counts.
int64_t reachOf(double radiusPx) {
    return static_cast<int64_t>(std::floor(std::min(radiusPx, kMaxReach))) + 1;
}

Rect64 grown(const Rect64& box, int64_t by) {
    return Rect64{box.x - by, box.y - by, box.width + 2 * by, box.height + 2 * by};
}

// The pool objects within the radius of one object, and the nearest of them.
struct Neighbours {
    int64_t count = 0;
    int64_t touching = 0;
    double distance = std::numeric_limits<double>::infinity();
    ObjectId nearest;
    double nearestX = 0.0;  // its centroid
    double nearestY = 0.0;
};

// Takes values checkValues() has passed.
class NeighboursRule : public ObjectRule {
public:
    explicit NeighboursRule(Values values) : values_(std::move(values)), reach_(reachOf(values_.radiusPx)) {}

    const char* name() const noexcept override { return kName; }

    void validate(const RuleContext& context, const StageDeclarationView& stage) override {
        if (!values_.layer.empty()) {
            const std::string layer = "names layer \"" + values_.layer + "\", which ";
            if (!context.layerNamed(values_.layer.c_str()).isValid()) {
                refuse("layer", layer + "the workspace does not have");
            }
            if (!stage.readsLayerNamed(values_.layer.c_str())) {
                refuse("layer", layer + "the stage does not declare with readsLayer");
            }
        }
        if (!filtered()) return;
        const char* const stageName = values_.labelledBy.c_str();
        const std::string classifier = "names stage \"" + values_.labelledBy + "\", which ";
        if (!context.stageNamed(stageName).isValid()) refuse("labelledBy", classifier + "the workspace does not have");
        if (!stage.dependsOnStage(stageName)) {
            refuse("labelledBy", classifier + "the stage does not declare with dependsOn");
        }
        binOfLabel(context);
    }

    void prepare(RuleContext& context, const ObjectQuery& selection) override {
        context_ = &context;
        pool_ = values_.layer.empty() ? selection.layerValue() : context.layerNamed(values_.layer.c_str());
        if (!context.pixelSizeMicrometres(pixelSize_)) pixelSize_ = 0.0;
        if (!filtered()) return;
        classifier_ = context.stageNamed(values_.labelledBy.c_str());
        bin_ = static_cast<double>(binOfLabel(context));
        label_ = context.labels().find(values_.label.c_str());
    }

    bool apply(const ObjectView& object, AnnotationSink& sink) override {
        context_->cancellation().throwIfCancelled();
        const Polygon& outline = object.record().geometry();
        if (outline.isEmpty()) return false;
        const Neighbours found = neighboursOf(object.id(), outline);

        const auto figure = [&](const std::string& name, double value, MeasurementUnit unit) {
            sink.assertMeasurement(object.id(), (values_.prefix + "." + name).c_str(), value, unit);
        };
        const auto length = [&](const std::string& name, double pixels) {
            figure(name, pixels, MeasurementUnit::Pixels);
            if (pixelSize_ > 0.0) figure(name + ".um", pixels * pixelSize_, MeasurementUnit::Micrometres);
        };
        figure("count", static_cast<double>(found.count), MeasurementUnit::Dimensionless);
        figure("touching", static_cast<double>(found.touching), MeasurementUnit::Dimensionless);
        if (found.count > 0) {
            double x = 0.0;
            double y = 0.0;
            centroidOf(outline, x, y);
            length("distance", found.distance);
            length("centroidDistance", std::hypot(found.nearestX - x, found.nearestY - y));
        }
        return true;
    }

private:
    // Whether only the objects of one class count.
    bool filtered() const { return !values_.label.empty(); }

    // The index of `label` among the classes of the stage `labelledBy`, which exists. Refuses a
    // stage that is no classifier, a class it does not have and a measurement it does not assert.
    size_t binOfLabel(const RuleContext& context) const {
        const char* rule = nullptr;
        OperationParameters parameters;
        const StageId classifier = context.stageNamed(values_.labelledBy.c_str());
        if (!context.stageRule(classifier, rule, parameters) || std::strcmp(rule, kClassifier) != 0) {
            refuse("labelledBy", "names stage \"" + values_.labelledBy + "\", which does not run " + kClassifier);
        }
        const int32_t count = parameters.getStringArray("classes", nullptr, 0);
        std::vector<const char*> classes(static_cast<size_t>(count));
        parameters.getStringArray("classes", classes.data(), count);
        const ClassifierMismatch mismatch = classifierMismatch(
            rule, parameters, values_.labelledBy.c_str(), values_.classMeasurement.c_str(), int64_t{count});
        if (mismatch.parameter != nullptr) refuse(mismatch.parameter, mismatch.problem);

        std::string names;
        for (size_t bin = 0; bin < classes.size(); ++bin) {
            if (values_.label == classes[bin]) return bin;
            names += (bin == 0 ? "\"" : ", \"") + std::string(classes[bin]) + "\"";
        }
        refuse("label",
               "is \"" + values_.label + "\" but stage \"" + values_.labelledBy + "\" has the classes " + names);
    }

    // Whether the classifier itself put the object in the class. The query's label does not tell:
    // it matches a label of that name whichever stage asserted it.
    bool inClass(const ObjectRecord& candidate) const {
        double value = 0.0;
        // Bin b holds b <= value < b + 1.
        return context_->view(candidate).assertedMeasurement(values_.classMeasurement.c_str(), classifier_, value) &&
               std::floor(value) == bin_;
    }

    // Nothing of the stage's selection but its layer applies to the pool.
    Neighbours neighboursOf(const ObjectId& self, const Polygon& outline) const {
        Neighbours found;
        // A label the vocabulary does not hold is on no object.
        if (filtered() && !label_.isValid()) return found;
        const Rect64 box = outline.boundingBox();
        ObjectQuery query;
        query.layer(pool_).intersecting(grown(box, reach_)).visibility(StageVisibility::CompletedOnly);
        if (filtered()) query.label(label_);
        const CursorPtr cursor = context_->objects().query(query);
        while (cursor->next()) {
            context_->cancellation().throwIfCancelled();
            const ObjectRecord& candidate = cursor->current();
            if (candidate.id() == self) continue;
            const Polygon& other = candidate.geometry();
            if (other.isEmpty() || boxDistance(box, other.boundingBox()) > values_.radiusPx) continue;
            if (filtered() && !inClass(candidate)) continue;
            const double distance = edgeDistance(outline, other);
            if (distance > values_.radiusPx) continue;
            ++found.count;
            if (distance == 0.0) ++found.touching;
            // The smaller id wins a tie, whatever order the cursor has.
            if (distance < found.distance || (distance == found.distance && candidate.id() < found.nearest)) {
                found.distance = distance;
                found.nearest = candidate.id();
                centroidOf(other, found.nearestX, found.nearestY);
            }
        }
        return found;
    }

    Values values_;
    int64_t reach_;
    const RuleContext* context_ = nullptr;  // from prepare(); it outlives the pass
    LayerId pool_;
    StageId classifier_;  // of `labelledBy`; it, bin_ and label_ are set when filtered()
    double bin_ = 0.0;    // the index of `label` among its classes
    LabelId label_;       // invalid when the vocabulary does not hold `label`
    double pixelSize_ = 0.0;  // micrometres; 0 when not known
};

class NeighboursFactory : public ObjectRuleFactory {
public:
    const char* name() const override { return kName; }

    // Refuses every value it can tell is wrong without a workspace; whether `layer` and
    // `labelledBy` name what the stage declares, and `label` a class, is validate()'s.
    ObjectRulePtr create(const OperationParameters& parameters) const override {
        BagReader bag(kName, parameters);
        Values values;
        if (!bag.contains("radiusPx")) bag.throwBadValue("radiusPx", "is required");
        values.radiusPx = bag.getDouble("radiusPx", 0.0);
        values.layer = bag.getString("layer", "");
        values.label = bag.getString("label", "");
        values.labelledBy = bag.getString("labelledBy", "");
        values.classMeasurement = bag.getString("classMeasurement", "class");
        values.prefix = bag.getString("prefix", "neighbours");
        bag.finish();
        checkValues(values);
        return std::make_unique<NeighboursRule>(std::move(values));
    }

    const char* description() const override {
        return "Counts the objects within a radius of each object, edge to edge, and those that touch it, and "
               "measures the distance to the nearest, as <prefix>.<figure>.";
    }

    void forEachParameter(void (*visit)(const ParameterDescriptor&, void*), void* context) const override {
        for (const ParameterDescriptor& parameter : parameters_) visit(parameter, context);
    }

    const char* correctnessReference() const override {
        return "Analytic: the smallest distance between two outlines, 0 when they touch or overlap "
               "(docs/algorithms/neighbours.md)";
    }

private:
    const std::vector<ParameterDescriptor> parameters_ = {
        ParameterDescriptor::real("radiusPx")
            .required()
            .minimum(0.0, true)
            .unit("px")
            .description("How far from an object's outline another's may be to count, in level-0 pixels"),
        ParameterDescriptor::text("layer").defaultText("").description(
            "The layer of the objects to count, named with readsLayer too; empty for the layer the stage selects"),
        ParameterDescriptor::text("label").defaultText("").description(
            "The class of the objects to count; empty for every object. Needs labelledBy"),
        ParameterDescriptor::text("labelledBy")
            .defaultText("")
            .description("The object.threshold_classes stage that asserted the class, named with dependsOn too"),
        ParameterDescriptor::text("classMeasurement")
            .defaultText("class")
            .description("Name of the asserted measurement that holds an object's bin index"),
        ParameterDescriptor::text("prefix")
            .defaultText("neighbours")
            .description("The start of the measurement names, <prefix>.<figure>; no dot at its end")};
};

} // namespace

ObjectRuleFactoryPtr makeNeighboursFactory() { return std::make_shared<NeighboursFactory>(); }

} // namespace slideio::processor::detail
