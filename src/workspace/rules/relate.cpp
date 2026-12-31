// Requirements: UR-SPA-2, UR-RES-5, UR-STG-14
#include <workspace/rules/builtin_rules.hpp>

#include <workspace/detail/classifier_check.hpp>
#include <workspace/rules/detail/polygon_distance.hpp>
#include <workspace/rules/detail/region_index.hpp>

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
#include <algorithm/detail/polygon_centroid.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace slideio::processor::detail {

namespace {

constexpr const char* kName = "object.relate";
// The classifier's fixed name for the measurement that holds a bin.
constexpr const char* kClassMeasurement = "class";
constexpr double kNoLimit = std::numeric_limits<double>::infinity();
// Without a limit the search widens up to here at most and then reads the whole layer.
constexpr int64_t kWidestSearch = 65536;
// More than any distance on a slide: an object's anchor fits 32 bits a coordinate. It keeps the
// grown box inside int64 whatever the limit.
constexpr double kMaxReach = 1099511627776.0;  // 2^40
// The regions whose index is kept. Objects come in store order, so mostly region by region.
constexpr size_t kKeptIndices = 8;

struct Values {
    std::string regions;
    std::string label;
    std::string labelledBy;
    std::string classMeasurement;
    std::string prefix;
    bool assignParent = true;
    double maximumDistancePx = kNoLimit;
};

[[noreturn]] void refuse(const char* key, const std::string& problem) {
    throw InvalidArgumentError((std::string(kName) + ": parameter '" + key + "' " + problem).c_str());
}

// What the values may be, as far as they tell without a workspace. Whether maximumDistancePx is
// finite is create()'s, which knows whether it was given.
void checkValues(const Values& values) {
    if (values.regions.empty()) refuse("regions", "must not be empty");
    if (values.label.empty() && !values.labelledBy.empty()) {
        refuse("labelledBy", "needs the class of the regions, in label");
    }
    if (!values.labelledBy.empty() && values.classMeasurement != kClassMeasurement) {
        refuse("classMeasurement", std::string("must be \"") + kClassMeasurement + "\" with labelledBy");
    }
    if (values.prefix.empty()) refuse("prefix", "must not be empty");
    if (values.prefix.back() == '.') refuse("prefix", "must not end with a dot");
}

Rect64 grown(const Rect64& box, int64_t by) {
    return Rect64{box.x - by, box.y - by, box.width + 2 * by, box.height + 2 * by};
}

bool covers(const Rect64& outer, const Rect64& inner) {
    return outer.x <= inner.x && outer.y <= inner.y && outer.right() >= inner.right() &&
           outer.bottom() >= inner.bottom();
}

using RegionIndexPtr = std::shared_ptr<const RegionIndex>;

// The indices of the regions asked for last.
class RegionIndexCache {
public:
    RegionIndexPtr indexOf(const ObjectId& id, const Polygon& region) {
        const auto at =
            std::find_if(kept_.begin(), kept_.end(), [&](const Entry& entry) { return entry.first == id; });
        if (at != kept_.end()) {
            std::rotate(kept_.begin(), at, at + 1);
        } else {
            RegionIndexPtr index = std::make_shared<const RegionIndex>(region);
            if (kept_.size() == kKeptIndices) kept_.pop_back();
            kept_.insert(kept_.begin(), Entry(id, std::move(index)));
        }
        return kept_.front().second;
    }

private:
    using Entry = std::pair<ObjectId, RegionIndexPtr>;
    std::vector<Entry> kept_;  // the last asked for first
};

// The region an object's distances are measured to; none while index is null.
struct Nearest {
    ObjectId id;
    double distance = std::numeric_limits<double>::infinity();  // outline to outline
    RegionIndexPtr index;
};

// Takes values checkValues() has passed.
class RelateRule : public ObjectRule {
public:
    explicit RelateRule(Values values) : values_(std::move(values)) {}

    const char* name() const noexcept override { return kName; }

