// Requirements: UR-API-2, UR-STG-1, UR-STG-4, UR-EXE-4, UR-QA-3, UR-RES-7, UR-RES-8, UR-RES-9, UR-RES-11, UR-SEG-6, UR-STG-8, UR-STG-13
#pragma once

/**
 * @file slide_run.hpp
 * @brief SlideRun: runs a pipeline file against one slide scene and writes its exports.
 */

#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/control.hpp>
#include <slideio/processor/pipeline/export.hpp>
#include <slideio/processor/run/pipeline_file.hpp>
#include <slideio/processor/run/slide_run_result.hpp>

#include <cstdint>
#include <memory>

namespace slideio::processor {

/**
 * @brief Runs one pipeline file against one slide scene: the single-slide entry point
 * that a command-line tool, the Python bindings and later batch processing wrap.
 *
 * The pipeline file names no slide: the slide, the scene, the workspace directory and the
 * export directory are the run's arguments. run() works in five steps, in order:
 * 1. **Validate operations and object rules.** Every operation of every stage, in file
 *    order, and then every object rule must be registered in the OperationCatalog; the
 *    first that is not is refused, naming it. Then each operation is built with
 *    OperationCatalog::create() and each rule with OperationCatalog::createRule() from
 *    its parameters, whose errors propagate (UR-STG-14). Then each object stage's
 *    written raster is checked against its rule: a stage that writes a raster its rule
 *    does not, a rule that writes one its stage does not declare with writesRaster, and
 *    a declared plane type or plane count other than the rule's are each an
 *    InvalidArgumentError naming the stage, the rule and, when the stage declares one,
 *    the raster. Nothing has been created or written yet. Validation precedes
 *    declaration so that a stage's record lists its nondeterministic operations. Then
 *    each importPath() must name an import stage of the file.
 * 2. **Open or create the workspace.** A workspace directory holding a store
 *    ("<workspace>/workspace.store", Workspace's layout) is first checked: when the slide
 *    given does not exist, the run fails with IoError ("the slide cannot be found",
 *    followed by the slide's path).
 *    Then the store alone is opened read-only to read its binding, opening no slide:
 *    when its recorded slide is not the same existing file as the slide given
 *    (std::filesystem::equivalent; a recorded slide that has moved or been deleted
 *    matches nothing) or its scene index differs, the run is refused. A
 *    refused run leaves the store's contents, its stage records and every file other
 *    than SQLite's "-wal" and "-shm" sidecars unchanged, and creates no other file or
 *    directory: the read-only open may create or touch those sidecars, as any reader's
 *    open does, but takes no writer lock, clears no scratch and migrates nothing.
 *    Otherwise it is opened for writing (Workspace::open). Any other path is created
 *    (Workspace::create).
 * 3. **Declare.** Each layer of the file is declared unless the workspace has one of
 *    that name, which is reused when it has the same kind and parent and refused
 *    otherwise; each raster likewise, compared by plane type and plane count. Then every
 *    stage is declared from its record, an import stage with its importPath() when the
 *    run has one. An identical declaration changes nothing; a
 *    changed one makes the stage and its dependents stale (StageRegistry::declare()).
 *    Every stage is declared before any runs, and a label a stage selects by is resolved
 *    here. So on a new workspace an object stage cannot select by a label, other than a
 *    standard one, that a stage of the same file registers: the declaration is refused with
 *    InvalidArgumentError. Select by the measurement the classifying stage asserts instead,
 *    such as `class`, with ObjectQuery::measurementAtLeast() and measurementAtMost(), and
 *    name that stage with StageDefinition::dependsOn().
 * 4. **Run stages.** Repeatedly, the first stage in file order that is not Complete, or
 *    is stale, and is runnable, runs with a StageRunner. When stages still need to run
 *    but none is runnable, the first of them is refused with its RunBlocker. Workspace
 *    stages the file does not name are left alone.
 * 5. **Write exports.** The export directory is made when missing. Each export is written
 *    to "<file>.partial" in it and renamed onto "<file>" only when complete, by its writer:
 *    CSV with CsvWriter, GeoJSON with GeoJsonExporter, a label mask with rasteriseLabels()
 *    over the scene's whole level-0 rect and MaskWriter, and a raster with
 *    RasterTiffWriter over RasterRegistry::sourceFor(), for the whole scene, at the
 *    scale of the level it was written at. A raster coarser than its level, such as the grid
 *    of `object.density`, is written at its own scale (RasterRegistry::writtenScale()), one
 *    sample per cell. The mask and raster carry the workspace's pixel
 *    size (the override of pixelSizeMicrons(), else the slide's own) when it has one, for
 *    the raster times the scale it is written at. The
 *    CSV and GeoJSON provenance carries slideId(), empty by default, in place of the slide
 *    path; the mask and raster carry no identifier.
 *
 * The progress observer and cancellation token are forwarded to every StageRunner and
 * export writer, and the token is also checked before each export. A cancelled run throws
 * CancelledError and leaves no partial file; an export file a previous run completed is
 * left as it was. The workspace is closed when run() returns or throws.
 *
 * Messages name stages, layers, rasters, operations and export kinds of the file, and may
 * carry the paths and argument values a refusal concerns (project decision 2026-11-23: the
 * software runs in a secure environment), as the pixelSizeMicrons() refusal names its value.
 * @par Thread-safety
 * ThreadConfined. One run at a time per workspace: the store's writer lock refuses a second.
 * @par Requirements
 * UR-API-2, UR-STG-1, UR-STG-4, UR-EXE-4, UR-QA-3, UR-RES-7, UR-RES-8, UR-RES-9,
 * UR-STG-13
 */
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS SlideRun {
public:
    /**
     * @brief Binds a run to its file and arguments. Opens and writes nothing.
     * @param file The pipeline file; copied.
     * @param slidePath UTF-8 path of the slide; copied.
     * @param sceneIndex The scene of the slide; not negative.
     * @param workspacePath UTF-8 path of the workspace directory; copied.
     * @param exportDirectory UTF-8 path of the directory the exports go to; copied.
     * @param configuration The settings for the workspace; copied.
     * @throws InvalidArgumentError When a path is null or empty, or sceneIndex is negative.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * Safe to call concurrently.
     * @par Requirements
     * UR-API-2
     */
    SlideRun(const PipelineFile& file, const char* slidePath, int32_t sceneIndex, const char* workspacePath,
             const char* exportDirectory, const Configuration& configuration);
    /**
     * @brief Releases the run.
     * @throws Nothing.
     */
    ~SlideRun();
    SlideRun(const SlideRun&) = delete;             ///< Not copyable.
    SlideRun& operator=(const SlideRun&) = delete;  ///< Not copyable.

    /**
     * @brief Sets the observer of the stages' and exports' progress. Borrowed, may be
     * null, must outlive run(). It is called from the stages' worker threads.
     * @param observer The observer, or null for none.
     * @return This run, for chaining.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-EXE-4
     */
    SlideRun& progress(ProgressObserver* observer) noexcept;
    /**
     * @brief Sets the token that cancels the run. The token is copied and shares its flag
     * with the original.
     * @param token The token.
     * @return This run, for chaining.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-EXE-4
     */
    SlideRun& cancellation(const CancellationToken& token) noexcept;
    /**
     * @brief Sets the slide id the CSV and GeoJSON exports carry in their provenance, in
     * place of the slide path the workspace records (CsvWriter::slideId(),
     * GeoJsonExporter::slideId()). Default "" (empty): no export carries the slide's path
     * or name, which can hold patient identifiers. The label-mask and raster TIFF exports
     * carry no identifier at all.
     * @param id UTF-8 identifier of the caller's choosing, copied; null reads as "".
     * @return This run, for chaining.
     * @throws std::bad_alloc When allocation fails; the run is unchanged.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-RES-11
     */
    SlideRun& slideId(const char* id);

    /**
     * @brief Sets the level-0 pixel size, in micrometres, the stages measure with and the
     * label-mask and raster TIFF exports are tagged with, in place of the slide's own. It is
     * passed to Workspace::create() or Workspace::open(), so it is stored in the workspace
     * and a change from the stored value makes every stage stale (see Workspace). Without
     * this call or useSlidePixelSize() the workspace keeps what it has. The last of the
     * two calls wins.
     * @param micrometres The pixel size; finite and above 0.
     * @return This run, for chaining.
     * @throws InvalidArgumentError When micrometres is not finite or not above 0 (the message
     * names it); the run is unchanged.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-SEG-6, UR-STG-1, UR-STG-8
     */
    SlideRun& pixelSizeMicrons(double micrometres);
    /**
     * @brief Makes the run use the slide's own pixel size: after the workspace is opened or
     * created, its stored override is cleared (Workspace::clearPixelSize()), which makes
     * every stage stale when one was stored. The last of this and pixelSizeMicrons() wins.
     * @return This run, for chaining.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-SEG-6, UR-STG-1, UR-STG-8
     */
    SlideRun& useSlidePixelSize() noexcept;
    /**
     * @brief Replaces, for this run, the path an import stage of the pipeline file imports
     * from, so that one file serves many slides. The kind, policy and label values stay the
     * file's. The path is part of the stage's declaration: another path than the workspace
     * has makes the stage and its dependents stale, as does a later run without this call.
     * A call for the same stage replaces the earlier path. The stage is checked by run(), and
     * the file is opened only when the stage runs.
     * @param stage UTF-8 name of an import stage of the pipeline file; copied.
     * @param path UTF-8 path of the file to import; copied as given.
     * @return This run, for chaining.
     * @throws InvalidArgumentError When either is null or empty; the run is unchanged.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-13
     */
    SlideRun& importPath(const char* stage, const char* path);

    /**
     * @brief Runs the file against the slide: validates, opens or creates the workspace,
     * declares, runs what is not current and writes the exports (see the class).
     * @return Per stage, whether it ran and what it wrote; per export, its file and size.
     * @throws InvalidArgumentError When an operation or an object rule is not registered
     * (the message names it and its stage) or its factory refuses its parameters, or an object
     * stage's written raster disagrees with its rule (the message names the stage and the
     * rule), before anything is created (UR-STG-14 for rules);
     * when the workspace belongs to another slide or scene (the message names the workspace
     * directory and the slide and scene given to the run), leaving the workspace as
     * the class describes (only SQLite's sidecars may change); when a layer or raster of the
     * workspace differs from the file's (the message names it); when a stage record does
     * not declare (as StageRegistry::declare()); or when an export names a layer or raster
     * the workspace does not hold, or a raster no stage has written.
     * @throws StageError When importPath() names a stage the file does not have or one that
     * imports no file (the message names the stage), before anything is created or declared;
     * when an import stage's file is missing, cannot be read or parsed, or names a label
     * that a Strict stage does not accept (naming the stage and the path), which refuses the
     * stage's run and leaves its status as it was; when stages still need to run but none can
     * (the message names the first and why); or as StageRunner::run().
     * @throws CancelledError When the token is cancelled; no partial file is left. A
     * cancellation seen before a stage's run starts leaves that stage as it was.
     * @throws IoError When the workspace exists and the slide given does not ("the slide
     * cannot be found", naming the slide's path); as Workspace::create() and
     * Workspace::open(); when the export directory cannot be made (naming it); or as the
     * export writers.
     * @throws StoreFormatError When the workspace's store has another format version.
     * @throws ProcessorError Any other error of a writer, propagated.
     * @throws std::bad_alloc When allocation fails.
     * @par Thread-safety
     * ThreadConfined.
     * @par Requirements
     * UR-STG-1, UR-STG-4, UR-EXE-4, UR-QA-3, UR-RES-7, UR-RES-8, UR-RES-9,
     * UR-STG-13, UR-STG-14
     */
    SlideRunResult run();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace slideio::processor
