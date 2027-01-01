// Requirements: UR-STG-14, UR-ALG-9
#include <slideio/processor/pipeline/object_rule.hpp>

#include <slideio/processor/core/measurement.hpp>
#include <slideio/processor/storage/annotation_store.hpp>

namespace slideio::processor {

LabelResolver::~LabelResolver() = default;

StageDeclarationView::~StageDeclarationView() = default;

RuleContext::~RuleContext() = default;

ObjectRule::~ObjectRule() = default;

ObjectRuleFactory::~ObjectRuleFactory() = default;

void ObjectRule::finish(RuleContext&) {}

bool ObjectRuleFactory::writtenRasterFormat(DataType&, int32_t&) const {
    return false;
}

ObjectView::ObjectView(const ObjectRecord& record, const AnnotationStore& annotations)
    : record_(&record), annotations_(&annotations) {}

const ObjectRecord& ObjectView::record() const noexcept {
    return *record_;
}

ObjectId ObjectView::id() const noexcept {
    return record_->id();
}

bool ObjectView::measurement(const char* name, double& out) const {
    Measurement found;
    if (!record_->measurements().find(name, found)) {
        return false;
    }
    out = found.value();
    return true;
}

bool ObjectView::assertedMeasurement(const char* name, StageId stage, double& out) const {
    Measurement found;
    if (!annotations_->assertedMeasurement(id(), name, stage, found)) {
        return false;
    }
    out = found.value();
    return true;
}

} // namespace slideio::processor
