// Requirements: UR-SPA-4, UR-RES-5, UR-STG-14
#include <workspace/rules/builtin_rules.hpp>

#include <workspace/detail/classifier_check.hpp>
#include <workspace/rules/detail/pixel_runs.hpp>

#include <slideio/processor/core/error.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/core/ids.hpp>
#include <slideio/processor/core/measurement.hpp>
#include <slideio/processor/core/object_query.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/pipeline/parameter_descriptor.hpp>

#include <algorithm/detail/bag.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace slideio::processor::detail {

namespace {

constexpr const char* kName = "object.overlap";
// The classifier's fixed name for the measurement that holds a bin.
constexpr const char* kClassMeasurement = "class";
// The candidates whose runs are kept. Objects come in store order, so neighbours mostly meet the
// same candidates.
constexpr size_t kKept = 8;
// What the kept candidates may hold together, in rows and runs: about 100 MB at most. The one
// asked for last is kept whatever it holds.
constexpr size_t kRunBudget = size_t(1) << 22;

struct Values {
    std::string layer;
    std::string label;
    std::string labelledBy;
    std::string classMeasurement;
    std::string prefix;
    double minimumIoU = 0.0;
    bool assignParent = false;
};

[[noreturn]] void refuse(const char* key, const std::string& problem) {
    throw InvalidArgumentError((std::string(kName) + ": parameter '" + key + "' " + problem).c_str());
}

// What the values may be, as far as they tell without a workspace.
void checkValues(const Values& values) {
    if (values.layer.empty()) refuse("layer", "must not be empty");
    if (values.label.empty() && !values.labelledBy.empty()) {
        refuse("labelledBy", "needs the class of the layer's objects, in label");
    }
    if (!values.labelledBy.empty() && values.classMeasurement != kClassMeasurement) {
        refuse("classMeasurement", std::string("must be \"") + kClassMeasurement + "\" with labelledBy");
    }
    if (values.prefix.empty()) refuse("prefix", "must not be empty");
    if (values.prefix.back() == '.') refuse("prefix", "must not end with a dot");
    if (!(values.minimumIoU >= 0.0 && values.minimumIoU <= 1.0)) refuse("minimumIoU", "must be between 0 and 1");
}

// The pixels of an object over its whole box.
struct Pixels {
    RowRuns runs;
    int64_t area = 0;
};

Pixels pixelsOf(const Polygon& outline) {
    Pixels pixels;
    pixels.runs = membershipRuns(outline, outline.boundingBox());
    pixels.area = runsArea(pixels.runs);
    return pixels;
}

// The pixels of the candidates asked for last, so that many small objects over one large
// candidate do not scan it once each.
class PixelsCache {
public:
    // The reference is good until the next call.
    const Pixels& pixelsFor(const ObjectId& id, const Polygon& outline) {
        const auto at = std::find_if(kept_.begin(), kept_.end(), [&](const Entry& entry) { return entry.id == id; });
        if (at != kept_.end()) {
            std::rotate(kept_.begin(), at, at + 1);
            return kept_.front().pixels;
        }
        Entry entry;
        entry.id = id;
        entry.pixels = pixelsOf(outline);
        entry.size = entry.pixels.runs.rows.size();
        for (const std::vector<PixelRun>& row : entry.pixels.runs.rows) entry.size += row.size();
        while (!kept_.empty() && (kept_.size() == kKept || size_ + entry.size > kRunBudget)) {
            size_ -= kept_.back().size;
            kept_.pop_back();
        }
        const size_t size = entry.size;
        kept_.insert(kept_.begin(), std::move(entry));
        size_ += size;
        return kept_.front().pixels;
    }

private:
    struct Entry {
        ObjectId id;
        Pixels pixels;
        size_t size = 0;  // its rows and runs
    };
    std::vector<Entry> kept_;  // the last asked for first
    size_t size_ = 0;          // the sum of theirs
};

// The candidate that matches an object best; none while `common` is 0.
struct Best {
    ObjectId id;
    int64_t common = 0;  // the pixels in both
    double iou = 0.0;
};

// Takes values checkValues() has passed.
class OverlapRule : public ObjectRule {
public:
    explicit OverlapRule(Values values) : values_(std::move(values)) {}

    const char* name() const noexcept override { return kName; }

    void validate(const RuleContext& context, const StageDeclarationView& stage) override {
        const std::string named = "names layer \"" + values_.layer + "\", which ";
        const LayerId layer = context.layerNamed(values_.layer.c_str());
        if (!layer.isValid()) refuse("layer", named + "the workspace does not have");
        const LayerId selected = stage.selectionLayer();
        if (layer == selected) refuse("layer", "is the selection's own layer");
        if (!stage.readsLayerNamed(values_.layer.c_str())) {
            refuse("layer", named + "the stage does not declare with readsLayer");
        }
        if (byClassifier()) {
            const ClassifierMismatch undeclared = undeclaredClassifier(context, stage, values_.labelledBy);
            if (undeclared.parameter != nullptr) refuse(undeclared.parameter, undeclared.problem);
            binOfLabel(context);
        }
        if (!values_.assignParent) return;
        LayerId above = context.parentLayer(selected);
        while (above.isValid() && above != layer) above = context.parentLayer(above);
        if (!above.isValid()) {
            // The context gives no name for a layer id.
            refuse("layer", named + "is no ancestor of the layer the stage selects (id " +
                                std::to_string(selected.value()) +
                                "), so its objects cannot be parents; set assignParent to false for the "
                                "figures alone");
        }
    }

