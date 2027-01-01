// Requirements: UR-SPA-2, UR-SPA-4, UR-RES-5
#include <workspace/rules/detail/other_layer.hpp>

#include <slideio/processor/core/flow.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace slideio::processor::detail {

ClassFilter::ClassFilter(std::string label, std::string labelledBy, std::string classMeasurement)
    : label_(std::move(label)), labelledBy_(std::move(labelledBy)), classMeasurement_(std::move(classMeasurement)) {}

ClassifierMismatch ClassFilter::check(const RuleContext& context, const StageDeclarationView& stage) const {
    if (!byClassifier()) return {};
    const ClassifierMismatch undeclared = undeclaredClassifier(context, stage, labelledBy_);
    if (undeclared.parameter != nullptr) return undeclared;
    size_t bin = 0;
    return findClassBin(context, labelledBy_, label_, classMeasurement_, bin);
}

ClassifierMismatch ClassFilter::prepare(RuleContext& context) {
    context_ = &context;
    if (filtered()) labelId_ = context.labels().find(label_.c_str());
    if (!byClassifier()) return {};
    classifier_ = context.stageNamed(labelledBy_.c_str());
    size_t bin = 0;
    const ClassifierMismatch mismatch = findClassBin(context, labelledBy_, label_, classMeasurement_, bin);
    bin_ = static_cast<double>(bin);
    return mismatch;
}

void ClassFilter::narrow(ObjectQuery& query) const {
    if (filtered()) query.label(labelId_);
}

// The query's label does not tell: it matches a label of that name whichever stage asserted it.
bool ClassFilter::qualifies(const ObjectRecord& object) const {
    if (object.geometry().isEmpty()) return false;
    if (byClassifier()) {
        double value = 0.0;
        // Bin b holds b <= value < b + 1.
        return context_->view(object).assertedMeasurement(classMeasurement_.c_str(), classifier_, value) &&
               std::floor(value) == bin_;
    }
    return !filtered() || object.label() == labelId_;
}

bool isAncestorLayer(const RuleContext& context, LayerId above, LayerId layer) {
    LayerId at = context.parentLayer(layer);
    while (at.isValid() && at != above) at = context.parentLayer(at);
    return at.isValid();
}

void ParentEdges::prepare(RuleContext& context, LayerId childLayer) {
    context_ = &context;
    ObjectQuery attached;
    attached.layer(childLayer).attachment(AttachmentFilter::AttachedOnly);
    const int64_t visible = context.objects().count(attached.visibility(StageVisibility::CompletedOnly));
    const int64_t all = context.objects().count(attached.visibility(StageVisibility::IncludeInFlight));
    hiddenParents_ = all != visible;
}

void ParentEdges::attach(const ObjectId& child, const Polygon& outline, const ObjectId& parent) {
    ObjectId existing;
    if (context_->parentOf(child, existing) || hasHiddenParent(child, outline)) return;
    context_->edges().assertParent(child, parent);
}

// Whether a stage that is not Complete, a crashed one for example, left the object a parent
// edge. parentOf() does not see it, and the store has room for one edge a child. The sink
// would tell only when it commits a batch, and then drops every edge of the batch, so the
// refusal cannot be caught for one object: the rule has to look first.
bool ParentEdges::hasHiddenParent(const ObjectId& child, const Polygon& outline) const {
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

} // namespace slideio::processor::detail
