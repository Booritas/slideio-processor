// Requirements: UR-SPA-2, UR-SPA-4, UR-RES-5
#pragma once

// What object.relate and object.overlap share: each compares the selected objects with those of
// another layer, may count only the objects of one class, and may make one of them a parent.

#include <workspace/detail/classifier_check.hpp>

#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/core/ids.hpp>
#include <slideio/processor/core/object_query.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/pipeline/object_rule.hpp>

#include <string>

namespace slideio::processor::detail {

/// The objects of the other layer that count, by the parameters `label`, `labelledBy` and
/// `classMeasurement`: every object without a label; those whose own label it is without
/// `labelledBy`; else those which that classifier put in the class.
class ClassFilter {
public:
    ClassFilter(std::string label, std::string labelledBy, std::string classMeasurement);

    /// For validate(): what does not fit the workspace or the stage's declaration.
    ClassifierMismatch check(const RuleContext& context, const StageDeclarationView& stage) const;

    /// For prepare(), before the calls below. @p context must outlive them.
    /// @return What does not fit the classifier; the filter is then not ready.
    ClassifierMismatch prepare(RuleContext& context);

    /// Whether no object can count, because the vocabulary does not hold the label.
    bool matchesNothing() const { return filtered() && !labelId_.isValid(); }

    /// Restricts a query to the objects that may count; qualifies() decides. Not for a filter that
    /// matches nothing.
    void narrow(ObjectQuery& query) const;

    /// Whether an object counts. One with an empty outline never does.
    bool qualifies(const ObjectRecord& object) const;

private:
    bool filtered() const { return !label_.empty(); }
    // Whether the class is one a classifier asserted, not the objects' own label.
    bool byClassifier() const { return !labelledBy_.empty(); }

    std::string label_;
    std::string labelledBy_;
    std::string classMeasurement_;
    const RuleContext* context_ = nullptr;
    LabelId labelId_;     // of `label`; invalid without one, or when the vocabulary does not hold it
    StageId classifier_;  // of `labelledBy`; it and bin_ are set when byClassifier()
    double bin_ = 0.0;    // the index of `label` among its classes
};

/// Whether @p above is a proper ancestor of @p layer, so that its objects can be parents.
bool isAncestorLayer(const RuleContext& context, LayerId above, LayerId layer);

/// Attaches objects to parents, and leaves alone those that have one.
class ParentEdges {
public:
    /// For prepare(), before attach(). @p context must outlive this.
    void prepare(RuleContext& context, LayerId childLayer);

    /// Attaches the object with that outline, unless it has a parent already: the first one stays.
    void attach(const ObjectId& child, const Polygon& outline, const ObjectId& parent);

private:
    bool hasHiddenParent(const ObjectId& child, const Polygon& outline) const;

    RuleContext* context_ = nullptr;
    bool hiddenParents_ = false;  // whether the children's layer may have edges parentOf() does not see
};

} // namespace slideio::processor::detail
