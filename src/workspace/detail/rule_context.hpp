// Requirements: UR-STG-14, UR-RES-5, UR-SPA-3
#pragma once

// What StageRunner gives the rule of an object stage: the workspace as an ObjectRule may read
// it, the vocabulary as its labels, and the stage's own declaration. Not installed.

#include <slideio/processor/core/control.hpp>
#include <slideio/processor/pipeline/object_rule.hpp>
#include <slideio/processor/storage/edge_store.hpp>
#include <slideio/processor/workspace/stage_definition.hpp>

#include <cstdint>
#include <deque>
#include <string>
#include <utility>

namespace slideio::processor {
class LayerRegistry;
class Store;
class Workspace;
} // namespace slideio::processor

namespace slideio::processor::detail {

// The store's vocabulary. add() registers a name the vocabulary does not resolve as a
// workspace-local label, and counts the labels its own calls added.
class StoreLabelResolver : public LabelResolver {
public:
    explicit StoreLabelResolver(Store& store) : store_(store) {}
    LabelId find(const char* name) const override;
    LabelId add(const char* name) override;
    const char* nameOf(LabelId label) const override;
    int64_t registeredCount() const noexcept { return registered_; }

private:
    Store& store_;
    int64_t registered_ = 0;
};

// Borrows everything it is given for its whole life.
class StageRuleContext : public RuleContext {
public:
    StageRuleContext(Workspace& workspace, Store& store, const CancellationToken& cancel)
        : workspace_(workspace), store_(store), cancel_(cancel), labels_(store) {}
    ObjectSource& objects() const override;
    ObjectView view(const ObjectRecord& record) const override;
    StoreLabelResolver& labels() override { return labels_; }
    StageId stageNamed(const char* name) const override;
    LayerId layerNamed(const char* name) const override;
    bool stageRule(StageId stage, const char*& name, OperationParameters& parameters) const override;
    bool pixelSizeMicrometres(double& out) const override;
    const CancellationToken& cancellation() const override { return cancel_; }
    EdgeSink& edges() override;  // throws InternalError while no writer is bound
    LayerId parentLayer(LayerId layer) const override;
    bool parentOf(ObjectId child, ObjectId& out) const override;
    RasterSink* raster() override { return raster_; }
    Rect64 sceneRect() const override;  // throws InternalError when the workspace has no scene
    int64_t memoryCeilingBytes() const override;

    // Gives raster() the sink of the stage's raster writer, which the caller owns; null
    // takes it away.
    void bindRaster(RasterSink* sink) noexcept { raster_ = sink; }

    // Gives edges() the stage's writer; null takes it away.
    void bindEdges(EdgeWriterPtr edges) noexcept { edges_ = std::move(edges); }

private:
    Workspace& workspace_;
    Store& store_;
    const CancellationToken& cancel_;
    StoreLabelResolver labels_;
    EdgeWriterPtr edges_;
    RasterSink* raster_ = nullptr;
    // Copies of the names stageRule() gave out, so that each stays valid for the life of the
    // context whatever becomes of the definition it was read from.
    mutable std::deque<std::string> ruleNames_;
};

// The declaration of an object stage. Borrows the definition and the registry.
class DefinitionView : public StageDeclarationView {
public:
    DefinitionView(const StageDefinition& definition, const LayerRegistry& layers)
        : definition_(definition), layers_(layers) {}
    const char* stageName() const override { return definition_.name(); }
    bool readsLayerNamed(const char* layer) const override;
    bool dependsOnStage(const char* stage) const override;
    LayerId selectionLayer() const override { return definition_.selection().layerValue(); }
    bool writesAnyRaster() const override { return definition_.writesAnyRaster(); }

private:
    const StageDefinition& definition_;
    const LayerRegistry& layers_;
};

} // namespace slideio::processor::detail
