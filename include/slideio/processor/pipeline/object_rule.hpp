// Requirements: UR-STG-14, UR-ALG-9, UR-RES-5, UR-STG-3, UR-SPA-3
#pragma once

/**
 * @file object_rule.hpp
 * @brief ObjectRule and what it works with: a computation over stored objects
 * rather than pixels, and the factory the catalog resolves it by.
 */

#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/data_type.hpp>
#include <slideio/processor/core/flow.hpp>
#include <slideio/processor/core/geometry.hpp>
#include <slideio/processor/core/ids.hpp>
#include <slideio/processor/core/object_query.hpp>
#include <slideio/processor/core/object_record.hpp>
#include <slideio/processor/pipeline/export.hpp>
#include <slideio/processor/pipeline/operation_parameters.hpp>
#include <slideio/processor/pipeline/parameter_descriptor.hpp>

#include <cstdint>
#include <memory>

namespace slideio::processor {

class AnnotationStore;

/**
 * @brief Translates between label names and label ids for a rule.
 * @par Thread-safety
 * ThreadConfined: a rule uses it on the thread that calls the rule.
 * @par Requirements
 * UR-STG-14
 */
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS LabelResolver {
public:
    /**
     * @brief Destroys the resolver.
     * @throws Nothing.
     */
    virtual ~LabelResolver();
    /**
     * @brief Looks a label up by name.
     * @param name The UTF-8 label name.
     * @return The label; invalid when there is none of that name.
     * @throws ProcessorError Implementation-defined.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14
     */
    virtual LabelId find(const char* name) const = 0;
    /**
     * @brief Registers a workspace-local label, unless find() already resolves the name.
     * @param name The UTF-8 label name.
     * @return The new label, or the existing one.
     * @throws ProcessorError Implementation-defined.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14
     */
    virtual LabelId add(const char* name) = 0;
    /**
     * @brief Returns the name of a label.
     * @param label The label.
     * @return The UTF-8 name.
     * @throws ProcessorError Implementation-defined.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14
     */
    virtual const char* nameOf(LabelId label) const = 0;
};

/**
 * @brief Read-only view of what the stage running a rule declared, so the rule
 * can check that the layers and stages its parameters name were declared.
 * @par Thread-safety
 * ThreadConfined.
 * @par Requirements
 * UR-STG-14
 */
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS StageDeclarationView {
public:
    /**
     * @brief Destroys the view.
     * @throws Nothing.
     */
    virtual ~StageDeclarationView();
    /**
     * @brief Returns the name of the stage.
     * @return The UTF-8 name, valid for the life of the view.
     * @throws ProcessorError Implementation-defined.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14
     */
    virtual const char* stageName() const = 0;
    /**
     * @brief Tells whether the stage declares that it reads a layer, by reading or by annotating it.
     * @param layer The UTF-8 layer name.
     * @return True when declared.
     * @throws ProcessorError Implementation-defined.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14
     */
    virtual bool readsLayerNamed(const char* layer) const = 0;
    /**
     * @brief Tells whether the stage explicitly depends on another stage.
     * @param stage The UTF-8 stage name.
     * @return True when the definition names @p stage as a dependency; a
     * dependency derived from layers does not count.
     * @throws ProcessorError Implementation-defined.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14
     */
    virtual bool dependsOnStage(const char* stage) const = 0;
    /**
     * @brief Returns the layer whose objects the stage selects.
     * @return The layer.
     * @throws ProcessorError Implementation-defined.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14
     */
    virtual LayerId selectionLayer() const = 0;
    /**
     * @brief Tells whether the stage declares that it writes a raster.
     * @return True when declared.
     * @throws ProcessorError Implementation-defined.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14, UR-SPA-3
     */
    virtual bool writesAnyRaster() const = 0;
};

/**
 * @brief One stored object as a rule sees it: its record, and the measurements
 * other stages asserted about it.
 *
 * It refers to the record and the annotation store and owns neither: both must
 * outlive the view and every copy of it. A record read through a cursor lasts
 * until the cursor moves, so a view of it does too.
 * @par Thread-safety
 * ThreadCompatible.
 * @par Requirements
 * UR-STG-14
 */
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS ObjectView {
public:
    /**
     * @brief Builds a view of an object.
     * @param record The object's record; must outlive the view.
     * @param annotations The store of the assertions about it; must outlive the view.
     * @throws Nothing.
     * @par Requirements
     * UR-STG-14
     */
    ObjectView(const ObjectRecord& record, const AnnotationStore& annotations);
    /**
     * @brief Returns the object's record.
     * @return The record given at construction.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-STG-14
     */
    const ObjectRecord& record() const noexcept;
    /**
     * @brief Returns the object's id.
     * @return record().id().
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-STG-14
     */
    ObjectId id() const noexcept;
    /**
     * @brief Reads a measurement the object's producer wrote.
     *
     * Only the producer's: a value another stage asserted is read with
     * assertedMeasurement(), which names that stage.
     * @param name The UTF-8 measurement name; null is never found.
     * @param out Receives the value when found; otherwise unchanged.
     * @return True when found.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-STG-14
     */
    bool measurement(const char* name, double& out) const;
    /**
     * @brief Reads a measurement one stage asserted about the object.
     * @param name The UTF-8 measurement name; null is never found.
     * @param stage The asserting stage.
     * @param out Receives the value when found; otherwise unchanged.
     * @return True when found; see AnnotationStore::assertedMeasurement().
     * @throws IoError When the store is closed, or when SQLite fails.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Thread-safety
     * ThreadCompatible.
     * @par Requirements
     * UR-STG-14
     */
    bool assertedMeasurement(const char* name, StageId stage, double& out) const;

private:
    const ObjectRecord* record_;
    const AnnotationStore* annotations_;
};

/**
 * @brief What a rule may read while it runs, and the sink of the parent edges it asserts.
 * @par Thread-safety
 * ThreadConfined.
 * @par Requirements
 * UR-STG-14
 */
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS RuleContext {
public:
    /**
     * @brief Destroys the context.
     * @throws Nothing.
     */
    virtual ~RuleContext();
    /**
     * @brief Returns the stored objects.
     * @return The source, valid for the life of the context.
     * @throws ProcessorError Implementation-defined.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14
     */
    virtual ObjectSource& objects() const = 0;
    /**
     * @brief Makes the view of a record read from objects().
     * @param record The record; must outlive the view.
     * @return The view.
     * @throws ProcessorError Implementation-defined.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14
     */
    virtual ObjectView view(const ObjectRecord& record) const = 0;
    /**
     * @brief Returns the labels.
     * @return The resolver, valid for the life of the context.
     * @throws ProcessorError Implementation-defined.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14
     */
    virtual LabelResolver& labels() = 0;
    /**
     * @brief Looks a stage up by name.
     * @param name The UTF-8 stage name.
     * @return The stage; invalid when there is none of that name.
     * @throws ProcessorError Implementation-defined.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14
     */
    virtual StageId stageNamed(const char* name) const = 0;
    /**
     * @brief Looks a layer up by name.
     * @param name The UTF-8 layer name.
     * @return The layer; invalid when there is none of that name.
     * @throws ProcessorError Implementation-defined.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14
     */
    virtual LayerId layerNamed(const char* name) const = 0;
    /**
     * @brief Reads the rule another stage runs.
     * @param stage The stage.
     * @param name Receives the rule's UTF-8 name when the stage has one, valid
     * for the life of the context; otherwise unchanged.
     * @param parameters Receives the rule's parameters when the stage has one;
     * otherwise unchanged.
     * @return False when the stage runs no rule.
     * @throws ProcessorError Implementation-defined.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14
     */
    virtual bool stageRule(StageId stage, const char*& name, OperationParameters& parameters) const = 0;
    /**
     * @brief Reads the level-0 pixel size.
     * @param out Receives micrometres per pixel when known; otherwise unchanged.
     * @return False when the pixel size is unknown.
     * @throws ProcessorError Implementation-defined.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14
     */
    virtual bool pixelSizeMicrometres(double& out) const = 0;
    /**
     * @brief Returns the run's cancellation token, for a rule to check in a long prepare().
     * @return The token, valid for the life of the context.
     * @throws ProcessorError Implementation-defined.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14
     */
    virtual const CancellationToken& cancellation() const = 0;
    /**
     * @brief Returns the sink for the parent edges of this run.
     *
     * For prepare() and apply(), not for validate(), which must not write. The edges it
     * accepts are attributed to the running stage and discarded with its output. The run
     * flushes the sink after the last apply().
     *
     * An object has one parent edge at most, whichever stage asserted it. Asserting one for
     * an object that another stage attached fails the run, even to the same parent, and the
     * commit drops the sink's whole pending batch, so a rule looks before it asserts.
     * parentOf() sees the edges of Complete stages only. A parent row of a stage that is
     * not Complete, a crashed one for example, refuses the assert too: a rule finds it with
     * a query of the child under AttachmentFilter::AttachedOnly and
     * StageVisibility::IncludeInFlight, as object.relate does.
     * @return The sink, valid until the run ends.
     * @throws ProcessorError Implementation-defined.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-RES-5, UR-STG-3, UR-STG-14
     */
    virtual EdgeSink& edges() = 0;
    /**
     * @brief Returns the parent of a semantic layer in the layer hierarchy.
     *
     * Lets validate() refuse what the sink of edges() would refuse during the run: the
     * parent's layer must be a proper ancestor of the child's.
     * @param layer The layer.
     * @return The parent layer; invalid for the pixel layer, a primitive layer or an
     * unknown one.
     * @throws ProcessorError Implementation-defined.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-RES-5, UR-STG-3, UR-STG-14
     */
    virtual LayerId parentLayer(LayerId layer) const = 0;
    /**
     * @brief Reads the parent of an object through a visible edge, whichever stage asserted it.
     *
     * An edge is visible when its stage is Complete, so the edges of the run itself are not.
     * False therefore does not promise that edges() will accept a parent for the child; see
     * there.
     * @param child The object.
     * @param out Receives the parent when found; otherwise unchanged.
     * @return True when found; false for an object without a parent and for an unknown one.
     * @throws ProcessorError Implementation-defined.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-RES-5, UR-STG-3, UR-STG-14
     */
    virtual bool parentOf(ObjectId child, ObjectId& out) const = 0;
    /**
     * @brief Returns the sink of the raster the stage writes.
     *
     * For ObjectRule::finish(). The run flushes the sink after finish().
     * @return The sink, valid while the stage runs; null when the stage writes no raster,
     * and outside the run.
     * @throws ProcessorError Implementation-defined.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14, UR-SPA-3
     */
    virtual RasterSink* raster() = 0;
    /**
     * @brief Returns the scene's rectangle.
     * @return The scene's level-0 rectangle in the coordinates of objects and raster tiles,
     * which are relative to the scene: its origin is (0, 0), wherever the scene lies in the slide.
     * @throws ProcessorError Implementation-defined.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14, UR-SPA-3
     */
    virtual Rect64 sceneRect() const = 0;
    /**
     * @brief Returns the memory ceiling of the workspace's configuration, for a rule that
     * sizes what it holds in memory.
     * @return The ceiling in bytes.
     * @throws ProcessorError Implementation-defined.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14, UR-SPA-3
     */
    virtual int64_t memoryCeilingBytes() const = 0;
};

/**
 * @brief A computation over stored objects: it annotates the objects a stage
 * selects, may assert parent edges through RuleContext::edges(), and may write
 * a raster through RuleContext::raster().
 *
 * The calls come in one order: validate(), then prepare() once, then apply()
 * once per selected object, then finish() once.
 * @par Thread-safety
 * ThreadConfined: one thread makes every call on an instance.
 * @par Requirements
 * UR-STG-14
 */
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS ObjectRule {
public:
    /**
     * @brief Destroys the rule.
     * @throws Nothing.
     */
    virtual ~ObjectRule();
    /**
     * @brief Returns the name of the factory that created the rule.
     * @return A non-empty UTF-8 name, valid for the life of the rule.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14
     */
    virtual const char* name() const noexcept = 0;
    /**
     * @brief Checks the parameters against the workspace and the stage's
     * declarations, before anything changes.
     *
     * It must not write; labels are registered in prepare().
     * @param context What the rule may read.
     * @param stage What the stage declared.
     * @throws InvalidArgumentError When the rule cannot run as declared.
     * @throws ProcessorError What the context throws.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14
     */
    virtual void validate(const RuleContext& context, const StageDeclarationView& stage) = 0;
    /**
     * @brief Registers the labels the rule asserts and computes what apply()
     * needs from the whole selection.
     * @param context What the rule may read.
     * @param selection The objects apply() will be given.
     * @throws ProcessorError When the rule cannot be prepared, or what the context throws.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14
     */
    virtual void prepare(RuleContext& context, const ObjectQuery& selection) = 0;
    /**
     * @brief Annotates one object, or skips it.
     * @param object The object; valid during the call only.
     * @param sink Receives the labels and measurements asserted about it.
     * @return True when the object was annotated, false when it was skipped.
     * @throws ProcessorError When the rule fails, or what the sink throws.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14
     */
    virtual bool apply(const ObjectView& object, AnnotationSink& sink) = 0;
    /**
     * @brief Completes the pass: called once, after the pass over the selection and before
     * the stage's writers flush.
     *
     * A rule that writes a raster hands its tiles to RuleContext::raster() here. The
     * default does nothing.
     * @param context What the rule may read and write.
     * @throws ProcessorError When the rule fails, or what the context's sinks throw.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14, UR-SPA-3
     */
    virtual void finish(RuleContext& context);
};
/** @brief Sole ownership of a rule: one instance serves one run. */
using ObjectRulePtr = std::unique_ptr<ObjectRule>;

/**
 * @brief Creates one kind of object rule and describes it; registered in
 * OperationCatalog beside the operation factories.
 * @par Thread-safety
 * Implementations must be safe to use concurrently: the catalog calls them from
 * any thread.
 * @par Requirements
 * UR-STG-14, UR-ALG-6, UR-ALG-9
 */
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS ObjectRuleFactory {
public:
    /**
     * @brief Destroys the factory.
     * @throws Nothing.
     */
    virtual ~ObjectRuleFactory();
    /**
     * @brief Returns the name the catalog registers the factory under.
     * @return A UTF-8 name that starts with `object.`, valid for the life of the factory.
     * @par Thread-safety
     * Must be safe to call concurrently.
     * @par Requirements
     * UR-STG-14
     */
    virtual const char* name() const = 0;
    /**
     * @brief Builds a rule from its parameters.
     * @param parameters The parameters.
     * @return The rule, never null; its name() is this factory's.
     * @throws InvalidArgumentError When the parameters are not acceptable.
     * @par Thread-safety
     * Must be safe to call concurrently.
     * @par Requirements
     * UR-STG-14
     */
    virtual ObjectRulePtr create(const OperationParameters& parameters) const = 0;
    /**
     * @brief Says what the rule does, in one sentence.
     * @return A UTF-8 text, valid for the life of the factory.
     * @par Thread-safety
     * Must be safe to call concurrently.
     * @par Requirements
     * UR-ALG-9
     */
    virtual const char* description() const = 0;
    /**
     * @brief Visits every parameter declaration create() accepts, in a fixed order.
     * @param visit Called once per declaration; not null. Each descriptor handed
     * to it stays valid for the life of the factory.
     * @param context Passed to @p visit unchanged.
     * @par Thread-safety
     * Must be safe to call concurrently.
     * @par Requirements
     * UR-ALG-9
     */
    virtual void forEachParameter(void (*visit)(const ParameterDescriptor&, void*), void* context) const = 0;
    /**
     * @brief Names what the rule's results are checked against.
     * @return A non-empty UTF-8 text, valid for the life of the factory; see
     * OperationFactory::correctnessReference().
     * @par Thread-safety
     * Must be safe to call concurrently.
     * @par Requirements
     * UR-ALG-6
     */
    virtual const char* correctnessReference() const = 0;
    /**
     * @brief Says whether the rule writes a raster, and of what format.
     *
     * True means that every stage running this rule writes one raster of exactly that type
     * and plane count.
     * @param type Receives the sample type when the rule writes a raster; otherwise unchanged.
     * @param planeCount Receives the number of planes when the rule writes a raster;
     * otherwise unchanged.
     * @return True when the rule writes a raster. The default returns false.
     * @par Thread-safety
     * Must be safe to call concurrently.
     * @par Requirements
     * UR-STG-14, UR-ALG-9, UR-SPA-3
     */
    virtual bool writtenRasterFormat(DataType& type, int32_t& planeCount) const;
};
/** @brief Shared ownership of a rule factory, as the catalog holds it. */
using ObjectRuleFactoryPtr = std::shared_ptr<const ObjectRuleFactory>;

} // namespace slideio::processor
