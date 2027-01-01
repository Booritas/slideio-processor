// Requirements: UR-STG-2, UR-STG-3, UR-STG-4, UR-STG-10, UR-STG-13, UR-STG-14, UR-IMG-5, UR-RES-20, UR-SEG-11
#pragma once

/**
 * @file stage_definition.hpp
 * @brief StageDefinition: the durable identity of a stage, a PipelineSpec, an imported file
 * or an object rule plus the layers, rasters and stage names only a workspace can supply.
 */

#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/core/ids.hpp>
#include <slideio/processor/pipeline/export.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/pipeline/pipeline_spec.hpp>
#include <slideio/processor/storage/types.hpp>

#include <cstdint>
#include <memory>

namespace slideio::processor {

namespace detail {
struct StageDefinitionAccess;
}

/**
 * @brief A named stage: what it computes (a PipelineSpec), imports (a file) or runs over stored
 * objects (an object rule), and what it reads, writes, annotates and depends on, declared in the
 * vocabulary of one workspace's store.
 *
 * Builder members return the definition so calls chain. Nothing is validated against a
 * store here; StageRegistry::declare() resolves the ids and the stage names. Layers a
 * stage reads, annotates or is restricted to, and layers it reads as rasters, appear
 * once each in readLayerAt() in the order they were first declared. Declaring a
 * layer, raster or explicit dependency twice with the same value keeps one entry.
 * Strings in are UTF-8 and copied; strings out are owned by the definition.
 * @par Thread-safety
 * ThreadConfined.
 * @par Requirements
 * UR-STG-2, UR-STG-3, UR-STG-4, UR-STG-10, UR-STG-13, UR-STG-14, UR-IMG-5, UR-RES-20
 */
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS StageDefinition {
public:
    /**
     * @brief Starts a definition with an empty pipeline and no declarations.
     * @param name UTF-8 stage name; copied.
     * @throws InvalidArgumentError When the name is null or empty.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-2
     */
    explicit StageDefinition(const char* name);
    /**
     * @brief Copies a definition; the copy is independent of the original.
     * @param other The definition to copy.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Thread-safety
     * ThreadConfined: @p other must not change during the call.
     * @par Requirements
     * UR-STG-2
     */
    StageDefinition(const StageDefinition& other);
    /**
     * @brief Replaces this definition with a copy of another.
     * @param other The definition to copy.
     * @return This definition.
     * @throws std::bad_alloc When memory is exhausted; this definition is then unchanged.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-2
     */
    StageDefinition& operator=(const StageDefinition& other);
    ~StageDefinition();

    /**
     * @brief Declares a layer this stage reads, by spatial query or to assert edges
     * against. Callable more than once. A stage depends on every stage that writes a
     * layer it reads (SDS 04 4.3).
     * @param layer The layer.
     * @return This definition.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-3
     */
    StageDefinition& readsLayer(LayerId layer);

    /**
     * @brief Declares a layer this stage may write. Callable more than once: one stage
     * may emit several layers in one pass.
     * @param layer The layer.
     * @return This definition.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-2
     */
    StageDefinition& writesLayer(LayerId layer);

    /**
     * @brief Declares a layer whose objects this stage may annotate. Implies
     * readsLayer() for it, never writesLayer(): an annotator is not a writer of the
     * layer (SDS 04 4.3). Callable more than once.
     * @param layer The layer.
     * @return This definition.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-3
     */
    StageDefinition& annotatesLayer(LayerId layer);

    /**
     * @brief Declares an ordering edge that is not a data dependency. Prefer
     * readsLayer().
     * @param stageName UTF-8 name of the earlier stage; copied.
     * @return This definition.
     * @throws InvalidArgumentError When the name is null or empty.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-2
     */
    StageDefinition& dependsOn(const char* stageName);

    /**
     * @brief Sets what the stage computes: channels, ROI or polygon, and the operation
     * chain.
     * @param spec The pipeline; copied. A later call replaces an earlier one.
     * @return This definition.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-IMG-5, UR-STG-4
     */
    StageDefinition& pipeline(const PipelineSpec& spec);

    /**
     * @brief Declares the persisted raster this stage writes. At most one: a raster has
     * a single producing stage.
     * @param raster The raster.
     * @return This definition.
     * @throws InvalidArgumentError When a raster was already declared as written.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-10
     */
    StageDefinition& writesRaster(RasterId raster);

    /**
     * @brief Binds a persisted raster as an auxiliary input under a name. The
     * dependency on its writer is derived (SDS 04 4.3). A binding name is unique across
     * readsRaster() and readsLayerAsRaster(); repeating the same binding exactly is a
     * no-op.
     * @param bindingName UTF-8 binding name; copied.
     * @param raster The raster.
     * @return This definition.
     * @throws InvalidArgumentError When the binding name is null or empty, or already
     * binds another input of this stage (the message names the stage and the binding).
     * @throws std::bad_alloc When memory is exhausted.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-10
     */
    StageDefinition& readsRaster(const char* bindingName, RasterId raster);

    /**
     * @brief Binds an earlier stage's layer as an auxiliary raster input under a name.
     * Implies readsLayer(). Callable more than once with different names; a binding name
     * is unique across readsRaster() and readsLayerAsRaster(), and repeating the same
     * binding exactly (layer and content included) is a no-op.
     * @param bindingName UTF-8 binding name; copied.
     * @param layer The layer.
     * @param content What the raster holds.
     * @return This definition.
     * @throws InvalidArgumentError When the binding name is null or empty, or already
     * binds another input of this stage (the message names the stage and the binding).
     * @throws std::bad_alloc When memory is exhausted.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-3
     */
    StageDefinition& readsLayerAsRaster(const char* bindingName, LayerId layer, LayerRasterContent content);

    /**
     * @brief Binds the objects an ObjectQuery selects from a layer as an auxiliary raster
     * input under a name. Implies readsLayer() of the query's layer. The binding rules of
     * the three-argument overload apply, and two bindings are the same only when their
     * queries select by the same filters (bound order is irrelevant).
     * readsLayerAsRaster(name, layer, content) is readsLayerAsRaster(name,
     * ObjectQuery().layer(layer), content).
     * @param bindingName UTF-8 binding name; copied.
     * @param query The selection. It must name a layer, set no limit and not ask for
     * StageVisibility::IncludeInFlight. Copied.
     * @param content What the raster holds.
     * @return This definition.
     * @throws InvalidArgumentError When the binding name is null or empty, when the query
     * has no layer, a limit, IncludeInFlight visibility or a non-finite measurement bound (the
     * message names the binding),
     * or when the binding already binds another input of this stage.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-3, UR-SEG-11
     */
    StageDefinition& readsLayerAsRaster(const char* bindingName, const ObjectQuery& query,
                                        LayerRasterContent content);

    /**
     * @brief Restricts processing to the objects of an earlier stage's layer. Implies
     * readsLayer(). A later call replaces an earlier one.
     * @param layer The layer.
     * @return This definition.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-3
     */
    StageDefinition& restrictToLayer(LayerId layer);

    /**
     * @brief Makes this an import stage: its objects come from a file, not from a pipeline.
     *
     * An import stage writes one layer and declares no pipeline, no layer or raster input,
     * no written raster and no restriction; StageRegistry::declare() refuses anything else,
     * and an empty path. The file is not opened here. The path is part of the declaration,
     * so another path is a changed stage.
     * @param kind What the file holds.
     * @param path UTF-8 path of the file; copied as given.
     * @return This definition. A later call replaces the kind and the path.
     * @throws InvalidArgumentError When the path is null, or `kind` is not an enumerator.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-RES-20, UR-STG-13
     */
    StageDefinition& importsFile(ImportKind kind, const char* path);

    /**
     * @brief Sets how the import treats labels the vocabulary lacks. Has no effect on a
     * stage without importsFile().
     * @param policy The policy; ImportPolicy::Strict until this is called.
     * @return This definition.
     * @throws InvalidArgumentError When `policy` is not an enumerator.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-RES-20, UR-STG-13
     */
    StageDefinition& importPolicy(ImportPolicy policy);

    /**
     * @brief Maps a pixel value of a label mask to a vocabulary label. Callable more than
     * once; the same value twice keeps the last label. For ImportKind::LabelMask only:
     * StageRegistry::declare() refuses it on a GeoJSON import. Has no effect on a stage
     * without importsFile().
     * @param value The pixel value.
     * @param label UTF-8 label name; copied.
     * @return This definition.
     * @throws InvalidArgumentError When the label is null or empty.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-RES-20, UR-STG-13
     */
    StageDefinition& labelValue(int64_t value, const char* label);

    /**
     * @brief Selects the objects an object stage runs its rule over: the objects of one
     * layer that pass the query's filters.
     *
     * Implies annotatesLayer() of the query's layer, and so readsLayer(). An object stage
     * names its rule with objectRule() and annotates that layer only: it has no pipeline, no
     * import, no written layer, no raster input and no restriction, which
     * StageRegistry::declare() checks. It may read other layers (readsLayer()) and depend on
     * other stages (dependsOn()). It declares a raster with writesRaster() exactly when its
     * rule writes one, of the rule's format, which StageRunner checks before the run.
     *
     * The layer makes the stage depend on every stage that writes it, but not on a stage that
     * only annotates its objects. When the selection filters on a label, or bounds a
     * measurement, that another stage asserts, name that stage with dependsOn(): otherwise
     * this stage does not become stale when that one runs again.
     *
     * A label must be in the vocabulary when the stage is declared. SlideRun declares every
     * stage of a pipeline file before it runs any, so on a new workspace a file cannot select
     * by a label, other than a standard one, that a stage of the same file registers. Select
     * by the measurement the classifying stage asserts instead, such as the `class` of
     * `object.threshold_classes`, with ObjectQuery::measurementAtLeast() and
     * ObjectQuery::measurementAtMost(), and name that stage with dependsOn().
     * @param selection The selection. It must name a layer, set no limit and not ask for
     * StageVisibility::IncludeInFlight. Copied.
     * @return This definition. A later call replaces the selection; the layer the replaced one
     * implied is no longer annotated or read unless another declaration names it.
     * @throws InvalidArgumentError When the query has no layer, a limit, IncludeInFlight
     * visibility or a non-finite measurement bound; the message names the stage, and the
     * definition is unchanged.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14
     */
    StageDefinition& selectsObjects(const ObjectQuery& selection);

    /**
     * @brief Makes this an object stage: the named rule runs over the objects
     * selectsObjects() selects, in place of a pipeline.
     *
     * The name is resolved through OperationCatalog when the stage runs, not here. The name
     * and the parameters are part of the declaration, so other parameters are a changed stage.
     * @param name UTF-8 catalog name of the rule, `object.<rule>`; copied.
     * @param parameters The rule's parameters; copied.
     * @return This definition. A stage has one rule: a later call replaces the name and the
     * parameters.
     * @throws InvalidArgumentError When the name is null or empty.
     * @throws std::bad_alloc When memory is exhausted; the definition is then unchanged.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14
     */
    StageDefinition& objectRule(const char* name, const OperationParameters& parameters);

    /**
     * @brief Returns the stage name.
     * @return A UTF-8 string valid for the life of the definition.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-2
     */
    const char* name() const noexcept;

    /**
     * @brief Returns the pipeline.
     * @return The spec; empty until pipeline() is called.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-IMG-5
     */
    const PipelineSpec& pipeline() const noexcept;

    /**
     * @brief Counts the layers read: explicit reads, annotated layers, the restriction
     * and the layers read as rasters, each once.
     * @return The count.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-3
     */
    int32_t readLayerCount() const noexcept;
    /**
     * @brief Returns a layer read, in first-declaration order.
     * @param index Position, 0 to readLayerCount() - 1.
     * @return The layer.
     * @throws InvalidArgumentError When the index is out of range.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-3
     */
    LayerId readLayerAt(int32_t index) const;

    /**
     * @brief Counts the layers this stage may write.
     * @return The count.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-2
     */
    int32_t writtenLayerCount() const noexcept;
    /**
     * @brief Returns a layer this stage may write.
     * @param index Position, 0 to writtenLayerCount() - 1.
     * @return The layer.
     * @throws InvalidArgumentError When the index is out of range.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-2
     */
    LayerId writtenLayerAt(int32_t index) const;

    /**
     * @brief Counts the layers this stage may annotate.
     * @return The count.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-3
     */
    int32_t annotatedLayerCount() const noexcept;
    /**
     * @brief Returns a layer this stage may annotate.
     * @param index Position, 0 to annotatedLayerCount() - 1.
     * @return The layer.
     * @throws InvalidArgumentError When the index is out of range.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-3
     */
    LayerId annotatedLayerAt(int32_t index) const;

    /**
     * @brief Tells whether a written raster was declared.
     * @return True after writesRaster().
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-10
     */
    bool writesAnyRaster() const noexcept;
    /**
     * @brief Returns the written raster.
     * @return The raster; invalid when writesAnyRaster() is false.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-10
     */
    RasterId writtenRaster() const noexcept;

    /**
     * @brief Counts the persisted rasters bound as inputs.
     * @return The count.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-10
     */
    int32_t readRasterCount() const noexcept;
    /**
     * @brief Returns the binding name of a raster input.
     * @param index Position, 0 to readRasterCount() - 1.
     * @return A UTF-8 string valid for the life of the definition.
     * @throws InvalidArgumentError When the index is out of range.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-10
     */
    const char* readRasterBindingAt(int32_t index) const;
    /**
     * @brief Returns a raster bound as an input.
     * @param index Position, 0 to readRasterCount() - 1.
     * @return The raster.
     * @throws InvalidArgumentError When the index is out of range.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-10
     */
    RasterId readRasterAt(int32_t index) const;

    /**
     * @brief Counts the layers bound as raster inputs.
     * @return The count.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-3
     */
    int32_t rasterLayerCount() const noexcept;
    /**
     * @brief Returns the binding name of a layer read as a raster.
     * @param index Position, 0 to rasterLayerCount() - 1.
     * @return A UTF-8 string valid for the life of the definition.
     * @throws InvalidArgumentError When the index is out of range.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-3
     */
    const char* rasterBindingAt(int32_t index) const;
    /**
     * @brief Returns a layer read as a raster.
     * @param index Position, 0 to rasterLayerCount() - 1.
     * @return The layer.
     * @throws InvalidArgumentError When the index is out of range.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-3
     */
    LayerId rasterLayerAt(int32_t index) const;
    /**
     * @brief Returns the query selecting the objects of a layer read as a raster.
     * @param index Position, 0 to rasterLayerCount() - 1.
     * @return The query, which names the layer. A binding declared with a layer only
     * holds the query selecting that layer's objects unfiltered. The reference is valid
     * until the definition's next readsLayerAsRaster() call, which may move its
     * bindings, or until the definition is assigned to or destroyed.
     * @throws InvalidArgumentError When the index is out of range.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-3, UR-SEG-11
     */
    const ObjectQuery& rasterQueryAt(int32_t index) const;
    /**
     * @brief Returns what a layer read as a raster holds.
     * @param index Position, 0 to rasterLayerCount() - 1.
     * @return The content.
     * @throws InvalidArgumentError When the index is out of range.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-3
     */
    LayerRasterContent rasterContentAt(int32_t index) const;

    /**
     * @brief Counts the explicit stage dependencies.
     * @return The count.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-2
     */
    int32_t explicitDependencyCount() const noexcept;
    /**
     * @brief Returns the name of an explicit dependency.
     * @param index Position, 0 to explicitDependencyCount() - 1.
     * @return A UTF-8 string valid for the life of the definition.
     * @throws InvalidArgumentError When the index is out of range.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-2
     */
    const char* explicitDependencyAt(int32_t index) const;

    /**
     * @brief Tells whether the stage is restricted to a layer.
     * @return True after restrictToLayer().
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-3
     */
    bool hasLayerRestriction() const noexcept;
    /**
     * @brief Returns the layer the stage is restricted to.
     * @return The layer; invalid when hasLayerRestriction() is false.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-3
     */
    LayerId layerRestriction() const noexcept;

    /**
     * @brief Tells whether this is an import stage.
     * @return True after importsFile().
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-RES-20, UR-STG-13
     */
    bool hasImport() const noexcept;
    /**
     * @brief Returns what the imported file holds.
     * @return The kind.
     * @throws InvalidArgumentError When hasImport() is false.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-RES-20, UR-STG-13
     */
    ImportKind importKind() const;
    /**
     * @brief Returns the path of the imported file, as given.
     * @return A UTF-8 string valid until the next importsFile() call, or until the
     * definition is assigned to or destroyed.
     * @throws InvalidArgumentError When hasImport() is false.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-RES-20, UR-STG-13
     */
    const char* importPath() const;
    /**
     * @brief Returns how the import treats labels the vocabulary lacks.
     * @return The policy; ImportPolicy::Strict unless importPolicy() set another.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-RES-20, UR-STG-13
     */
    ImportPolicy importPolicyValue() const noexcept;
    /**
     * @brief Counts the pixel values mapped to labels.
     * @return The count of distinct values.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-RES-20, UR-STG-13
     */
    int32_t labelValueCount() const noexcept;
    /**
     * @brief Returns a mapped pixel value, in ascending order.
     * @param index Position, 0 to labelValueCount() - 1.
     * @return The pixel value.
     * @throws InvalidArgumentError When the index is out of range.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-RES-20, UR-STG-13
     */
    int64_t labelValueAt(int32_t index) const;
    /**
     * @brief Returns the label a pixel value is mapped to.
     * @param index Position, 0 to labelValueCount() - 1.
     * @return A UTF-8 string valid until the next labelValue() call, or until the
     * definition is assigned to or destroyed.
     * @throws InvalidArgumentError When the index is out of range.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-RES-20, UR-STG-13
     */
    const char* labelNameAt(int32_t index) const;

    /**
     * @brief Tells whether this is an object stage.
     * @return True after objectRule().
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14
     */
    bool hasObjectRule() const noexcept;
    /**
     * @brief Returns the query selecting the objects the rule runs over.
     * @return The query, which names the layer. The reference is valid until the next
     * selectsObjects() call, or until the definition is assigned to or destroyed.
     * @throws InvalidArgumentError When hasObjectRule() is false, or when selectsObjects()
     * was not called.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14
     */
    const ObjectQuery& selection() const;
    /**
     * @brief Returns the catalog name of the object rule.
     * @return A UTF-8 string valid until the next objectRule() call, or until the
     * definition is assigned to or destroyed.
     * @throws InvalidArgumentError When hasObjectRule() is false.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14
     */
    const char* objectRuleName() const;
    /**
     * @brief Returns the parameters of the object rule.
     * @return The parameters, as given. The reference is valid until the next objectRule()
     * call, or until the definition is assigned to or destroyed.
     * @throws InvalidArgumentError When hasObjectRule() is false.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14
     */
    const OperationParameters& objectRuleParameters() const;

private:
    friend struct detail::StageDefinitionAccess;
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace slideio::processor