    void validate(const RuleContext& context, const StageDeclarationView& stage) override {
        const std::string named = "names layer \"" + values_.regions + "\", which ";
        const LayerId regions = context.layerNamed(values_.regions.c_str());
        if (!regions.isValid()) refuse("regions", named + "the workspace does not have");
        const LayerId selected = stage.selectionLayer();
        if (regions == selected) refuse("regions", named + "is the layer the stage selects");
        if (!stage.readsLayerNamed(values_.regions.c_str())) {
            refuse("regions", named + "the stage does not declare with readsLayer");
        }
        if (byClassifier()) {
            const ClassifierMismatch undeclared = undeclaredClassifier(context, stage, values_.labelledBy);
            if (undeclared.parameter != nullptr) refuse(undeclared.parameter, undeclared.problem);
            binOfLabel(context);
        }
        if (!values_.assignParent) return;
        LayerId above = context.parentLayer(selected);
        while (above.isValid() && above != regions) above = context.parentLayer(above);
        if (!above.isValid()) {
            // The context gives no name for a layer id.
            refuse("regions", named + "is no ancestor of the layer the stage selects (id " +
                                  std::to_string(selected.value()) +
                                  "), so its objects cannot be parents; set assignParent to false for the "
                                  "distances alone");
        }
    }

    void prepare(RuleContext& context, const ObjectQuery& selection) override {
        context_ = &context;
        regions_ = context.layerNamed(values_.regions.c_str());
        if (!context.pixelSizeMicrometres(pixelSize_)) pixelSize_ = 0.0;
        if (filtered()) label_ = context.labels().find(values_.label.c_str());
        if (byClassifier()) {
            classifier_ = context.stageNamed(values_.labelledBy.c_str());
            bin_ = static_cast<double>(binOfLabel(context));
        }
        findExtent();
        if (!values_.assignParent || !anyRegion_) return;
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

        Nearest nearest;
        if (anyRegion_) nearest = holderOf(outline);
        const bool inside = nearest.index != nullptr;
        if (inside) {
            if (values_.assignParent) attach(object.id(), outline, nearest.id);
            nearest.distance = outlineDistance(outline, *nearest.index);
        } else if (anyRegion_) {
            nearest = nearestOutside(outline);
        }

        const auto figure = [&](const std::string& name, double value, MeasurementUnit unit) {
            sink.assertMeasurement(object.id(), (values_.prefix + "." + name).c_str(), value, unit);
        };
        // Negative outside, but 0 is never -0.
        const auto length = [&](const std::string& name, double pixels) {
            const double value = inside || pixels == 0.0 ? pixels : -pixels;
            figure(name, value, MeasurementUnit::Pixels);
            if (pixelSize_ > 0.0) figure(name + ".um", value * pixelSize_, MeasurementUnit::Micrometres);
        };
        figure("inside", inside ? 1.0 : 0.0, MeasurementUnit::Dimensionless);
        // The outline's distance decides for both figures.
        if (nearest.index && nearest.distance <= values_.maximumDistancePx) {
            double x = 0.0;
            double y = 0.0;
            centroidOf(outline, x, y);
            length("distance", nearest.distance);
            length("centroidDistance", pointDistance(x, y, *nearest.index));
        }
        return true;
    }

private:
    // Whether only the regions of one class count.
    bool filtered() const { return !values_.label.empty(); }
    // Whether the class is one a classifier asserted, not the regions' own label.
    bool byClassifier() const { return !values_.labelledBy.empty(); }

    // The index of `label` among the classes of the stage `labelledBy`, which exists; refuses what
    // does not fit.
    size_t binOfLabel(const RuleContext& context) const {
        size_t bin = 0;
        const ClassifierMismatch mismatch =
            findClassBin(context, values_.labelledBy, values_.label, values_.classMeasurement, bin);
        if (mismatch.parameter != nullptr) refuse(mismatch.parameter, mismatch.problem);
        return bin;
    }

    // The regions that may count. Nothing of the stage's selection applies to them. Not to be asked
    // for when the vocabulary does not hold `label`.
    ObjectQuery regionQuery() const {
        ObjectQuery query;
        query.layer(regions_).visibility(StageVisibility::CompletedOnly);
        if (filtered()) query.label(label_);
        return query;
    }

    // Whether a region counts, for containment and for distance alike. The query's label does not
    // tell: it matches a label of that name whichever stage asserted it.
    bool qualifies(const ObjectRecord& region) const {
        if (region.geometry().isEmpty()) return false;
        if (byClassifier()) {
            double value = 0.0;
            // Bin b holds b <= value < b + 1.
            return context_->view(region).assertedMeasurement(values_.classMeasurement.c_str(), classifier_, value) &&
                   std::floor(value) == bin_;
        }
        return !filtered() || region.label() == label_;
    }

