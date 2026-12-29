// Requirements: UR-STG-1, UR-STG-9, UR-EXE-2, UR-STG-10, UR-STG-12, UR-STG-2, UR-STG-4, UR-EXE-1, UR-SEG-6, UR-STG-8, UR-CLS-2
#pragma once

/**
 * @file workspace.hpp
 * @brief Workspace and WorkspacePtr: the directory that binds one slide scene to a
 * store, a scratch area and a memory budget.
 */

#include <slideio/processor/config/configuration.hpp>
#include <slideio/processor/core/memory_budget.hpp>
#include <slideio/processor/pipeline/export.hpp>
#include <slideio/processor/reporting/scores.hpp>
#include <slideio/processor/storage/aggregate_query.hpp>
#include <slideio/processor/storage/layer_registry.hpp>
#include <slideio/processor/storage/store.hpp>
#include <slideio/processor/workspace/layer_lifecycle.hpp>
#include <slideio/processor/workspace/stage_registry.hpp>

#include <cstdint>
#include <memory>

namespace slideio {
class Scene;
} // namespace slideio

namespace slideio::processor {

class Workspace;
/** @brief Shared ownership of an open Workspace. */
using WorkspacePtr = std::shared_ptr<Workspace>;

namespace detail {
/** @brief Library-internal, not API: the workspace's run slot (run_slot.hpp). Takes it; false when taken. */
bool takeRunSlot(Workspace& workspace) noexcept;
/** @brief Library-internal, not API: releases the run slot takeRunSlot() took. */
void releaseRunSlot(Workspace& workspace) noexcept;
} // namespace detail

/**
 * @brief A directory holding one slide scene's analysis: its store, the binding to
 * the slide and scene, and a scratch area.
 *
 * The layout is fixed: the store is "<workspace>/workspace.store", with its sidecar
 * files and its "workspace.store-rasters" directory beside it, and scratch is
 * "<workspace>/scratch". Everything lives under the one path, so a complete analysis
 * copies or archives as one unit (UR-STG-9). The slide binding is the store's
 * Provenance: its slideId holds the slide path, made absolute and normalised, and its
 * sceneIndex the scene; open() reopens the slide from it. A workspace holds exactly
 * one slide.
 *
 * A writable workspace (create(), open()) holds the store's exclusive writer lock
 * until close(); a second writer, in this process or another, is refused.
 * openReadOnly() takes no lock and runs alongside a writer.
 *
 * After close(), path(), slidePath(), sceneIndex(), isReadOnly(), configuration(),
 * scratchConfiguration() and memoryBudget() still answer; scene() returns null; store()
 * and layers() return the closed store's objects, whose members throw IoError.
 *
 * The scene type is spelled `std::shared_ptr<slideio::Scene>` because SlideIO
 * defines `ScenePtr` as a preprocessor macro.
 * @par Thread-safety
 * ThreadSafe for accessors; single-writer for execution (Assumption 6).
 * @par Requirements
 * UR-STG-1, UR-STG-9, UR-EXE-2
 */
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS Workspace {
public:
    /**
     * @brief Creates a workspace binding a slide scene to a new store.
     *
     * The slide is opened and the scene checked before anything is made. Then the
     * directory is made, the store created in it with the slide path and scene index
     * as its provenance, and the scratch directory made. A failure removes what this
     * call made, and only that, which it tracks rather than infers: the store, its
     * sidecars, its raster directory and scratch when it created the store, and the
     * directory when it created the directory and nothing else is left in it. A create
     * racing on the same path therefore never removes the other's workspace.
     * @param workspacePath UTF-8 path of the workspace directory; copied. It must not
     * exist, or be an empty directory. Its parent must exist: only the workspace
     * directory itself is made.
     * @param slidePath UTF-8 path of the slide, opened with SlideIO's driver lookup. A
     * relative path is resolved against the current directory; the absolute,
     * lexically normalised form is what slidePath() returns and the store records.
     * @param sceneIndex The scene of the slide, from 0 below its scene count.
     * @param configuration The settings; copied.
     * @return The open, writable workspace.
     * @throws InvalidArgumentError When a path is null or empty, or sceneIndex is out of
     * range for the slide (the message names the slide by its path).
     * @throws IoError When workspacePath exists and is not an empty directory, or is
     * made by someone else while this call runs; when the slide does not open (the
     * message names the slide by its role and its path, then SlideIO's own text); when
     * the parent directory is missing or the directory, the store or the scratch
     * directory cannot be made (the message names the one that failed by its role and
     * its path); or when the store already exists because a racing create made it.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Thread-safety
     * ThreadSafe.
     * @par Requirements
     * UR-STG-1, UR-STG-9
     */
    static WorkspacePtr create(const char* workspacePath, const char* slidePath, int32_t sceneIndex,
                               const Configuration& configuration);

    /**
     * @brief As create(), with a level-0 pixel size override.
     *
     * The value is checked first: it must be finite and above 0, else InvalidArgumentError
     * names it and nothing is created. It is stored in the new store unless it equals the
     * slide's own value (then the slide's metadata stays in effect and nothing is stored).
     * A new workspace has no stage to mark stale. Every other argument, result and error is
     * that of the overload without it.
     * @param pixelSizeMicrons The level-0 pixel size in micrometres.
     * @throws InvalidArgumentError When pixelSizeMicrons is not finite or not above 0.
     * @par Thread-safety
     * ThreadSafe.
     * @par Requirements
     * UR-SEG-6, UR-STG-1
     */
    static WorkspacePtr create(const char* workspacePath, const char* slidePath, int32_t sceneIndex,
                               const Configuration& configuration, double pixelSizeMicrons);

    /**
     * @brief Creates a workspace over a scene the caller has already opened.
     *
     * Binds the given scene instead of opening the slide file again, so a caller that
     * holds the slide open (the Python bindings) shares it. Everything else is that of
     * the path overload: the same layout, provenance (the absolute, normalised
     * slidePath and sceneIndex), undo of a failed create and ownership rules, so the
     * workspace reopens with either open(). scene() returns the given object.
     *
     * Checked before anything is made: the scene is not null, sceneIndex is not
     * negative, and the scene's file path is the same file as slidePath
     * (std::filesystem::equivalent). A scene of another file is refused naming slidePath
     * (absolute and normalised); the other refusals are about no file and name none.
     *
     * @par What is trusted
     * sceneIndex: a slideio::Scene cannot say which scene of its slide it is, so the
     * caller's index is recorded as given and not confirmed, nor checked against the
     * slide's scene count.
     * @param workspacePath UTF-8 path of the workspace directory; as for the path overload.
     * @param scene The open scene; shared, never reset by the workspace. close() releases
     * only the workspace's reference: the slide stays open as long as the caller keeps it.
     * @param slidePath UTF-8 path of the slide the scene was opened from.
     * @param sceneIndex The scene's index in its slide, from 0.
     * @param configuration The settings; copied.
     * @return The open, writable workspace.
     * @throws InvalidArgumentError When a path is null or empty, the scene is null,
     * sceneIndex is negative, or the scene is not of the file at slidePath (also when
     * that file is missing).
     * @throws IoError As for the path overload, except that the slide is not opened.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Thread-safety
     * ThreadSafe.
     * @par Requirements
     * UR-STG-1, UR-STG-9
     */
    static WorkspacePtr create(const char* workspacePath, std::shared_ptr<slideio::Scene> scene,
                               const char* slidePath, int32_t sceneIndex, const Configuration& configuration);

    /**
     * @brief As create(), with a level-0 pixel size override.
     *
     * The value is checked first: it must be finite and above 0, else InvalidArgumentError
     * names it and nothing is created. It is stored in the new store unless it equals the
     * slide's own value (then the slide's metadata stays in effect and nothing is stored).
     * A new workspace has no stage to mark stale. Every other argument, result and error is
     * that of the overload without it.
     * @param pixelSizeMicrons The level-0 pixel size in micrometres.
     * @throws InvalidArgumentError When pixelSizeMicrons is not finite or not above 0.
     * @par Thread-safety
     * ThreadSafe.
     * @par Requirements
     * UR-SEG-6, UR-STG-1
     */
    static WorkspacePtr create(const char* workspacePath, std::shared_ptr<slideio::Scene> scene,
                               const char* slidePath, int32_t sceneIndex, const Configuration& configuration,
                               double pixelSizeMicrons);

    /**
     * @brief Opens an existing workspace for writing, in this or any later process.
     *
     * Takes the store's writer lock, reopens the slide from the provenance, then
     * clears the scratch directory and deletes the raster files no raster refers to
     * (RasterRegistry::removeUnreferencedFiles()), logging the bytes reclaimed at
     * LogLevel::Info. Both reclaim what a process that died mid-stage left behind.
     * @param workspacePath UTF-8 path of the workspace directory; copied.
     * @param configuration The settings; copied.
     * @return The open, writable workspace.
     * @throws InvalidArgumentError When workspacePath is null or empty.
     * @throws IoError When the path holds no workspace store (the message names the
     * workspace directory), when another handle holds the writer lock, when the slide no
     * longer opens or no longer has the scene (the message names the slide by its role
     * and its path), or when the scratch directory cannot be cleared (naming it).
     * @throws StoreFormatError When the store has another format version.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Thread-safety
     * ThreadSafe.
     * @par Requirements
     * UR-STG-1, UR-STG-9
     */
    static WorkspacePtr open(const char* workspacePath, const Configuration& configuration);

    /**
     * @brief As open(), with a level-0 pixel size override.
     *
     * The value is checked first: it must be finite and above 0, else InvalidArgumentError
     * names it, before the store is opened for writing. Compared with the stored override,
     * or, when none is stored, with the slide's own value: equal, nothing changes; different,
     * it is stored and every declared stage (complete or not) is marked stale, in one store
     * transaction. The overload without a value keeps the stored override and marks nothing.
     * Every other argument, result and error is that of the overload without it.
     * @param pixelSizeMicrons The level-0 pixel size in micrometres.
     * @throws InvalidArgumentError When pixelSizeMicrons is not finite or not above 0.
     * @par Thread-safety
     * ThreadSafe.
     * @par Requirements
     * UR-SEG-6, UR-STG-8
     */
    static WorkspacePtr open(const char* workspacePath, const Configuration& configuration,
                             double pixelSizeMicrons);

    /**
     * @brief Opens an existing workspace for writing over a scene the caller has
     * already opened.
     *
     * As the path overload, including the scratch clear and the raster-file sweep, but
     * the slide file is not opened: the given scene is bound. The scene's file path must
     * be the same file (std::filesystem::equivalent) as the slide path the workspace
     * recorded, and sceneIndex must equal the recorded scene index. The check is made through
     * a read-only open of the store before any writable one, so a refusal changes nothing:
     * no store byte (a version 1 store is not
     * migrated), no lock file, no scratch or raster file. The one exception is SQLite's
     * -wal and -shm sidecars, which a read-only open may create. A scene of another file
     * is refused naming the recorded slide by its path; an index refusal names no file.
     *
     * @par What is trusted
     * Only the sceneIndex match is checked, never that the scene truly is that scene of
     * its slide, which a slideio::Scene cannot confirm.
     * @param workspacePath UTF-8 path of the workspace directory; copied.
     * @param scene The open scene; shared. close() releases only the workspace's reference.
     * @param sceneIndex The scene's index in its slide; must be the recorded one.
     * @param configuration The settings; copied.
     * @return The open, writable workspace.
     * @throws InvalidArgumentError When workspacePath is null or empty, the scene is null,
     * sceneIndex is negative, the scene is not of the recorded slide, or sceneIndex
     * differs from the recorded one.
     * @throws IoError When the path holds no workspace store, when another handle holds
     * the writer lock, or when the scratch directory cannot be cleared.
     * @throws StoreFormatError When the store has another format version.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Thread-safety
     * ThreadSafe.
     * @par Requirements
     * UR-STG-1, UR-STG-9
     */
    static WorkspacePtr open(const char* workspacePath, std::shared_ptr<slideio::Scene> scene, int32_t sceneIndex,
                             const Configuration& configuration);

    /**
     * @brief As open(), with a level-0 pixel size override.
     *
     * The value is checked first: it must be finite and above 0, else InvalidArgumentError
     * names it, before the store is opened for writing. Compared with the stored override,
     * or, when none is stored, with the slide's own value: equal, nothing changes; different,
     * it is stored and every declared stage (complete or not) is marked stale, in one store
     * transaction. The overload without a value keeps the stored override and marks nothing.
     * Every other argument, result and error is that of the overload without it.
     * @param pixelSizeMicrons The level-0 pixel size in micrometres.
     * @throws InvalidArgumentError When pixelSizeMicrons is not finite or not above 0.
     * @par Thread-safety
     * ThreadSafe.
     * @par Requirements
     * UR-SEG-6, UR-STG-8
     */
    static WorkspacePtr open(const char* workspacePath, std::shared_ptr<slideio::Scene> scene, int32_t sceneIndex,
                             const Configuration& configuration, double pixelSizeMicrons);

    /**
     * @brief Opens an existing workspace without a writer lock.
     *
     * Stage state and objects are readable, nothing may be run or written. Safe
     * alongside another process's writer; the scratch directory and the raster files
     * are left alone, since that writer may own them.
     * @param workspacePath UTF-8 path of the workspace directory; copied.
     * @param configuration The settings; copied.
     * @return The open, read-only workspace.
     * @throws InvalidArgumentError When workspacePath is null or empty.
     * @throws IoError When the path holds no workspace store (the message names the
     * workspace directory), or when the slide no longer opens or no longer has the scene
     * (the message names the slide by its role and its path).
     * @throws StoreFormatError When the store has another format version.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Thread-safety
     * ThreadSafe.
     * @par Requirements
     * UR-STG-1, UR-OBS-1
     */
    static WorkspacePtr openReadOnly(const char* workspacePath, const Configuration& configuration);

    /** @brief Calls close(); an error is logged at LogLevel::Error and swallowed. */
    ~Workspace();
    Workspace(const Workspace&) = delete;             ///< Not copyable.
    Workspace& operator=(const Workspace&) = delete;  ///< Not copyable.

    /**
     * @brief Returns the workspace directory's path.
     * @return A null-terminated UTF-8 string as given to create() or open(), never
     * null, valid while this object lives. Answers after close().
     * @throws Nothing.
     * @par Thread-safety
     * ThreadSafe.
     * @par Requirements
     * UR-STG-9
     */
    const char* path() const noexcept;
    /**
     * @brief Returns the bound slide's path.
     * @return A null-terminated UTF-8 string, the absolute path stored in the
     * provenance, never null,
     * valid while this object lives. Answers after close().
     * @throws Nothing.
     * @par Thread-safety
     * ThreadSafe.
     * @par Requirements
     * UR-STG-1
     */
    const char* slidePath() const noexcept;
    /**
     * @brief Returns the bound scene's index in the slide.
     * @return The index. Answers after close().
     * @throws Nothing.
     * @par Thread-safety
     * ThreadSafe.
     * @par Requirements
     * UR-STG-1
     */
    int32_t sceneIndex() const noexcept;
    /**
     * @brief Tells whether the workspace was opened with openReadOnly().
     * @return True for openReadOnly(), false for create() and open(). Answers after
     * close().
     * @throws Nothing.
     * @par Thread-safety
     * ThreadSafe.
     * @par Requirements
     * UR-OBS-1
     */
    bool isReadOnly() const noexcept;

    /**
     * @brief Returns the level-0 pixel size in effect, in micrometres.
     *
     * The override when one is stored (see pixelSizeOverridden()), else the slide's own
     * value: the scene's resolution as pixelSizeMicronsFromResolution() reads it, 0 when
     * the scene is uncalibrated or anisotropic. A stored value that is not a finite number
     * above 0 counts as no override. An openReadOnly() workspace reports the
     * override stored when it opened. Answers after close(), with the last value.
     *
     * The value is as of the open, or of this object's own last change: a change made
     * through another Workspace object or process is not seen here, even by a read-only
     * workspace. Exports (writeExport) read the stored value when they run instead.
     * @return Micrometres per pixel; 0 when no value is known.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadSafe.
     * @par Requirements
     * UR-SEG-6
     */
    double pixelSizeMicrons() const noexcept;
    /**
     * @brief Summarises the objects a query selects, as aggregate() does on store(), with the
     * workspace's pixel size.
     *
     * When the query sets no pixel size and pixelSizeMicrons() is finite and above 0, a copy of
     * the query gets that value; a query that sets its own keeps it. The caller's query is not
     * changed.
     * @param query What to summarise.
     * @param token Cancels the call.
     * @return The groups.
     * @throws InvalidArgumentError When the query is refused, by validate() or against the store.
     * @throws CancelledError When the token is cancelled; nothing partial is returned.
     * @throws IoError When the workspace is closed or the store cannot be read.
     * @throws InternalError When a stored geometry is corrupt.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Thread-safety
     * ThreadSafe.
     * @par Requirements
     * UR-RES-22
     */
    AggregateResult aggregate(const AggregateQuery& query,
                              const CancellationToken& token = CancellationToken());
    /**
     * @brief Scores the cells a query selects, as scoreSummary() does on store(), after checking
     * that the classifier asserts what is to be scored.
     *
     * When the stage `classes` runs the rule object.threshold_classes, classMeasurement must be
     * "class" and bins the number of its cut-offs plus one, as object.score requires. What a
     * stage without an object rule, or with another one, asserts is not known and not checked.
     * The check reads the stage's declaration, not its status: a classifier that has not
     * completed is treated as scoreSummary() treats it.
     * @param cells The selection of cells.
     * @param classes The stage whose assertions of classMeasurement are read.
     * @param bins The number of bins, 2 or 4.
     * @param positiveFrom The lowest positive bin, at least 1 and below bins.
     * @param classMeasurement The measurement holding a cell's bin; not empty.
     * @param token Cancels the call.
     * @return The summary.
     * @throws InvalidArgumentError When classes is not a declared stage, when bins or
     * classMeasurement does not fit the classifier, or when scoreSummary() refuses an argument.
     * @throws CancelledError When the token is cancelled.
     * @throws IoError When the workspace is closed or the store cannot be read.
     * @throws std::bad_alloc When memory is exhausted.
     * @par Thread-safety
     * ThreadSafe, except beside a StageRegistry::declare() that changes the declaration of
     * `classes`.
     * @par Requirements
     * UR-CLS-2
     */
    ScoreSummary scoreSummary(const ObjectQuery& cells, StageId classes, int32_t bins, int32_t positiveFrom,
                              const char* classMeasurement = "class",
                              const CancellationToken& token = CancellationToken());
    /**
     * @brief Tells whether pixelSizeMicrons() comes from a stored override.
     * @return True when an override was stored as of the open or this object's own last change
     * (see pixelSizeMicrons()), false when the slide's own value is used.
     * Answers after close().
     * @throws Nothing.
     * @par Thread-safety
     * ThreadSafe.
     * @par Requirements
     * UR-SEG-6
     */
    bool pixelSizeOverridden() const noexcept;
    /**
     * @brief Removes the stored pixel size override, so the slide's own value is used again.
     *
     * Deletes the override and marks every declared stage stale (complete or not), in one
     * store transaction. Does nothing when no override is stored. A stored row that is not a
     * usable override (not a finite number above 0, or not a REAL: a store edited by hand) was
     * never in effect, so it is deleted without marking any stage stale, which also stops the
     * warning a writable open logs for it.
     *
     * Until the stale stages re-run, an export of one (writeExport) carries the slide's own
     * pixel size in its TIFF tag beside the micrometre values the previous run computed with
     * the override; SlideRun re-runs stale stages before it exports.
     * @throws IoError When the workspace is read-only or closed, or when SQLite fails.
     * @throws InvalidArgumentError When a stage is running in this workspace (the message
     * is "Workspace::clearPixelSize: a stage is running in this workspace"), or, when an
     * override is in effect, when the calling thread holds a StageStateWriter::Batch on this
     * workspace's store (the clear runs in a batch of its own, and a store allows one per
     * thread); nothing is changed. Deleting an unusable row takes no batch of its own, so in
     * a caller's batch it joins that batch.
     * @par Thread-safety
     * ThreadSafe.
     * @par Requirements
     * UR-SEG-6, UR-STG-8
     */
    void clearPixelSize();

    /**
     * @brief Returns the workspace's store.
     * @return The store, never null. After close() it is the closed store.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadSafe.
     * @par Requirements
     * UR-STG-1
     */
    StorePtr store() noexcept;
    /**
     * @brief Returns the bound scene.
     *
     * The workspace keeps the slide open as long as the scene. close() releases the
     * slide, so a scene obtained here must not be used after close(), even though the
     * shared pointer keeps the object alive: drop it before closing.
     * @return The scene; null after close().
     * @throws Nothing.
     * @par Thread-safety
     * ThreadSafe.
     * @par Requirements
     * UR-STG-1
     */
    std::shared_ptr<slideio::Scene> scene() noexcept;
    /**
     * @brief Returns the configuration the workspace was opened with.
     * @return The configuration, valid while this object lives.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadSafe.
     * @par Requirements
     * UR-EXE-2
     */
    const Configuration& configuration() const noexcept;
    /**
     * @brief Returns configuration() with its scratch directory pointed at
     * "<workspace>/scratch".
     *
     * What a stage run hands to Pipeline, so seam spill files live inside the
     * workspace rather than beside it (UR-STG-9). Every other setting equals
     * configuration()'s.
     * @return The configuration, valid while this object lives.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadSafe.
     * @par Requirements
     * UR-STG-9
     */
    const Configuration& scratchConfiguration() const noexcept;
    /**
     * @brief Returns the workspace's one memory budget.
     *
     * Made once, with configuration().memoryCeilingBytes() as its ceiling, and handed
     * to every pipeline the workspace runs, so UR-EXE-2's ceiling spans them together.
     * The storage module takes no budget.
     * @return The same budget on every call, never null.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadSafe; the budget is ThreadSafe.
     * @par Requirements
     * UR-EXE-2
     */
    MemoryBudgetPtr memoryBudget() noexcept;

    /**
     * @brief Returns the store's layer registry.
     * @return store()->layers(), valid while this object lives.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadSafe.
     * @par Requirements
     * UR-STG-1
     */
    LayerRegistry& layers() noexcept;

    /**
     * @brief Returns the layer lifecycle, which declares and drops layers.
     * @return The lifecycle, owned by this workspace and valid while it lives.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadSafe.
     * @par Requirements
     * UR-STG-10, UR-STG-12
     */
    LayerLifecycle& layerLifecycle() noexcept;

    /**
     * @brief Returns the stage registry, which declares stages and derives their
     * dependencies.
     * @return The registry, owned by this workspace and valid while it lives.
     * @throws Nothing.
     * @par Thread-safety
     * ThreadSafe.
     * @par Requirements
     * UR-STG-2, UR-STG-4
     */
    StageRegistry& stages() noexcept;

    /**
     * @brief Closes the store, releasing the writer lock, and releases the slide.
     *
     * A second call does nothing. A scene obtained from scene() must not be used
     * afterwards: the slide that owns it is released.
     * @throws IoError When closing the store fails; the workspace is closed even so.
     * @par Thread-safety
     * ThreadSafe.
     * @par Requirements
     * UR-STG-1
     */
    void close();

private:
    // Library-internal: the run slot (run_slot.hpp) reaches its flag through these.
    friend bool detail::takeRunSlot(Workspace& workspace) noexcept;
    friend void detail::releaseRunSlot(Workspace& workspace) noexcept;
    // The bodies of the create() and open() overloads; a null pixelSizeMicrons is no override
    // (the public headers carry no std::optional).
    static WorkspacePtr createWith(const char* workspacePath, const char* slidePath, int32_t sceneIndex,
                                   const Configuration& configuration, const double* pixelSizeMicrons);
    static WorkspacePtr createWith(const char* workspacePath, std::shared_ptr<slideio::Scene> scene,
                                   const char* slidePath, int32_t sceneIndex, const Configuration& configuration,
                                   const double* pixelSizeMicrons);
    static WorkspacePtr openWith(const char* workspacePath, const Configuration& configuration,
                                 const double* pixelSizeMicrons);
    static WorkspacePtr openWith(const char* workspacePath, std::shared_ptr<slideio::Scene> scene,
                                 int32_t sceneIndex, const Configuration& configuration,
                                 const double* pixelSizeMicrons);
    class Impl;
    explicit Workspace(std::unique_ptr<Impl> impl) noexcept;
    std::unique_ptr<Impl> impl_;
};

} // namespace slideio::processor
