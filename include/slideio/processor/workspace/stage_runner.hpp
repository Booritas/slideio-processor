// Requirements: UR-STG-3, UR-STG-5, UR-STG-6, UR-STG-7, UR-STG-10, UR-EXE-1, UR-EXE-4, UR-EXE-5, UR-EXE-10, UR-RES-19, UR-RES-20, UR-RES-21, UR-SEG-11, UR-SEG-14, UR-STG-14
#pragma once

/**
 * @file stage_runner.hpp
 * @brief StageRunner: runs one declared stage of a workspace to completion.
 */

#include <slideio/processor/core/control.hpp>
#include <slideio/processor/core/ids.hpp>
#include <slideio/processor/pipeline/export.hpp>
#include <slideio/processor/workspace/workspace.hpp>

#include <cstdint>
#include <memory>

namespace slideio::processor {

/**
 * @brief Runs one stage of a workspace: checks it may run, builds its Pipeline from the
 * stored definition, wires the stage's writers as the sinks, executes across the tile
 * grid, flushes the writers (objects, then edges, then annotations, then the raster,
 * last) and records the outcome in the store.
 *
 * run() refuses, before changing anything, a read-only workspace (IoError) and then,
 * with a StageError naming the stage, a workspace in which another StageRunner is inside
 * run(), a stage whose record could not be read, a stage with a dependency that is not
 * Complete or is stale (the message names the first such dependency, in
 * StageRegistry::dependencyAt() order), a stage that writes a raster another stage
 * populated (the message names the raster and that stage), and a stage whose Pipeline,
 * built from its definition and bound to its written layers, auxiliary rasters and
 * restriction, fails Pipeline::validate() or cannot be built (an unregistered
 * operation, an operation producing objects with no written layer to target, two
 * operations targeting one layer, a bad auxiliary binding, an unreadable stored raster,
 * an operation that asserts measurements, such as `measure.intensity`, in a stage that
 * declares no StageDefinition::annotatesLayer(), and so on). A stale stage whose
 * dependencies are current is runnable: running it is how it becomes current.
 *
 * The read-only, run-slot, record, dependency and raster refusals come first, with their own
 * errors. The cancellation token is checked after them, before the preparations (building and
 * validating the Pipeline, checking an import's file), and again after the preparations. A
 * token found cancelled at either check, or by the GeoJSON file check while it reads, ends
 * run() with a CancelledError and nothing changed; a preparation that fails is reported as its
 * refusal. A cancellation that arrives after the last check ends the run as a cancelled one,
 * the stage Cancelled with no objects, unless it arrives too late to be seen (run()).
 *
 * Once past those refusals, a re-run first marks every direct dependent stale; then the
 * stage is set Running; then a re-run discards the stage's prior objects, edges,
 * annotations and raster. A stage that reads the raster it writes reads it as it is
 * after the discard, never its own prior output. On success every written layer records
 * the run's analysis level, the run's counters are stored and the stage is set Complete
 * in one transaction, and its stale flag is cleared, in that order, after the flushes. Any
 * failure from the re-run preparation on leaves the stage Failed, or Cancelled for a
 * cancellation, best effort, and propagates.
 *
 * An import stage (StageDefinition::importsFile()) runs under the same refusals, order and
 * outcomes. For ImportKind::GeoJson, GeoJsonImporter, in place of a pipeline, reads its file
 * into its written layer.
 * The stage's import policy is the vocabulary's (VocabularyRegistry::importPolicy()) for the
 * duration of the import, and the previous one is restored however it ends; a process that
 * dies during the import leaves the stage's. Under ImportPolicy::Permissive a label the
 * vocabulary lacks is registered, and stays registered when the run then fails or is
 * cancelled. The provenance record the file carries is not stored.
 *
 * The import's file is checked before the run starts. A file that is missing, cannot be
 * opened or parsed, or under ImportPolicy::Strict names a label the vocabulary lacks (a
 * GeoJSON classification or a StageDefinition::labelValue() of a label mask), is one of the
 * refusals (StageError "cannot run", naming the stage and the path), as is a label mask of
 * the wrong type, channel count or size (below): the stage and what an earlier import stored
 * stay as they were. For GeoJSON the whole file is read for this check
 * (GeoJsonImporter::validate()). A file that passes it but then fails while importing
 * (changed since the check, mask pixels that cannot be read, a writer fault, an object the
 * store refuses or an anchor collision) leaves the stage Failed with no objects, and a
 * cancellation after the start leaves it Cancelled with none.
 *
 * For ImportKind::LabelMask, scene 0 of the file is traced tile by tile, without reading a
 * slide pixel: each 4-connected region of one non-zero value becomes one object, whatever the
 * tile size, with the value as its measurement "maskValue". The mask must have one channel of
 * type Int32 or a narrower integer type and exactly the size of a level of the slide, which is
 * the run's analysis level; any other mask, or a file SlideIO cannot open, is one of the
 * refusals. The stage then asserts the label of each StageDefinition::labelValue() on its
 * objects of that value; objects of other values stay unlabelled. A label the vocabulary lacks
 * is refused under Strict and registered under Permissive, as above, whether or not the mask
 * has its value; the vocabulary's own policy is neither consulted nor changed.
 *
 * An object stage (StageDefinition::selectsObjects() and objectRule()) runs under the same
 * refusals, order and outcomes, with an ObjectRule in place of a pipeline. In place of the
 * Pipeline's, its last refusals are, in this order: a selection whose layer is not semantic; a
 * rule OperationCatalog::createRule() cannot create, because no rule has the name or its
 * parameters are not acceptable; a selection filtering on a label the vocabulary does not
 * recognise (VocabularyRegistry::isRecognised()); a stage that writes a raster
 * (StageDefinition::writesRaster()) whose rule writes none
 * (ObjectRuleFactory::writtenRasterFormat()); a rule that writes a raster in a stage that
 * declares none; a declared raster whose sample type or plane count is not the rule's; and a
 * rule whose ObjectRule::validate() throws InvalidArgumentError, as one does whose parameter
 * names a layer or a stage the stage does not declare. The message carries the text of the
 * error. The run calls ObjectRule::prepare() once, then ObjectRule::apply() once for each
 * object of the selection that a Complete stage produced, then ObjectRule::finish() once,
 * all on the thread that called run(). The cancellation token is checked, and progress
 * reported as objects visited of the selection's count, after every
 * AnnotationWriter::batchSizeAnnotations() objects and at the end; the token is checked once
 * more after finish(). The writers are then flushed: annotations, edges, and the raster, if
 * the stage writes one, last. A re-run discards the stage's annotations, parent edges and
 * raster and leaves the objects, which are other stages'; a failed or cancelled run leaves
 * no raster. A label the rule registers stays in the vocabulary when the run then fails or is
 * cancelled; a refused run registers none.
 *
 * The stored outcome (StageStateReader::outcome()) is empty for a Complete stage,
 * "cancelled" for a Cancelled one, and for a Failed one the text of the error: the cause
 * it wraps, else its message, cut to at most 4096 bytes. The stored counters
 * (StageStateReader::counters()) of a Complete stage are one JSON object of integers, its
 * keys objectsWritten, edgesAsserted, derivedEdges, truncatedObjects, droppedPixels,
 * removedObjects, keptWholeObjects, oversizeObjects, mergedObjects, objectsImported,
 * labelsRegistered, featuresSkipped, objectsAnnotated and objectsSkipped, in that order: the
 * values of the accessors below. objectsImported and featuresSkipped are 0 for a stage with a pipeline or
 * an object rule, labelsRegistered is 0 for a stage with a pipeline, and objectsAnnotated and
 * objectsSkipped are 0 for a stage with a pipeline or an import. A Failed or Cancelled stage
 * has the empty object, and a
 * Running one the empty text: setting it Running clears the previous run's counters.
 *
 * Every error leaving run(), but std::bad_alloc, names the stage in the message and in
 * ErrorContext::stageName; a failed or cancelled import names its file in the message too.
 * The runner adds no slide path to any message; a wrapped error's ErrorContext::cause carries the
 * original error's text unchanged.
 * @par Thread-safety
 * ThreadConfined; one runner at a time per workspace.
 * @par Requirements
 * UR-STG-3, UR-STG-5, UR-STG-6, UR-STG-7, UR-STG-10, UR-EXE-1, UR-EXE-4, UR-EXE-5,
 * UR-EXE-10, UR-RES-20, UR-RES-21, UR-SEG-14, UR-STG-14
 */
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS StageRunner {
public:
    /**
     * @brief Binds a runner to a stage of a workspace. Runs nothing.
     * @param workspace The workspace; borrowed, must outlive the runner.
     * @param stage The stage, as declared in the workspace's StageRegistry.
     * @throws InvalidArgumentError When the registry does not know @p stage.
     * @throws IoError In a read-only workspace, when re-reading the changed stages fails.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-3
     */
    StageRunner(Workspace& workspace, StageId stage);
    /**
     * @brief Releases the runner. Does not touch the workspace.
     * @throws Nothing.
     */
    ~StageRunner();

    StageRunner(const StageRunner&) = delete;             ///< Not copyable.
    StageRunner& operator=(const StageRunner&) = delete;  ///< Not copyable.

    /**
     * @brief Sets the observer that receives the run's progress, each report naming the
     * stage. Borrowed, may be null, must outlive run(). The observer is called from the
     * run's worker threads, or for an object stage from the thread that called run().
     * @param observer The observer, or null for none.
     * @return This runner, for chaining.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-EXE-4
     */
    StageRunner& progress(ProgressObserver* observer) noexcept;
    /**
     * @brief Sets the token that cancels the run. The token is copied and shares its flag
     * with the original.
     * @param token The token.
     * @return This runner, for chaining.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-EXE-4
     */
    StageRunner& cancellation(const CancellationToken& token) noexcept;

    /**
     * @brief Runs the stage to completion.
     * @throws IoError When the workspace is read-only; nothing is changed.
     * @throws StageError When another runner of the workspace is inside run(), the
     * stage's record is unreadable, a dependency is not Complete or is stale, the stage
     * writes a raster another stage populated, or the stage's bound Pipeline cannot be
     * built or fails validate(), or the stage's import file is refused (above): missing,
     * unopenable or unparseable, naming under Strict a label the vocabulary lacks, or a label
     * mask of the wrong type, channel count or size, or the stage's object rule is refused
     * (above); nothing is changed, and when the Pipeline
     * is at fault the cause is the pipeline's error, whose operation, when it names one, is
     * copied. Also when reading the stage's state fails before that (a closed workspace),
     * with the original error as the cause. Also for every ProcessorError of the run itself,
     * from the re-run preparation to the final status write: the stage is left Failed
     * (best effort) and the error carries the original error's text as its cause, and
     * copies the operation and tile when the original names them. A StageError naming
     * this stage propagates unchanged; one naming another stage (a nested runner's) is
     * wrapped.
     * @throws CancelledError When the run's token is found cancelled before or after the
     * preparations (above; nothing is changed) or is cancelled after that last check and
     * before the flushes (the stage is left Cancelled with no objects, best effort); it
     * names the stage. A cancellation that
     * arrives once the flushes have begun is not seen and the stage completes, except that a
     * label-mask import sees it until its labels are flushed, and an object stage until the
     * last objects' annotations are.
     * @throws IoError When a std::system_error (std::filesystem::filesystem_error
     * included) or a std::ios_base::failure that is not a ProcessorError escapes the run,
     * with its text as the cause; the stage is left Failed, or, at the gate, unchanged.
     * @throws InternalError When any other exception that is not a ProcessorError, of a
     * std::exception type or not, escapes the run, with its text, when it has one, as
     * the cause; the stage is left Failed, or, at the gate, unchanged.
     * @throws std::bad_alloc When allocation fails, unchanged; once the run has started
     * the stage is left Failed.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-3, UR-STG-5, UR-STG-10, UR-EXE-1, UR-EXE-4, UR-EXE-5, UR-EXE-10, UR-RES-20,
     * UR-RES-21, UR-STG-14
     */
    void run();

    /**
     * @brief Tells whether this run replaces an earlier one: the stage's status at the
     * start of the last run() was not Pending (Complete, Failed, Cancelled, or Running
     * left by a process that died mid-run). A refused run() updates it too. Before any
     * run() it answers for the status at construction.
     * @return True for a re-run.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-6
     */
    bool isRerun() const noexcept;
    /**
     * @brief The objects the last run committed, taken after the flushes; 0 before run()
     * and after a failed run.
     * @return The count.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-3
     */
    int64_t objectsWritten() const noexcept;
    /**
     * @brief The edges the last run asserted, taken after the flushes; 0 before run() and
     * after a failed run.
     * @return The count.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-3
     */
    int64_t edgesAsserted() const noexcept;
    /**
     * @brief The derived-from edges the last run asserted for tagged objects
     * (Pipeline::provenanceEdgeCount()); 0 before run() and after a failed run.
     *
     * Part of edgesAsserted(): the parent edges a stage asserts for Contains tags
     * count in edgesAsserted() only, so a stage that asserts none reports the same
     * figure for both.
     * @return The count; each run reports its own, not a sum.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-3, UR-SEG-11
     */
    int64_t derivedEdges() const noexcept;
    /**
     * @brief The objects the operations of the last run dropped as truncated
     * (Pipeline::truncatedObjectCount()); 0 before run() and after a failed run.
     *
     * One per dropped tile view, not per distinct object: each truncated object
     * counts at least once, one dropped in several tiles' views counts once per
     * view, and the figure depends on the tile size. 0 means nothing was dropped.
     * @return The count; each run reports its own, not a sum.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-3
     */
    int64_t truncatedObjects() const noexcept;
    /**
     * @brief The level pixels the operations of the last run cleared as unreachable
     * (Pipeline::droppedPixelCount()); 0 before run() and after a failed run.
     *
     * Pixels of the stage's analysis level inside the stage's restriction,
     * each counted once, so unlike truncatedObjects() the figure does not
     * depend on the tile size. 0 means nothing was dropped.
     * @return The count; each run reports its own, not a sum.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-3, UR-SEG-8
     */
    int64_t droppedPixels() const noexcept;
    /**
     * @brief The raw objects the last run's refinement removed
     * (Pipeline::removedObjectCount()); 0 before run() and after a failed run.
     *
     * Selected objects a `segment.refine_objects` action removed, each
     * counted once by the tile holding its first pixel inside the stage's
     * restriction, so the figure does not depend on the tile size.
     * @return The count; each run reports its own, not a sum.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-3, UR-SEG-11
     */
    int64_t removedObjects() const noexcept;
    /**
     * @brief The selected objects the last run's refinement left whole
     * (Pipeline::keptWholeObjectCount()): their pieces absorbed into one or
     * their split failed the neck test; 0 before run() and after a failed run.
     * @return The count; each run reports its own, not a sum.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-3, UR-SEG-11
     */
    int64_t keptWholeObjects() const noexcept;
    /**
     * @brief The raw objects the last run's refinement found oversize
     * (Pipeline::oversizeObjectCount()), kept or left out as the stage's
     * operation says; 0 before run() and after a failed run.
     * @return The count; each run reports its own, not a sum.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-3, UR-SEG-11
     */
    int64_t oversizeObjects() const noexcept;
    /**
     * @brief The raw objects that disappeared into groups the last run's
     * refinement merged (Pipeline::mergedObjectCount()); 0 before run() and
     * after a failed run.
     * @return The count; each run reports its own, not a sum.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-3, UR-SEG-18
     */
    int64_t mergedObjects() const noexcept;
    /**
     * @brief The objects the last run imported from the stage's file
     * (ImportResult::objectsImported(), or the regions of a label mask); 0 before run(),
     * after a failed run and for a stage with a pipeline or an object rule. objectsWritten()
     * counts them too.
     * @return The count; each run reports its own, not a sum.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-RES-20
     */
    int64_t objectsImported() const noexcept;
    /**
     * @brief The labels the last run registered in the vocabulary
     * (ImportResult::labelsRegistered(), or those an object rule added): always 0 for an
     * import under ImportPolicy::Strict, and 0 before run(), after a failed run and for a
     * stage with a pipeline.
     *
     * A label an earlier run registered is known to the next, so a re-run does not count
     * it again.
     * @return The count; each run reports its own, not a sum.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-RES-19, UR-RES-20, UR-STG-14
     */
    int64_t labelsRegistered() const noexcept;
    /**
     * @brief The features of the stage's file the last run skipped for their geometry
     * (ImportResult::featuresSkipped()), or for a label mask truncatedObjects(); 0 before
     * run(), after a failed run and for a stage with a pipeline or an object rule.
     * @return The count; each run reports its own, not a sum.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-RES-20
     */
    int64_t featuresSkipped() const noexcept;
    /**
     * @brief The selected objects the last run's rule annotated (ObjectRule::apply()
     * returned true); 0 before run(), after a failed run and for a stage with a pipeline or
     * an import.
     * @return The count; each run reports its own, not a sum.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14, UR-EXE-10
     */
    int64_t objectsAnnotated() const noexcept;
    /**
     * @brief The selected objects the last run's rule skipped (ObjectRule::apply() returned
     * false); 0 before run(), after a failed run and for a stage with a pipeline or an import.
     *
     * With objectsAnnotated() it adds up to the objects the selection matched.
     * @return The count; each run reports its own, not a sum.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-14, UR-EXE-10
     */
    int64_t objectsSkipped() const noexcept;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace slideio::processor