    // Sets anyRegion_ and extent_ from one pass over the regions.
    void findExtent() {
        anyRegion_ = false;
        extent_ = Rect64{0, 0, 0, 0};
        if (filtered() && !label_.isValid()) return;  // it is on no region
        const CursorPtr cursor = context_->objects().query(regionQuery());
        while (cursor->next()) {
            context_->cancellation().throwIfCancelled();
            const ObjectRecord& region = cursor->current();
            if (!qualifies(region)) continue;
            anyRegion_ = true;
            extent_ = extent_.united(region.boundingBox());
        }
    }

    // The region that holds the anchor of the outline, the one with the smallest id when several
    // do; its distance is not set.
    Nearest holderOf(const Polygon& outline) {
        Nearest holder;
        const Point64 anchor = outline.anchor();
        const CursorPtr cursor =
            context_->objects().query(regionQuery().intersecting(Rect64{anchor.x, anchor.y, 1, 1}));
        while (cursor->next()) {
            const ObjectRecord& region = cursor->current();
            if (holder.index && !(region.id() < holder.id)) continue;
            if (!qualifies(region) || !region.geometry().contains(anchor)) continue;
            holder.id = region.id();
            holder.index = cache_.indexOf(region.id(), region.geometry());
        }
        return holder;
    }

    // Attaches the object, unless it has a parent already: the first one stays.
    void attach(const ObjectId& child, const Polygon& outline, const ObjectId& parent) {
        ObjectId existing;
        if (context_->parentOf(child, existing) || hasHiddenParent(child, outline)) return;
        context_->edges().assertParent(child, parent);
    }

    // Whether a stage that is not Complete, a crashed one for example, left the object a parent
    // edge. parentOf() does not see it, and the store has room for one edge a child. The sink
    // would tell only when it commits a batch, and then drops every edge of the batch, so the
    // refusal cannot be caught for one object: the rule has to look first.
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

    // Replaces `best` by the nearest of the queried regions where one is nearer, or as near with
    // a smaller id.
    void scan(const ObjectQuery& query, const Polygon& outline, Nearest& best) {
        context_->cancellation().throwIfCancelled();
        const Rect64 box = outline.boundingBox();
        const CursorPtr cursor = context_->objects().query(query);
        while (cursor->next()) {
            context_->cancellation().throwIfCancelled();
            const ObjectRecord& region = cursor->current();
            if (best.index && region.id() == best.id) continue;
            if (boxDistance(box, region.geometry().boundingBox()) > best.distance || !qualifies(region)) continue;
            RegionIndexPtr index = cache_.indexOf(region.id(), region.geometry());
            const double distance = outlineDistance(outline, *index);
            if (distance < best.distance || (distance == best.distance && region.id() < best.id)) {
                best.id = region.id();
                best.distance = distance;
                best.index = std::move(index);
            }
        }
    }

    // The nearest region to an object no region holds, when there is one that counts. None when
    // there is none within maximumDistancePx; one it returns may still be beyond that.
    Nearest nearestOutside(const Polygon& outline) {
        const Rect64 box = outline.boundingBox();
        const bool limited = values_.maximumDistancePx != kNoLimit;
        const double limit = std::min(values_.maximumDistancePx, kMaxReach);
        Nearest best;
        for (int64_t reach = 1;; reach *= 2) {
            // A box around every region finds them all, so this one pass is exact. The search below
            // would end at this step too; what the branch saves is its exact pass.
            if (covers(grown(box, reach), extent_)) {
                scan(regionQuery(), outline, best);
                return best;
            }
            scan(regionQuery().intersecting(grown(box, reach)), outline, best);
            if (best.index) {
                // A region no farther than the best has its box within that distance. The query
                // need not return a box that only touches, so one pixel more is asked for. A
                // search that was that wide already has seen them all.
                const int64_t exact = static_cast<int64_t>(std::ceil(best.distance)) + 1;
                if (exact > reach) scan(regionQuery().intersecting(grown(box, exact)), outline, best);
                return best;
            }
            // The limit is tested after the search: one at exactly the limit was in it.
            if (limited && static_cast<double>(reach) > limit) return best;
            // The pass over the whole layer is exact, so the search ends here whatever extent_ is.
            if (!limited && reach >= kWidestSearch) {
                scan(regionQuery(), outline, best);
                return best;
            }
        }
    }