    void prepare(RuleContext& context, const ObjectQuery& selection) override {
        context_ = &context;
        layer_ = context.layerNamed(values_.layer.c_str());
        if (filtered()) label_ = context.labels().find(values_.label.c_str());
        if (byClassifier()) {
            classifier_ = context.stageNamed(values_.labelledBy.c_str());
            bin_ = static_cast<double>(binOfLabel(context));
        }
        if (!values_.assignParent) return;
        ObjectQuery attached;
        attached.layer(selection.layerValue()).attachment(AttachmentFilter::AttachedOnly);
        const int64_t visible = context.objects().count(attached.visibility(StageVisibility::CompletedOnly));
        const int64_t all = context.objects().count(attached.visibility(StageVisibility::IncludeInFlight));
        hiddenParents_ = all != visible;
    }

    bool apply(const ObjectView& object, AnnotationSink& sink) override {
        context_->cancellation().throwIfCancelled();
        const Polygon& outline = object.record().geometry();
        if (outline.isEmpty()) return false;

        const Pixels own = pixelsOf(outline);
        int64_t count = 0;
        Best best;
        double covered = 0.0;
        // An outline thinner than a pixel may hold no pixel's centre: nothing overlaps it, and
        // there is no area to divide by.
        if (own.area > 0) {
            RowRuns coverage;
            compare(outline, own, count, best, coverage);
            covered = share(runsArea(coverage), own.area);
        }
        const bool matched = best.common > 0 && best.iou >= values_.minimumIoU;
        if (matched && values_.assignParent) attach(object.id(), outline, best.id);

        const auto figure = [&](const char* name, double value) {
            sink.assertMeasurement(object.id(), (values_.prefix + "." + name).c_str(), value,
                                   MeasurementUnit::Dimensionless);
        };
        figure("count", static_cast<double>(count));
        figure("iou", matched ? best.iou : 0.0);
        figure("fraction", matched ? share(best.common, own.area) : 0.0);
        figure("covered", covered);
        return true;
    }

private:
    // Whether only the objects of one class count.
    bool filtered() const { return !values_.label.empty(); }
    // Whether the class is one a classifier asserted, not the objects' own label.
    bool byClassifier() const { return !values_.labelledBy.empty(); }

    static double share(int64_t part, int64_t whole) {
        return static_cast<double>(part) / static_cast<double>(whole);
    }

    // The index of `label` among the classes of the stage `labelledBy`, which exists; refuses what
    // does not fit.
    size_t binOfLabel(const RuleContext& context) const {
        size_t bin = 0;
        const ClassifierMismatch mismatch =
            findClassBin(context, values_.labelledBy, values_.label, values_.classMeasurement, bin);
        if (mismatch.parameter != nullptr) refuse(mismatch.parameter, mismatch.problem);
        return bin;
    }

    // Whether an object of the layer counts. The query's label does not tell: it matches a label
    // of that name whichever stage asserted it.
    bool qualifies(const ObjectRecord& candidate) const {
        if (candidate.geometry().isEmpty()) return false;
        if (byClassifier()) {
            double value = 0.0;
            // Bin b holds b <= value < b + 1.
            return context_->view(candidate).assertedMeasurement(values_.classMeasurement.c_str(), classifier_,
                                                                 value) &&
                   std::floor(value) == bin_;
        }
        return !filtered() || candidate.label() == label_;
    }

    // Counts the candidates that share a pixel with the object, whose area is not 0, finds the
    // best of them, the one with the smallest id when several are as good, and sets `coverage` to
    // the pixels of the object that they hold together.
    void compare(const Polygon& outline, const Pixels& own, int64_t& count, Best& best, RowRuns& coverage) {
        if (filtered() && !label_.isValid()) return;  // it is on no object
        // Nothing of the stage's selection applies to the candidates.
        ObjectQuery query;
        query.layer(layer_).visibility(StageVisibility::CompletedOnly).intersecting(outline.boundingBox());
        if (filtered()) query.label(label_);
        RowRuns common;
        const CursorPtr cursor = context_->objects().query(query);
        while (cursor->next()) {
            context_->cancellation().throwIfCancelled();
            const ObjectRecord& candidate = cursor->current();
            if (!qualifies(candidate)) continue;
            const Pixels& other = cache_.pixelsFor(candidate.id(), candidate.geometry());
            const int64_t shared = intersectionArea(own.runs, other.runs);
            if (shared == 0) continue;
            ++count;
            const double iou = share(shared, own.area + other.area - shared);
            if (best.common == 0 || iou > best.iou || (iou == best.iou && candidate.id() < best.id)) {
                best.id = candidate.id();
                best.common = shared;
                best.iou = iou;
            }
            // The result has the rows of the first set, so the one with fewer goes first: an
            // object with many small candidates is not walked from top to bottom for each.
            if (other.runs.rows.size() < own.runs.rows.size()) {
                intersectInto(other.runs, own.runs, common);
            } else {
                intersectInto(own.runs, other.runs, common);
            }
            unionInto(coverage, common);
        }
    }

