// Requirements: UR-STG-14, UR-RES-5, UR-SPA-3
#include <workspace/detail/rule_context.hpp>

#include <storage/detail/vocabulary_import.hpp>

#include <slideio/processor/core/error.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/storage/annotation_store.hpp>
#include <slideio/processor/storage/edge_store.hpp>
#include <slideio/processor/storage/layer_registry.hpp>
#include <slideio/processor/storage/object_store.hpp>
#include <slideio/processor/storage/store.hpp>
#include <slideio/processor/storage/vocabulary_registry.hpp>
#include <slideio/processor/workspace/stage_registry.hpp>
#include <slideio/processor/workspace/workspace.hpp>

#include <slideio/slideio/scene.hpp>

#include <cstring>
#include <tuple>

namespace slideio::processor::detail {

LabelId StoreLabelResolver::find(const char* name) const {
    LabelId label;
    store_.vocabulary().find(name, label);  // leaves it invalid when there is none
    return label;
}

LabelId StoreLabelResolver::add(const char* name) {
    bool added = false;
    const LabelId label = registerLocalLabel(store_, "StageRunner::run", name, added);
    if (added) ++registered_;
    return label;
}

const char* StoreLabelResolver::nameOf(LabelId label) const { return store_.vocabulary().name(label); }

ObjectSource& StageRuleContext::objects() const { return store_.objects(); }

ObjectView StageRuleContext::view(const ObjectRecord& record) const {
    return ObjectView(record, store_.annotations());
}

StageId StageRuleContext::stageNamed(const char* name) const {
    StageId stage;
    workspace_.stages().find(name, stage);
    return stage;
}

LayerId StageRuleContext::layerNamed(const char* name) const {
    LayerId layer;
    workspace_.layers().find(name, layer);
    return layer;
}

bool StageRuleContext::stageRule(StageId stage, const char*& name, OperationParameters& parameters) const {
    const StageDefinition& definition = workspace_.stages().definition(stage);
    if (!definition.hasObjectRule()) return false;
    parameters = definition.objectRuleParameters();
    ruleNames_.emplace_back(definition.objectRuleName());  // a deque: earlier names never move
    name = ruleNames_.back().c_str();
    return true;
}

bool StageRuleContext::pixelSizeMicrometres(double& out) const {
    const double size = workspace_.pixelSizeMicrons();
    if (!(size > 0.0)) return false;
    out = size;
    return true;
}

EdgeSink& StageRuleContext::edges() {
    if (!edges_) throw InternalError("RuleContext::edges: no edge writer is bound");
    return *edges_;
}

LayerId StageRuleContext::parentLayer(LayerId layer) const {
    try {
        return store_.layers().parent(layer);  // invalid for the pixel layer
    } catch (const InvalidArgumentError&) {  // unknown or primitive
        return LayerId();
    }
}

bool StageRuleContext::parentOf(ObjectId child, ObjectId& out) const { return store_.edges().parentOf(child, out); }

Rect64 StageRuleContext::sceneRect() const {
    const std::shared_ptr<slideio::Scene> scene = workspace_.scene();
    if (!scene) throw InternalError("RuleContext::sceneRect: the workspace has no scene");
    const std::tuple<int, int, int, int> rect = scene->getRect();
    // Not getRect()'s x and y: they place the scene in the slide, and objects are relative to the scene.
    return Rect64{0, 0, std::get<2>(rect), std::get<3>(rect)};
}

int64_t StageRuleContext::memoryCeilingBytes() const { return workspace_.configuration().memoryCeilingBytes(); }

bool DefinitionView::readsLayerNamed(const char* layer) const {
    LayerId id;
    if (!layers_.find(layer, id)) return false;
    for (int32_t i = 0; i < definition_.readLayerCount(); ++i) {
        if (definition_.readLayerAt(i) == id) return true;
    }
    return false;
}

bool DefinitionView::dependsOnStage(const char* stage) const {
    if (stage == nullptr) return false;
    for (int32_t i = 0; i < definition_.explicitDependencyCount(); ++i) {
        if (std::strcmp(definition_.explicitDependencyAt(i), stage) == 0) return true;
    }
    return false;
}

} // namespace slideio::processor::detail