    Values values_;
    RuleContext* context_ = nullptr;  // from prepare(); it outlives the pass
    LayerId regions_;
    LabelId label_;               // of `label`; invalid without one, or when the vocabulary does not hold it
    StageId classifier_;          // of `labelledBy`; it and bin_ are set when byClassifier()
    double bin_ = 0.0;            // the index of `label` among its classes
    bool anyRegion_ = false;      // whether a region counts at all; without one nothing is searched
    Rect64 extent_{0, 0, 0, 0};   // the box of the regions that count
    double pixelSize_ = 0.0;      // micrometres; 0 when not known
    bool hiddenParents_ = false;  // whether the selection's layer may have edges parentOf() does not see
    RegionIndexCache cache_;
};

class RelateFactory : public ObjectRuleFactory {
public:
    const char* name() const override { return kName; }

    // Refuses every value it can tell is wrong without a workspace; whether `regions` names a
    // layer the stage declares, and one that can hold parents, is validate()'s.
    ObjectRulePtr create(const OperationParameters& parameters) const override {
        BagReader bag(kName, parameters);
        Values values;
        if (!bag.contains("regions")) bag.throwBadValue("regions", "is required");
        values.regions = bag.getString("regions", "");
        values.label = bag.getString("label", "");
        values.labelledBy = bag.getString("labelledBy", "");
        values.classMeasurement = bag.getString("classMeasurement", kClassMeasurement);
        values.prefix = bag.getString("prefix", "region");
        values.assignParent = bag.getBool("assignParent", true);
        if (bag.contains("maximumDistancePx")) {
            values.maximumDistancePx = bag.getDouble("maximumDistancePx", 0.0);
            if (!std::isfinite(values.maximumDistancePx) || values.maximumDistancePx <= 0.0) {
                refuse("maximumDistancePx", "must be finite and above 0");
            }
        }
        bag.finish();
        checkValues(values);
        return std::make_unique<RelateRule>(std::move(values));
    }

    const char* description() const override {
        return "Attaches each object to the region of another layer that holds its anchor, and measures the signed "
               "distances of its outline and its centroid to the nearest region boundary, as <prefix>.<figure>.";
    }

    void forEachParameter(void (*visit)(const ParameterDescriptor&, void*), void* context) const override {
        for (const ParameterDescriptor& parameter : parameters_) visit(parameter, context);
    }

    const char* correctnessReference() const override {
        return "Analytic: the smallest distance between an outline and a region's rings, positive inside and "
               "negative outside (docs/algorithms/relate.md)";
    }

private:
    const std::vector<ParameterDescriptor> parameters_ = {
        ParameterDescriptor::text("regions").required().description(
            "The layer whose objects are the regions, named with readsLayer too"),
        ParameterDescriptor::text("label").defaultText("").description(
            "The class of the regions that count; empty for every region. Alone it is the regions' own label"),
        ParameterDescriptor::text("labelledBy")
            .defaultText("")
            .description("The object.threshold_classes stage that asserted the class, named with dependsOn too; "
                         "empty for the regions' own label. Needs label"),
        ParameterDescriptor::text("classMeasurement")
            .defaultText(kClassMeasurement)
            .description("Name of the asserted measurement that holds a region's bin index; \"class\" with labelledBy"),
        ParameterDescriptor::text("prefix")
            .defaultText("region")
            .description("The start of the measurement names, <prefix>.<figure>; no dot at its end"),
        ParameterDescriptor::boolean("assignParent")
            .defaultBool(true)
            .description("Whether an object without a parent gets the region that holds it as its parent; the "
                         "regions' layer must then be an ancestor of the objects' layer"),
        ParameterDescriptor::real("maximumDistancePx")
            .minimum(0.0, true)
            .unit("px")
            .description("The outline's distance beyond which no distance is recorded, inside or outside, in level-0 "
                         "pixels; absent for no limit")};
};

} // namespace

ObjectRuleFactoryPtr makeRelateFactory() { return std::make_shared<RelateFactory>(); }

} // namespace slideio::processor::detail