    // Attaches the object, unless it has a parent already: the first one stays.
    void attach(const ObjectId& child, const Polygon& outline, const ObjectId& parent) {
        ObjectId existing;
        if (context_->parentOf(child, existing) || hasHiddenParent(child, outline)) return;
        context_->edges().assertParent(child, parent);
    }

    // Whether a stage that is not Complete left the object a parent edge, which parentOf() does not
    // see and the store would refuse a second one for; as in object.relate.
    bool hasHiddenParent(const ObjectId& child, const Polygon& outline) const {
        if (!hiddenParents_) return false;
        ObjectQuery query;
        query.layer(child.layer())
            .intersecting(outline.boundingBox())
            .attachment(AttachmentFilter::AttachedOnly)
            .visibility(StageVisibility::IncludeInFlight);
        const CursorPtr cursor = context_->objects().query(query);
        while (cursor->next()) {
            if (cursor->current().id() == child) return true;
        }
        return false;
    }

    Values values_;
    RuleContext* context_ = nullptr;  // from prepare(); it outlives the pass
    LayerId layer_;
    LabelId label_;               // of `label`; invalid without one, or when the vocabulary does not hold it
    StageId classifier_;          // of `labelledBy`; it and bin_ are set when byClassifier()
    double bin_ = 0.0;            // the index of `label` among its classes
    bool hiddenParents_ = false;  // whether the selection's layer may have edges parentOf() does not see
    PixelsCache cache_;
};

class OverlapFactory : public ObjectRuleFactory {
public:
    const char* name() const override { return kName; }

    // Refuses every value it can tell is wrong without a workspace; whether `layer` names a layer
    // the stage declares, and one that can hold parents, is validate()'s.
    ObjectRulePtr create(const OperationParameters& parameters) const override {
        BagReader bag(kName, parameters);
        Values values;
        if (!bag.contains("layer")) bag.throwBadValue("layer", "is required");
        values.layer = bag.getString("layer", "");
        values.label = bag.getString("label", "");
        values.labelledBy = bag.getString("labelledBy", "");
        values.classMeasurement = bag.getString("classMeasurement", kClassMeasurement);
        values.prefix = bag.getString("prefix", "overlap");
        values.minimumIoU = bag.getDouble("minimumIoU", 0.0);
        values.assignParent = bag.getBool("assignParent", false);
        bag.finish();
        checkValues(values);
        return std::make_unique<OverlapRule>(std::move(values));
    }

    const char* description() const override {
        return "Compares each object with the objects of another layer, and measures how many overlap it, the "
               "intersection over union with the best match, the best match's share of the object and the share that "
               "all of them cover, as <prefix>.<figure>; the best match can become the object's parent.";
    }

    void forEachParameter(void (*visit)(const ParameterDescriptor&, void*), void* context) const override {
        for (const ParameterDescriptor& parameter : parameters_) visit(parameter, context);
    }

    const char* correctnessReference() const override {
        return "Analytic: counts of the level-0 pixels whose centre lies inside the outlines, under the even-odd rule "
               "(docs/algorithms/overlap.md)";
    }

private:
    const std::vector<ParameterDescriptor> parameters_ = {
        ParameterDescriptor::text("layer").required().description(
            "The layer whose objects the selected ones are compared with, named with readsLayer too"),
        ParameterDescriptor::text("label").defaultText("").description(
            "The class of the layer's objects that count; empty for every object. Alone it is the objects' own label"),
        ParameterDescriptor::text("labelledBy")
            .defaultText("")
            .description("The object.threshold_classes stage that asserted the class, named with dependsOn too; "
                         "empty for the objects' own label. Needs label"),
        ParameterDescriptor::text("classMeasurement")
            .defaultText(kClassMeasurement)
            .description("Name of the asserted measurement that holds an object's bin index; \"class\" with "
                         "labelledBy"),
        ParameterDescriptor::text("prefix")
            .defaultText("overlap")
            .description("The start of the measurement names, <prefix>.<figure>; no dot at its end"),
        ParameterDescriptor::real("minimumIoU")
            .defaultReal(0.0)
            .minimum(0.0)
            .maximum(1.0)
            .description("The intersection over union below which the best match does not count: iou and fraction are "
                         "then 0 and it becomes no parent. count and covered do not depend on it"),
        ParameterDescriptor::boolean("assignParent")
            .defaultBool(false)
            .description("Whether an object without a parent gets its best match as its parent; the layer must then be "
                         "an ancestor of the objects' layer")};
};

} // namespace

ObjectRuleFactoryPtr makeOverlapFactory() { return std::make_shared<OverlapFactory>(); }

} // namespace slideio::processor::detail
