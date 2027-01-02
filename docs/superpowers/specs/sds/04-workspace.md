# SDS 04 — `workspace`

**Module:** `workspace` · **Library:** `slideio-processor-engine` · **Depends on:** `core`, `config`, `pipeline`, `storage`, `masks` (the raster source of a label-mask import, 4.4), `reporting` (the scores of `07-reporting.md` 7.7a)

Stage semantics: declaration, execution, re-run, staleness, layer lifecycle.
Holds no schema of its own — everything durable goes through `storage`.

Conventions in [00-conventions.md](00-conventions.md).

---

## 4.1 Workspace — `workspace/workspace.hpp`

```cpp
class Workspace;
using WorkspacePtr = std::shared_ptr<Workspace>;

class Workspace {
public:
    /// Creates a workspace binding a slide scene to a new store.
    static WorkspacePtr create(const char* workspacePath,
                               const char* slidePath,
                               int32_t sceneIndex,
                               const Configuration&);

    /// Creates a workspace over a scene the caller already opened; the slide
    /// file is not opened again. `scene` must belong to `slidePath`.
    static WorkspacePtr create(const char* workspacePath,
                               std::shared_ptr<slideio::Scene> scene,
                               const char* slidePath,
                               int32_t sceneIndex,
                               const Configuration&);

    /// Opens an existing workspace, in this or any later process.
    static WorkspacePtr open(const char* workspacePath, const Configuration&);

    /// Opens over a scene the caller already opened; `scene` must belong to the
    /// recorded slide and `sceneIndex` equal the recorded one.
    static WorkspacePtr open(const char* workspacePath,
                             std::shared_ptr<slideio::Scene> scene,
                             int32_t sceneIndex,
                             const Configuration&);

    /// Each writable create/open above has a sibling overload with a trailing
    /// `double pixelSizeMicrons`, the level-0 pixel size override (no public
    /// `std::optional`, SDS 00 C-2; "The pixel size override" below):
    static WorkspacePtr create(const char* workspacePath, const char* slidePath,
                               int32_t sceneIndex, const Configuration&,
                               double pixelSizeMicrons);
    static WorkspacePtr create(const char* workspacePath,
                               std::shared_ptr<slideio::Scene> scene,
                               const char* slidePath, int32_t sceneIndex,
                               const Configuration&, double pixelSizeMicrons);
    static WorkspacePtr open(const char* workspacePath, const Configuration&,
                             double pixelSizeMicrons);
    static WorkspacePtr open(const char* workspacePath,
                             std::shared_ptr<slideio::Scene> scene,
                             int32_t sceneIndex, const Configuration&,
                             double pixelSizeMicrons);

    /// Opens without a writer lock: stage state and objects are readable,
    /// nothing may be run. Safe alongside another process's writer.
    static WorkspacePtr openReadOnly(const char* workspacePath,
                                     const Configuration&);
    ~Workspace();

    const char* path() const noexcept;
    const char* slidePath() const noexcept;
    int32_t     sceneIndex() const noexcept;
    bool        isReadOnly() const noexcept;

    double      pixelSizeMicrons() const noexcept;     // in effect; 0 when unknown
    bool        pixelSizeOverridden() const noexcept;  // true: a stored override
    void        clearPixelSize();                      // back to the slide's value
    AggregateResult aggregate(const AggregateQuery&,   // with that pixel size (below)
                              const CancellationToken& token = CancellationToken());
    ScoreSummary scoreSummary(const ObjectQuery& cells, StageId classes, int32_t bins,
                              int32_t positiveFrom,    // checks the classifier (below)
                              const char* classMeasurement = "class",
                              const CancellationToken& token = CancellationToken());

    StorePtr          store() noexcept;
    std::shared_ptr<slideio::Scene> scene() noexcept;  // SlideIO's ScenePtr is a macro
    const Configuration& configuration() const noexcept;

    /// `configuration()` with `scratchDirectory` pointed at a subdirectory of
    /// this workspace. What `StageRunner` hands to `Pipeline`, so seam spill
    /// files live inside the artifact rather than beside it (UR-STG-9).
    const Configuration& scratchConfiguration() const noexcept;
    MemoryBudgetPtr   memoryBudget() noexcept;

    LayerRegistry&   layers() noexcept;
    StageRegistry&   stages() noexcept;
    LayerLifecycle&  layerLifecycle() noexcept;

    void close();
};
```

**Thread-safety:** ThreadSafe for accessors; single-writer for execution
(Assumption 6). **Requirements:** UR-STG-1, UR-STG-9, UR-EXE-2, UR-SEG-6, UR-STG-8, UR-CLS-2.

A workspace is a directory whose location is a single path, so a complete
analysis copies or archives as one unit (UR-STG-9). It holds the store, the
recorded state of every stage, and the binding to the slide and scene.

**Directory layout.** The store is `<workspace>/workspace.store`; its sidecars
(`-wal`, `-shm`, `-writer.lock`) and its raster directory
`workspace.store-rasters/` sit beside it, so inside the workspace. Scratch is
`<workspace>/scratch/`. `create` makes the directory, and only it: the parent
must exist, and a missing parent is an `IoError` naming the workspace directory by its role and its path, with nothing
made. It throws `IoError` when the path exists and is not an empty directory; it
opens the slide and checks the scene index (`InvalidArgumentError` when out of
range) before making anything. A `create` that fails later removes what it made,
and only that, tracked rather than inferred: the store, its sidecars, its raster
directory and scratch when it created the store, and the directory when it
created the directory and nothing else is left in it. So a retry can succeed, and
a `create` racing another on the same path — which fails, finding the directory
or the store already made — never removes the winner's workspace.

**Slide binding.** The binding is the store's `Provenance`: `slideId` holds the
slide path (UTF-8) and `sceneIndex` the scene. The path is stored absolute and
lexically normalised (`std::filesystem::absolute(u8path(slidePath)).lexically_normal()`),
so a relative path given to `create` still reopens from any later working
directory; `slidePath()` returns the stored form. `open` and
`openReadOnly` reopen the slide from it with `slideio::openSlide(path, "")`; a
slide that no longer opens, or no longer has the scene, is an `IoError` naming
the path. The workspace keeps the slide object alive as long as its scene, and
`close` releases both, so a scene obtained from `scene()` must not be used after
`close`.

**A workspace over a scene the caller already opened (decision 6).** The Python
package opens slides with `slideio` itself and hands the open `slideio::Scene`
over, so two overloads bind that scene instead of opening the slide file again:
`create(workspacePath, scene, slidePath, sceneIndex, configuration)` and
`open(workspacePath, scene, sceneIndex, configuration)`. `scene()` returns the
object given, the workspace keeps no `Slide` (the scene keeps what it needs of
its slide alive), and `close` releases only the workspace's reference. Provenance,
the store, the scratch clear, the raster sweep and the undo of a failed `create`
are those of the path overloads, because they share their steps rather than copy
them, so a workspace created either way reopens either way. The checks run
before anything is created or written, and each failure is
`InvalidArgumentError`: the scene is not null and `sceneIndex` is not negative;
for `create`, the scene's `getFilePath()` is `std::filesystem::equivalent` to
`slidePath` (a missing file or an error is a mismatch, never an escaping
exception); for `open`, it is equivalent to the recorded slide path and
`sceneIndex` equals the recorded scene index. `open` reads the provenance from the
store through a read-only open first and opens it for writing only when the scene
matches (the check is repeated on the writable store, in case it changed between).
So a refusal changes nothing: no store byte (a version 1 store is not migrated),
no `-writer.lock` file, no scratch or raster file, no other file; the one
exception is SQLite's `-wal` and `-shm` sidecars, which a read-only open may
create.
**What is trusted:** the caller's `sceneIndex`. A `slideio::Scene` does not know
its index in its slide, so `create` records it unconfirmed (and does not check it
against the scene count) and `open` can only compare it with the record; the
headers say so. The new messages name the file or directory by its path (SDS 00 "Paths in
diagnostics").

**Classification.** `Provenance.slideId` holds the slide path, stored absolute,
and the workspace's error and log messages name it (a slide that does not open,
a scene out of range, a failed create or close). Slide paths can embed patient
identifiers or accession numbers, so a workspace store, and any log that
carries workspace messages, is classed Confidential (HIPAA Security Rule
§164.312(b); GDPR Art. 5(1)(c)).

`create` and `open` clear the scratch subdirectory that `scratchConfiguration`
points at. Seam spill files (5.7) are owned by one run and removed when it
ends, so anything still there was left by a process that died mid-stage —
whose stage is recorded not complete and whose objects were discarded anyway.
Clearing at open is what keeps a crashed run from growing the archive
indefinitely, and it is safe precisely because nothing durable is ever written
there.

`open` also calls `store()->rasters().removeUnreferencedFiles()` and reports the
bytes reclaimed, beside its scratch clear: a raster file that no row names is what
a crashed run or a failed delete left behind, and the sweep removes it (03 3.8).
Only names the library generates are touched, and a file a live writer owns is
spared.

`openReadOnly` is the observer's entry point when it wants stage state and
objects together rather than opening the store directly. It takes no writer
lock and is safe alongside a running script process (UR-OBS-1). Its stage
registry follows that process's declarations (4.3).

`memoryBudget()` returns the single `MemoryBudget` instance,
`makeMemoryBudget(configuration().memoryCeilingBytes())`, made once per
`Workspace` and handed to every pipeline it runs, so UR-EXE-2's ceiling spans
raster tiles and object accumulation across them together rather than one
pipeline alone. `storage` takes no budget today, so store buffers are not
reserved against this instance.

**The pixel size override (UR-SEG-6, UR-STG-8).** Plain TIFF files often carry a 72 or 96
dpi default that SlideIO reports as a pixel size of hundreds of micrometres. The caller can
set the level-0 pixel size of the workspace's scene, in micrometres. It belongs to the
workspace, not to a pipeline file: it is a property of the scan, not of the analysis. The
library never guesses: without an override it uses what SlideIO reports. One value serves x
and y.

- *Setting.* Only through the `create` and `open` overloads with a trailing
  `double pixelSizeMicrons` (and `SlideRun`, 09 §9.3); there is no live setter. The
  overloads without it keep the stored override and mark nothing. `openReadOnly` takes none
  and reports the stored one. The value must be finite and above 0, else
  `InvalidArgumentError` names it
  (`<operation>: the pixel size must be a finite number above 0, got <value>`, the value
  printed to 17 significant digits); the check runs before anything is created, the store is
  opened for writing or anything is changed, so a refusal changes nothing. A writable `open`
  applies the change as its last step, after the crash reclaim, so an open that fails leaves
  no committed change. Messages carrying an argument value follow the project decision of
  2026-11-23.
- *Stored.* One `meta` row (03 3.2); no DDL change, store format 2. A store without the row,
  or from a library without the feature, has no override. A library older than the feature
  ignores the row: stored measurements stay as written and a stage it re-runs uses the
  slide's value. Documented, not prevented. A row whose value is not a finite number above 0,
  or is not a REAL (a store edited by hand), counts as no override everywhere: the queries,
  the change table and the exports; a writable `open` logs a Warning for such a row and
  leaves it as found unless a change replaces it. `clearPixelSize()` deletes such a row
  without marking any stage stale (nothing was in effect), which is the way to stop the
  warning.
- *Queries.* `pixelSizeMicrons()` is the pixel size in effect: the stored override, else the
  slide's own value, `pixelSizeMicronsFromResolution` of the scene's resolution (0 when the
  scene is uncalibrated or anisotropic). `pixelSizeOverridden()` tells which. Both are
  noexcept, ThreadSafe, and answer after `close()` with the last value. They report the value
  as of the open (or of this object's own last change): a read-only workspace does not see
  another process's later change. Exports read the stored value at export time instead.
- *Aggregates (UR-RES-22).* `Workspace::aggregate(query, token)` runs `aggregate` (03 3.13)
  on the store. When the query sets no pixel size and `pixelSizeMicrons()` is finite and
  above 0, a copy of the query gets it, so densities and areas in square micrometres are
  defined with the override, else with the slide's own value; a query that sets its own keeps
  it. It is ThreadSafe and works on a read-only workspace; a closed one throws `IoError`.
- *Scores (UR-CLS-2).* `Workspace::scoreSummary(cells, classes, bins, positiveFrom,
  classMeasurement, token)` runs `scoreSummary` (07 7.7a) on the store, after comparing the
  arguments with the declaration of the stage `classes`. When that stage runs
  `object.threshold_classes`, a `classMeasurement` other than `class`, or a `bins` other than
  its number of cut-offs plus one, is an `InvalidArgumentError`; the rule `object.score` uses
  the same check. The assertions of any other stage are not known and not checked. An invalid
  or undeclared `classes` is refused too. A `bins` other than 2 or 4, or an empty
  `classMeasurement`, is refused by the free function, with its own text. It works on a
  read-only workspace; a closed one throws `IoError`. It is ThreadSafe. A concurrent
  redeclaration of `classes` may be checked as it was before.
- *Changing it.* On a writable `create` or `open` with a value v, compared with the stored
  override (exact `double` equality):

  | Requested | Stored | Result |
  |---|---|---|
  | none (overload without a value) | anything | stored value kept, nothing marked |
  | v | none, v differs from the slide's own value | v stored, every declared stage marked stale |
  | v | none, v equals the slide's own value | nothing stored, nothing marked; reported as from the slide |
  | v | v | nothing changes |
  | v | w ≠ v | v stored, every declared stage marked stale |

  Every declared stage means all of them, complete or not; the marking is the existing
  staleness machinery (4.3, 4.5), so a stale stage re-runs on its next `run_stage` or
  `SlideRun` and its dependents follow. The store write and the marking are one store
  transaction. `create` has no stage to mark. The slide's own value is 0 for an
  uncalibrated or anisotropic scene, so any v differs from it.
- *Clearing.* `clearPixelSize()` deletes the stored override and marks every declared stage
  stale, in one store transaction (a `StageStateWriter::Batch` of its own); with nothing
  stored it does nothing, and an unusable row it deletes without marking (above). It is the
  one live mutation. `IoError` when the workspace is read-only or closed or SQLite fails;
  `InvalidArgumentError` "Workspace::clearPixelSize: a stage is running in this workspace"
  while a stage run holds the run slot, and, when an override is in effect,
  `InvalidArgumentError` from the batch when the calling thread already holds a
  `StageStateWriter::Batch` on the store (03 3.10a: one per thread and store), with nothing
  changed either way. Deleting an unusable row takes no batch of its own, so in a caller's
  batch it joins that batch. In C++ an export does not take
  the run slot, so `clearPixelSize()` is not refused during one; the Python binding's
  long-call guard refuses it during an export too (the python package's decision 8).
- *Used.* A stage run passes the override to its `Pipeline` (`pixelSizeMicrons(double)`,
  05 5.5) only when one is stored, so the micrometre measurements of every segmenter, and
  `OperationContext::pixelSizeMicrons()` (and so a Python `TileContext.pixel_size_um`), use
  it; without one the pipeline keeps the scene's own value, exactly as before. The
  label-mask and raster TIFF exports are tagged with the override stored when the export runs
  (a raster scaled by its level's scale), read from the store rather than from the query value,
  else with the scene's x resolution, so an anisotropic slide keeps its x tag (07, 09 §9.3).
- *Exports and staleness.* **Exports do not check staleness**, as before. After a
  pixel-size change and before the stages re-run, a direct `writeExport` (and the Python
  `Workspace.export`) writes CSV and GeoJSON with the micrometre values stored under the old
  pixel size, while a label-mask or raster TIFF export already carries the new resolution
  tag. `SlideRun` re-runs stale stages before it exports, so it is not exposed.
- *Out of scope.* Anisotropic pixels; the standalone `Pipeline`/`Executor`, a pipeline used as
  a scene and the second scene `measure.measure` reads, which keep their scene's metadata
  unless the caller sets `Pipeline::pixelSizeMicrons` (05 5.5; then the lazy scene's
  resolution reports it too).

Tests: `WorkspacePixelSize.*`, `StagePixelSize.*`.

A workspace holds **exactly one** slide — open question 9, closed by UR-EXE-9.
Batch processing needs N slides to be N independent single-writer stores, which
satisfies Assumption 6 with no coordination between them; a shared multi-slide
workspace would serialise every writer and make batch concurrency unavailable.
It also keeps the archiving unit coherent now that a workspace directory holds
persisted rasters beside its store (`03-storage.md` 3.8): one directory is one
slide's results.

## 4.2 Stage definition — `workspace/stage_definition.hpp`

```cpp
class StageDefinition {
public:
    explicit StageDefinition(const char* name);
    StageDefinition(const StageDefinition&);
    StageDefinition& operator=(const StageDefinition&);
    ~StageDefinition();

    /// Declares a layer this stage reads — by spatial query, to assert edges
    /// against, or for any other purpose. Callable more than once. Stage
    /// dependencies are derived from this: a stage depends on every stage
    /// that writes a layer it reads (4.3).
    StageDefinition& readsLayer(LayerId);

    /// Declares a layer this stage may write. Callable more than once: one
    /// stage may emit several layers in a single pass.
    StageDefinition& writesLayer(LayerId);

    /// Declares a layer whose objects this stage may annotate — attach labels
    /// or measurements to objects an earlier stage wrote (`03-storage.md`
    /// 3.7). Callable more than once. Implies `readsLayer` for that layer,
    /// never `writesLayer`: annotating adds no objects to it, and a stage
    /// that annotates must not be treated as one of its writers (4.3).
    StageDefinition& annotatesLayer(LayerId);

    /// An ordering edge that is *not* a data dependency — rarely needed, and
    /// never required for a stage that simply consumes an earlier stage's
    /// layer. Prefer `readsLayer`.
    StageDefinition& dependsOn(const char* stageName);

    /// What this stage computes: channels, ROI or polygon, and the operation
    /// chain. Copied; see `pipeline::PipelineSpec` (5.4).
    StageDefinition& pipeline(const PipelineSpec&);

    /// Declares the persisted raster this stage writes (`03-storage.md` 3.8).
    /// At most one — a raster has a single producing stage, because two
    /// stages writing overlapping tiles of one image have no merge rule.
    StageDefinition& writesRaster(RasterId);

    /// Binds a persisted raster as an auxiliary input under `bindingName`,
    /// read at this stage's analysis level (5.1). The dependency on the stage
    /// that writes it is derived from this, as `readsLayer` derives one for
    /// objects (4.3).
    StageDefinition& readsRaster(const char* bindingName, RasterId);

    /// Binds an earlier stage's layer as an auxiliary raster input, readable
    /// by operations under `bindingName` at this stage's analysis level
    /// (5.1, 5.5) — the coarse half of a coarse-to-fine pair. Implies
    /// `readsLayer`. Callable more than once with different names. A binding
    /// name names one input across `readsRaster` and `readsLayerAsRaster`:
    /// reusing it for another target is an `InvalidArgumentError` naming the
    /// stage and the binding, and an exact repeat is a no-op.
    StageDefinition& readsLayerAsRaster(const char* bindingName, LayerId,
                                        LayerRasterContent);

    /// The same, for the objects of one layer that an `ObjectQuery` selects:
    /// the binding's raster draws exactly those objects. The query must name
    /// the layer (which `readsLayer` is implied for) and may carry any filter
    /// but a limit and `StageVisibility::IncludeInFlight`, both of which are
    /// `InvalidArgumentError` naming the binding. So is a non-finite
    /// measurement bound. The three-argument overload is this one with
    /// `ObjectQuery().layer(layer)`. Two bindings of a name are the same when
    /// their queries select by the same filters, bounds compared as an
    /// unordered set.
    StageDefinition& readsLayerAsRaster(const char* bindingName,
                                        const ObjectQuery&, LayerRasterContent);

    /// Restricts processing to the objects of an earlier stage's layer, so a
    /// cells stage can be confined to regions a background stage found.
    /// Implies `readsLayer` for that layer.
    StageDefinition& restrictToLayer(LayerId);

    /// Makes this an import stage: its objects come from a file, not from a
    /// pipeline. Exclusive with `pipeline` and every input, checked by
    /// `StageRegistry::declare`. A later call replaces the kind and the path.
    StageDefinition& importsFile(ImportKind, const char* path);
    /// How the import treats labels the vocabulary lacks. Default Strict.
    StageDefinition& importPolicy(ImportPolicy);
    /// LabelMask only: objects of this pixel value get this label. Callable
    /// more than once; the same value twice keeps the last label.
    StageDefinition& labelValue(int64_t value, const char* label);

    /// The objects an object stage runs its rule over: those of one layer that
    /// pass the query. The query must name a layer; a limit, `IncludeInFlight`
    /// and a non-finite bound are refused as for `readsLayerAsRaster`. Implies
    /// `annotatesLayer` for that layer. A later call replaces the selection.
    StageDefinition& selectsObjects(const ObjectQuery&);
    /// Makes this an object stage: the catalogued rule `object.<rule>` runs
    /// over the selection. Exclusive with `pipeline`, `importsFile`, every
    /// output, raster input and restriction, checked by
    /// `StageRegistry::declare`. A later call replaces the rule.
    StageDefinition& objectRule(const char* name, const OperationParameters&);

    const char* name() const noexcept;

    const PipelineSpec& pipeline() const noexcept;
    int32_t readLayerCount() const noexcept;   // includes restriction and
    LayerId readLayerAt(int32_t index) const;  // annotated layers
    int32_t writtenLayerCount() const noexcept;
    LayerId writtenLayerAt(int32_t index) const;
    int32_t annotatedLayerCount() const noexcept;
    LayerId annotatedLayerAt(int32_t index) const;
    bool     writesAnyRaster() const noexcept;
    RasterId writtenRaster() const noexcept;
    int32_t  readRasterCount() const noexcept;
    const char* readRasterBindingAt(int32_t index) const;
    RasterId    readRasterAt(int32_t index) const;

    int32_t rasterLayerCount() const noexcept;
    const char* rasterBindingAt(int32_t index) const;
    LayerId     rasterLayerAt(int32_t index) const;   // == rasterQueryAt(i).layer()
    const ObjectQuery& rasterQueryAt(int32_t index) const;  // layer only: unfiltered
    LayerRasterContent rasterContentAt(int32_t index) const;
    int32_t explicitDependencyCount() const noexcept;
    const char* explicitDependencyAt(int32_t index) const;
    bool    hasLayerRestriction() const noexcept;
    LayerId layerRestriction() const noexcept;

    bool         hasImport() const noexcept;
    ImportKind   importKind() const;            // throws without an import
    const char*  importPath() const;            // throws without an import
    ImportPolicy importPolicyValue() const noexcept;
    int32_t      labelValueCount() const noexcept;
    int64_t      labelValueAt(int32_t index) const;    // ascending values
    const char*  labelNameAt(int32_t index) const;

    bool                       hasObjectRule() const noexcept;
    const ObjectQuery&         selection() const;             // these three throw
    const char*                objectRuleName() const;        // without a rule
    const OperationParameters& objectRuleParameters() const;
};
```

**Thread-safety:** ThreadConfined. **Requirements:** UR-STG-2, UR-STG-3,
UR-STG-4, UR-STG-10, UR-STG-13, UR-STG-14, UR-IMG-5, UR-RES-20, UR-SEG-11.

**A stage is a `PipelineSpec` plus the things only a workspace can supply.**
An earlier draft gave `StageDefinition` its own builder — `operation`,
`channels`, `restrictToRoi`, `restrictToPolygon` — duplicating `Pipeline`'s
almost method for method, and `StageRunner` spent its first job copying one
into the other. The two have now been split along the line that actually
divides them: `PipelineSpec` is *what to compute*, and it is a value that needs
no workspace; `StageDefinition` is *the durable identity of computing it*, and
every remaining member here needs one.

What is left is the whole of the answer to "what does the stage add over the
pipeline":

| Member | Why it cannot live in the spec |
|---|---|
| `name` | The spec is anonymous. Identity is the stage's contribution. |
| `readsLayer` / `writesLayer` | `LayerId`s exist only in a store. |
| `annotatesLayer` | Same, and the annotation writer is the store's. |
| `readsLayerAsRaster` | Same, and rasterising a layer requires querying objects. |
| `writesRaster` / `readsRaster` | `RasterId`s exist only in a store, and the writer is the store's. |
| `restrictToLayer` | Resolving a layer to a mask requires querying objects. |
| `dependsOn` | Names other stages; meaningless without a registry. |
| `selectsObjects` / `objectRule` | The objects of a layer exist only in a store; the rule stands in place of the spec. |

**A stage reads a coarse product the same way whether it is pixels or
objects.** `readsRaster` and `readsLayerAsRaster` both lower to a
`TileRasterSource` bound under a name, and `OperationContext::auxiliary` is the
single read path. An operation therefore cannot tell — and must not care —
whether the coarse pass it refines emitted polygons that were rasterised back
or pixels that were stored as pixels. That symmetry is the point: a product
with a contour takes the object route and keeps its queryability, a product
without one takes the raster route, and the consumer is written once.

**`readsLayerAsRaster` is the other read-only declaration**, and it lowers the
way `restrictToLayer` does: into a per-tile source built here, bound on the
`Pipeline`, never computed whole. The difference is what the fine stage gets —
a restriction says where to compute, a raster says what the coarse pass found
there. Both imply `readsLayer`, so a coarse-to-fine pair is an ordinary
dependency with ordinary staleness: re-running the coarse stage marks the fine
one stale by `LayerRead` (4.5), which is correct, because a refinement is only
as current as the thing it refined.

**A layer is read as a raster through a query, so a stage can revisit some of
an earlier stage's objects (UR-SEG-11).** `segment.refine_objects`
(`06-algorithm.md` 6.7) takes the raw layer's objects as one raster of their
anchors and each *selection* of them (the pale ones, the large irregular ones)
as another of the same layer, and which objects a selection holds is the
store's to say: the stage declares the criterion as an `ObjectQuery` with a
layer and any of its filters, a measurement bound among them
(`measurementAtMost("plane.0.mean", 0.40)`), and the runner rasterises exactly
the objects the query selects (4.4). A limit is refused because a limit per
tile would drop objects at random, and `IncludeInFlight` because an in-flight
stage's objects may be retracted. A measurement name no stage has recorded yet
is accepted at declaration: the query selects nothing until a stage records it,
which is not an error, and the stage completes. Every other filter applies as
the query states it, under the store's rules (a bound on a measurement an
object lacks excludes it, a label matches if any stage asserted it). The
stage dependency and the staleness path are the layer's, unchanged: a `stage`
filter names a stage that writes the layer or the query selects nothing, and a
bound's measurement is recorded by such a stage, so re-running it marks the
reader stale by `LayerRead` (4.5). `rasterQueryAt(i)` reads a binding's query
back; for a binding declared with a layer alone it is the query that selects
the layer's objects unfiltered, and `rasterLayerAt(i)` equals its `layer()`.

**`annotatesLayer` is a read declaration, not a write one**, and the
distinction carries weight rather than tidiness. A stage that annotates
`cells` must run after whatever wrote `cells`, which `readsLayer` already
derives (4.3), and must go stale when that stage re-runs, which the
`LayerRead` path already propagates (4.5) — so the dependency and the
invalidation both come for free, correctly, with no new graph edge. Treating it
as a write instead would be wrong twice over: `LayerRegistry` would record the
annotator among the layer's writers and fold its analysis level into the
layer's stated precision, and `StageRunner`'s re-run path would call
`discardStage` on a stage that wrote no objects there — deleting, at best,
nothing it owned. An annotator is a reader that leaves a note.

**An import stage has a file in place of a pipeline (UR-STG-13).**
`importsFile` names the kind, `ImportKind::GeoJson` or `ImportKind::LabelMask`,
and the path, which is copied as given and not opened. `declare` refuses, with an
`InvalidArgumentError` naming the stage, an import stage that has a pipeline, does
not write exactly one layer, writes a raster, reads or annotates a layer, binds a
raster input, is restricted to a layer, has an empty path, or maps label values
on a GeoJSON import. The path is part of the declaration, so another path is a
changed stage and goes stale with its dependents (4.3). The content of the file
is not: a file that changes under the same path does not make the stage stale. A
later stage reads the imported layer as it reads any other, and depends on the
import stage through it.

**An object stage has a rule in place of a pipeline (UR-STG-14).**
`selectsObjects` names the objects, by an `ObjectQuery` over one layer, and
`objectRule` names a rule of the `OperationCatalog` (`object.<rule>`, SDS 05) with
its parameters. The selection implies `annotatesLayer`, and so `readsLayer`: the
stage depends on the layer's writers and goes stale with them. Replacing the
selection drops the annotation the replaced one implied, unless `annotatesLayer`
named that layer too. `declare` refuses, with an `InvalidArgumentError` naming the
stage, an object stage that has a pipeline or an import, writes a layer, binds a
raster input, is restricted to a layer, selects no objects, selects
those of an undeclared or a primitive layer, or annotates any other layer; and a
stage that selects objects and names no rule. `readsLayer` and `dependsOn` stay
allowed, and a rule whose parameters name a layer or a stage needs them. The rule's
name is not resolved at `declare`, as an operation's is not. A limit and
`IncludeInFlight` are refused by `selectsObjects` itself: the record holds neither,
so a restored stage would select other objects than the declared one.

The one output an object stage may declare besides its annotations and edges is a
raster (`writesRaster`, UR-SPA-3). It declares one exactly when its rule writes one
(`ObjectRuleFactory::writtenRasterFormat`), with the rule's sample type and plane
count. `declare` does not resolve the rule, so the runner's gate checks this (4.4).
The raster's staleness edges are those of a tile stage's: they come from the
definition, not from the kind of stage.

**Dependencies are declared as data, not as stage names.** An earlier draft had
`dependsOn("background")` alongside `restrictToLayer(tissue)` — the same fact
in two vocabularies, with nothing checking that they agreed. Declaring
`readsLayer` instead lets the registry derive the dependency, and closes two
holes the pair left open:

- A stage with `restrictToLayer(tissue)` and no `dependsOn` was perfectly
  legal, immediately runnable, and would run against an empty `tissue` layer,
  producing nothing and reporting success.
- A `dependsOn` naming a stage that was later renamed, or misspelled from the
  start, had nothing to validate against.

Reads had to become explicit anyway. `restrictToLayer` covers only the case
where a stage confines its work to a layer; UR-STG-3 also requires a stage be
able to read an earlier layer by spatial query and assert edges against it
without restricting to it — a `cells` stage attaching pre-existing nuclei reads
`nuclei` and is restricted by `tissue`. That read was previously undeclarable,
and `dependsOn` was the patch over the gap.

`dependsOn` survives for ordering that is genuinely not a data dependency —
two stages writing the same layer where one must go first, for instance — and
UR-STG-2's "shall declare the earlier stages they depend on" is still
satisfiable literally. It should be rare, and a definition using it where
`readsLayer` would do is a smell.

Operations are named rather than passed as objects, and resolved against
`pipeline::OperationCatalog` at run time. That is what keeps `workspace` from
linking `algorithm`: the catalog is a leaf nothing depends on, so its contents
can change without touching this module (design 4). The spec preserves that —
it stores names and parameter bags, never `OperationPtr`s, even when built
through `PipelineSpec::then` from a typed factory. Two internal uses of `algorithm` remain:
the built-in object rules (`06-algorithm.md` 6.11) read their parameters through its
internal `detail::BagReader`, and `object.neighbours` and `object.relate` also use its internal
`detail::centroidOf` (`algorithm/detail/polygon_centroid.hpp`). The engine library
resolves both without a link. What `object.relate` and `object.overlap` share, the class
filter and the parent edge, is `workspace`'s own (`workspace/rules/detail/other_layer.hpp`).

`writesLayer` is the authority on which layers a stage may write, and
`writtenLayerCount` / `writtenLayerAt` are what `StageRunner` validates each
operation's declared target against (4.4). Multiple calls are legal because a
stage is not one layer's worth of work: `requirements.md` §10 gives a single
stage emitting cells and their nuclei in one pass as the case that separates the
two concepts.

An object-producing operation names its target layer as a string in its
parameters — `setString("targetLayer", "nuclei")`, or the typed
`targetLayer(const char*)` setter on the operation's parameter class (6.7) — and
the runner resolves it. Putting the layer in the parameter bag rather than in the
operation's constructor is what makes these operations constructible through
`OperationCatalog::create`, which is the only route a stage has. A `LayerId`
could not travel that way, and could not survive the record (below) either,
since it is an opaque handle meaningful in one store only.

The read accessors exist because `StageRunner` must walk the definition without
re-parsing the JSON, and because a caller can inspect a declared stage before
running it.

**The record is made by the registry, not by the definition.** An earlier draft
gave `StageDefinition` a `configurationJson`, but a definition holds `LayerId`s
and `RasterId`s, which name nothing without a store, while the record must carry
names. `StageRegistry::declare` therefore produces the record from the definition
and the store's layer and raster registries, and `StageRegistry::configuration`
reads it back. The record is stored against the stage and is recoverable from
the store alone, without the code that produced it (UR-RES-11, UR-STG-4). It
carries every declaration by name, so a definition is rebuilt from it alone. It
embeds `PipelineSpec::toJson` under a `pipeline` key and adds the
workspace-level fields around it:

```json
{ "stageRecordVersion": 1,
  "stage": "nuclei",
  "readsLayers": ["tissue"],
  "writesLayers": ["nuclei"],
  "annotatesLayers": [],
  "restrictToLayer": "tissue",
  "readsLayersAsRaster": [ { "binding": "coarse", "layer": "nests_coarse",
                             "content": "ObjectAnchor" },
                           { "binding": "pale", "layer": "nuclei_raw",
                             "content": "ObjectAnchor",
                             "query": { "atMost": [ { "name": "plane.0.mean",
                                                      "value": 0.4 } ] } } ],
  "writesRaster": null,
  "readsRasters": [ { "binding": "prob", "raster": "probability" } ],
  "dependsOn": [],
  "pipeline": { "channels": …, "operations": [ … ] } }
```

`restrictToLayer` and `writesRaster` are `null` when absent. `readsLayers` lists
only the explicit `readsLayer` calls: the reads that `annotatesLayer`,
`restrictToLayer` and `readsLayersAsRaster` imply are derived again when the
record is loaded, so a restriction alone yields `"readsLayers": []`. A
`stageRecordVersion` other than 1, 2 or 3, a malformed record or a name the store does
not hold is an `InvalidArgumentError` on load. Two definitions declare the same
stage when their names, pipelines (`PipelineSpec::equals`), imports, object rules
(the selection's layer and canonical query, the rule's name, its parameters by value)
and every declaration list and optional are equal, each list compared without regard to order; that
comparison, not the record's text, is what decides whether a redeclaration is a
reconfiguration, so formatting and ordering never mark a stage stale.

**The `import` member: record version 2.** An import stage, and only one, is
recorded with `stageRecordVersion` 2. Its `pipeline` is `null` and an `import`
object follows it:

```json
{ "stageRecordVersion": 2,
  "stage": "external_nuclei",
  "readsLayers": [],
  "writesLayers": ["nuclei"],
  …
  "pipeline": null,
  "import": { "kind": "LabelMask", "path": "D:/masks/nuclei.tif",
              "policy": "Strict",
              "labelValues": { "1": "tumour", "2": "stroma" } } }
```

`kind` is `"GeoJson"` or `"LabelMask"`, `policy` is `"Strict"` or
`"Permissive"`, and `labelValues` maps the decimal pixel value to its label in
ascending numeric order, empty when nothing is mapped. All four members are
always written. Every stage with a pipeline is still recorded as version 1, byte
for byte as before, so no stored record changes. The reader accepts versions 1, 2
and 3. It refuses, with an `InvalidArgumentError` naming the member, a version 2 record without a
well-formed `import`. A library that knows only version 1 keeps such a stage by
name only, unreadable and never runnable (4.3).

**The object rule: record version 3 (UR-STG-14).** An object stage, and only one, is
recorded with `stageRecordVersion` 3 (4.3). Its `pipeline` is `null`, and
`selectsObjects` and `objectRule` follow it:

```json
{ "stageRecordVersion": 3,
  "stage": "classify",
  "readsLayers": [],
  "writesLayers": [],
  "annotatesLayers": ["cells"],
  …
  "pipeline": null,
  "selectsObjects": { "layer": "cells",
                      "query": { "atLeast": [ { "name": "area", "value": 40.0 } ] } },
  "objectRule": { "name": "object.threshold_classes",
                  "parameters": { "classes": ["negative", "positive"],
                                  "cutoffs": [0.5], "measurement": "score" } } }
```

`selectsObjects` spells its query as a `readsLayersAsRaster` entry does: the layer by
name, and the `query` key below only when the selection filters more than its layer.
`parameters` is `OperationParameters::toJson`. Both members are always written. The
reader refuses, with an `InvalidArgumentError` naming the member, a version 3 record
whose `pipeline` is not `null` or that lacks a well-formed `selectsObjects` or
`objectRule`. Records of versions 1 and 2 are unchanged byte for byte. A library that
knows only versions 1 and 2 keeps such a stage by name only, unreadable and never
runnable (4.3).

**The `query` key.** A `readsLayersAsRaster` entry written for a binding
declared with a query carries `"query"`, an object holding only the filters
that are set, by name: `stage` and `label` (the stage's and the label's names
in the store, as every other name in the record), `labelFilter`
(`"LabelledOnly"` or `"UnlabelledOnly"`), `attachment` (`"AttachedOnly"` or
`"UnattachedOnly"`), `intersecting` (`[x, y, width, height]` at level 0),
`within` (`{"predicate": "ContainedBy"|"Intersects"|"AnchorInside",
"rings": [ {"hole": bool, "points": [[x, y], ...]}, ... ]}`), and `atLeast` and
`atMost`, each an array of `{"name", "value"}` in the order the bounds were
declared. The key is written only when the query has a filter beyond its layer,
so every record written before it, and every record of a binding declared with a layer alone,
stays byte-identical and `stageRecordVersion` stays 1; loading a record with
the key rebuilds the query through the store's stage and label registries, and
a name the store does not hold, a bound that is not a number or a malformed
ring is an `InvalidArgumentError`. A bound that is not finite is refused when
the record is written, so a record never holds a value JSON cannot spell.
`sameDeclaration` compares the query by value, the bounds as an unordered set,
and an entry whose `query` is `{}` equals the plain binding. Because the key is
part of the declaration, changing a bound re-declares the stage and marks it
stale (UR-STG-8).

**Nondeterministic operations.** When `declare` builds the record, it adds
`"nondeterministicOperations": [names]` after `pipeline`, listing in pipeline
order every operation of the stage's pipeline that is registered in the
`OperationCatalog` and whose factory's `isDeterministic()` is false (SDS 05, 5.1).
The key is written only when the list is not empty, so every other record stays
byte-identical to a version 2 store's. An operation not registered when the stage
is declared counts as deterministic. The key is not part of `sameDeclaration`,
so it never makes a stage stale, and the record parser ignores it.
`StageRegistry::isDeterministic(StageId)` is false exactly when the stored record
has the key. The key is therefore fixed at the declaration that wrote the record:
a redeclaration that `sameDeclaration` finds identical is a no-op and rewrites
nothing, so it does not refresh the key, even when an operation registered (or
re-registered with another `isDeterministic()`) since then would change it. Only
a changed declaration, which rewrites the record, recomputes it. `SlideRun`
relies on this order: it validates every operation against the catalog, so each
is registered, before it declares any stage (SDS 09, 9.3).
`StageDefinition` gains a copy assignment beside its copy constructor, since a
definition is a value a caller builds, stores and replaces.

**Operation origins.** When `declare` builds the record, it also adds
`"operationOrigins": {name: origin}` immediately after `nondeterministicOperations`
(or after `pipeline` when that key is absent). It maps every operation of the
stage's pipeline that is registered and whose factory's `origin()` is not empty
to that origin, in pipeline order, each name once. The key is written only when
the object is not empty, so records of built-in operations stay byte-identical.
Like `nondeterministicOperations`, it is not part of `sameDeclaration` (a change
of origin alone never makes a stage stale, and a no-op redeclaration does not
refresh it), and the record parser ignores it.

Derived dependencies are deliberately absent from the record. They are a
function of the other stages present, so storing them would freeze a snapshot
of a graph that changes as stages are declared — and a record replayed into a
different workspace would carry dependencies on stages that may not exist
there. What the stage itself asserts is what it reads and writes; the graph is
recomputed from that.

Because `PipelineSpec::fromJson` reads that inner object back, a recorded stage
is now replayable and not merely legible — the half of UR-RES-11 that the
previous split could not deliver, since nothing could reconstruct a pipeline
from the record. Layers and stages appear by name, so the record also survives
being carried to a different workspace.

`restrictToLayer` is the UR-STG-3 path: a stage reads the objects of any
completed earlier stage, including by spatial query, and confines its work to
them. Its acceptance criterion is that a `cells` stage restricted to regions
from a `background` stage produces no objects outside those regions.

### Declaring a coarse-to-fine pair

```cpp
class CoarseToFineSpec {
public:
    CoarseToFineSpec(const char* coarseStageName, const char* fineStageName);
    CoarseToFineSpec(const CoarseToFineSpec&);
    CoarseToFineSpec& operator=(const CoarseToFineSpec&);
    ~CoarseToFineSpec();

    /// The coarse half: what it computes, and the layer it writes. Its
    /// `PipelineSpec` carries the coarse `analysisLevel` (5.4).
    CoarseToFineSpec& coarse(const PipelineSpec&, LayerId writes);

    /// The fine half. Its `analysisLevel` may stay -1 for automatic
    /// selection; when both are explicit the coarse one must be strictly
    /// coarser.
    CoarseToFineSpec& fine(const PipelineSpec&, LayerId writes);

    /// The name the fine stage's operations address the coarse raster by
    /// (`05-pipeline.md` 5.1), and what each pixel carries. Defaults to
    /// "coarse" and `LayerRasterContent::ObjectAnchor` — the only content
    /// that distinguishes one coarse region from another, and so the only
    /// one a refinement can usually act on (`01-core.md` 1.9).
    CoarseToFineSpec& binding(const char* name, LayerRasterContent);

    /// Also restrict the fine stage to the coarse layer, so it reads no tile
    /// the coarse pass found nothing in. Default true.
    CoarseToFineSpec& restrictFineToCoarse(bool);
};

/// Declares the two stages, wired. The fine one gets `readsLayerAsRaster`
/// against the coarse one's layer — and so, through the implied `readsLayer`,
/// the dependency and the staleness edge (4.3, 4.5) — plus the restriction
/// unless it was turned off. Everything is validated before anything is
/// declared: it throws `StageError` naming the offending field (`"coarse"` or
/// `"fine"` when a half was never set, `"names"`, `"layers"`, `"levels"`) when
/// the names match, the layers match, or both levels are explicit and the
/// coarse one is not strictly greater. If the fine `declare` throws, the
/// coarse stage stays declared (each declaration is its own transaction)
/// and the error is rethrown unchanged.
void declareCoarseToFine(StageRegistry&, const CoarseToFineSpec&,
                         StageId& coarseOut, StageId& fineOut);
```

**Thread-safety:** `CoarseToFineSpec` is ThreadConfined; `declareCoarseToFine` declares through the registry, one `declare` at a time, and the pair is not atomic.
**Requirements:** UR-SEG-8, UR-IMG-4, UR-STG-10.

Written out, the pair it replaces is five declarations and one string that has
to agree with a parameter elsewhere:

```cpp
StageDefinition c("nests_coarse");
c.pipeline(coarseSpec).writesLayer(nestsCoarse);
StageDefinition f("nests");
f.pipeline(fineSpec).writesLayer(nests)
 .readsLayerAsRaster("coarse", nestsCoarse, LayerRasterContent::Label)
 .restrictToLayer(nestsCoarse);
```

**What this saves is not typing.** It is three couplings a caller gets wrong
separately and silently:

- The **binding name** in `readsLayerAsRaster` must match the
  `auxiliaryName` parameter of the operation that reads it. A mismatch is not
  a compile error and not a validation error — `OperationContext::auxiliary`
  simply returns null, which 5.1 requires every reader to tolerate, so a
  refinement operation degrades to doing nothing useful on a run that looks
  successful.
- The **level ordering** must actually be coarse-to-fine. Nothing else checks
  it: two stages with the levels the wrong way round are a legal pipeline
  that reads a coarse result nobody computed coarsely, and the results are
  merely poor rather than erroneous.
- The **restriction** should follow the same layer as the raster. Pointing it
  at a different layer is legal, occasionally intended, and usually a typo.
- The **content** should be `ObjectAnchor`. `Label` is the plausible-looking
  wrong answer: segmentation operations emit unlabelled objects, so it
  rasterises zero everywhere and the refinement sees an empty plane on a run
  that reports success. The helper defaults to `ObjectAnchor` rather than
  inheriting `LayerRasterContent`'s own default for exactly that reason.

`declareCoarseToFine` makes all three true by construction and throws on the
one it can check, which is the ordering. The checks (both halves set, distinct
names, distinct layers, strictly ordered explicit levels) all run before the
first `declare`, so a refused pair declares nothing. A fine level of -1 passes,
because automatic selection cannot be compared. The one failure the helper cannot
check in advance is the fine `declare` itself (a cycle, say); by then the coarse
stage is declared, and it stays so, since each declaration is its own
transaction. The helper says so and rethrows rather than trying to undo a
declaration, which would also discard a stage that was already there.

**It is sugar over `StageDefinition`, not a second path.** It declares two
ordinary stages, and nothing downstream can tell: dependency derivation,
staleness, re-run, discard and the stage record all behave exactly as they
would for two stages declared by hand (4.3, 4.5), because that is what they
are. In particular re-running the coarse stage marks the fine one stale by
`LayerRead` and no other mechanism is involved.

**It declares rather than handing back two definitions to adjust.** A caller
who needs to add `dependsOn`, a second `annotatesLayer` or another
`readsLayer` to either half should write the two stages out; the helper covers
the shape that is common, not the shape that is general, and a half-helper
returning definitions would have to re-expose every member of
`StageDefinition` to stay useful. The two `StageId`s come back because a
caller usually wants to run them, and because it keeps the helper honest about
having produced nothing but stages.

**A pair, deliberately, not a chain.** Three levels is not two applications of
this — the middle stage is both a reader and a writer of coarse rasters, and
the binding names stop being derivable from the pair. A chain is declared
directly, which costs the lines this helper saves and buys the clarity it
would otherwise have to invent.

## 4.3 Stage registry — `workspace/stage_registry.hpp`

```cpp
enum class RunBlocker : int32_t {
    None, Unreadable, UnresolvedDependency, DependencyIncomplete, DependencyStale
};

class StageRegistry {
public:
    /// Declares or redeclares a stage. Redeclaring with a different
    /// configuration marks it and its dependents stale.
    StageId declare(const StageDefinition&);

    int32_t count() const noexcept;
    StageId at(int32_t index) const;
    bool    find(const char* name, StageId& out) const noexcept;

    const char* name(StageId) const;
    StageStatus status(StageId) const;
    bool        isStale(StageId) const;
    const char* configuration(StageId) const;
    int64_t     completedAtUnixMs(StageId) const;

    /// The effective dependencies: every stage writing a layer this stage
    /// reads, plus any explicit `dependsOn`. Recomputed as stages are
    /// declared, so a writer declared after its reader still counts.
    int32_t dependencyCount(StageId) const;
    StageId dependencyAt(StageId, int32_t index) const;
    bool    isExplicitDependency(StageId, int32_t index) const;

    /// The explicit `dependsOn` names no declared stage carries yet, in
    /// declaration order. Not counted in `dependencyCount`; the stage is not
    /// runnable until each is declared (4.3).
    int32_t     unresolvedDependencyCount(StageId) const;
    const char* unresolvedDependencyAt(StageId, int32_t index) const;

    /// True when every effective dependency is complete and not stale and no
    /// `dependsOn` name is unresolved.
    bool isRunnable(StageId) const;

    /// The first reason the stage cannot run, in `StageRunner`'s order
    /// (unreadable, an unresolved `dependsOn` name, a dependency not complete
    /// or stale), with the name it concerns, read under one hold of the
    /// registry mutex; `None` exactly when `isRunnable`. `StageRunner`'s gate
    /// uses it, so no declaration lands between a count and its accessor.
    RunBlocker runBlocker(StageId, const char*& name) const;

    /// True for a stage kept by name only at restore, because its record could
    /// not be read. Such a stage is never runnable; `StageRunner` refuses it.
    bool isUnreadable(StageId) const;

    /// The definition the stage was declared with, as the registry holds it
    /// (restored from its record at open). Empty but for the name when the
    /// record could not be restored.
    const StageDefinition& definition(StageId) const;

    /// Marks `stage` and every stage its forward answer lists stale, by the five
    /// paths of 4.5, each once. **Transitive**, and there is no non-propagating form:
    /// a caller who wanted one would be asking for exactly the UR-STG-8
    /// failure — a dependent left current whose parents have been replaced.
    /// `IoError` when the workspace is read-only, before the stage is resolved.
    void markStale(StageId);

    /// Marks every stage a re-run of `stage` would invalidate, by the five
    /// paths of 4.5, each once, in one locked pass; never `stage` itself, as
    /// the staleness graph is acyclic. Transitive. `IoError` when the workspace is
    /// read-only, before the stage is resolved. This is step 1 of a re-run (4.4).
    void markAffectedStale(StageId);

    /// Clears the flag on `stage` alone. **Not** transitive. A stage becomes
    /// current by being re-run, which is `StageRunner`'s business; clearing a
    /// dependent's flag without re-running it would assert a coherence
    /// nothing established. `IoError` when the workspace is read-only, before the
    /// stage is resolved.
    void clearStale(StageId);

    /// The derived graph
    /// behind `markStale` and `isRunnable`: what a re-run would invalidate,
    /// and why a stage is stale now (4.5). Recomputed with the dependency
    /// set on every `declare`; the reference stays valid for the life of the
    /// registry.
    const StalenessGraph& staleness() const noexcept;
};
```

**Thread-safety:** ThreadSafe. **Requirements:** UR-STG-2, UR-STG-4,
UR-STG-8, UR-STG-11, UR-STG-14, UR-OBS-1.

`configuration` returns the stage record of 4.2: `stageRecordVersion` 1 for a stage
with a pipeline, 2 for an import stage (key `import`), 3 for an object stage (keys
`selectsObjects` and `objectRule`).

The read side duplicates `storage::StageStateReader` deliberately: an observer
gets the same information without linking this module, while a producer gets it
alongside declaration and staleness control. Both read the same `stages` table.

**The dependency graph is derived, not declared.** Stage *B* depends on stage
*A* when *A* declares a `writesLayer` that *B* declares a `readsLayer`, and the
registry computes that from the declarations it holds. Explicit `dependsOn`
edges are added to the same set, and `isExplicitDependency` distinguishes them
for anyone reporting the graph.

Derivation is order-independent: dependencies are recomputed on every
`declare`, so declaring a reader before its writer is legal and resolves once
the writer appears. That matters because a script does not always declare
stages in execution order, and requiring it to would reintroduce by convention
the ordering the derivation exists to remove.

An explicit `dependsOn` may name a stage that is not declared yet. Until a stage
of that name exists the name is **unresolved**: it gives no dependency row and no
edge, so it is not counted in `dependencyCount`; `isRunnable` is false while any
name is unresolved, `StageRunner` refuses the stage with a `StageError` naming the
missing stage, and `unresolvedDependencyCount` / `unresolvedDependencyAt` list the
names. The declaration that adds the named stage triggers the next derivation,
which resolves the name, and the cycle check then includes it, so a declaration
that closes a cycle through an earlier unresolved name is refused there. A stage
that names itself is still a `StageError` at `declare`.

`declare` rejects two things it previously could not see:

- **A read of an undeclared layer** — `InvalidArgumentError`, the same
  treatment `writesLayer` gets, since UR-STG-10 requires layers be declared up
  front.
- **A cycle** in the effective graph — `StageError` naming the stages in it.
  Two stages each reading a layer the other writes is a deadlock that the
  hand-written `dependsOn` form could also express and that nothing checked.

A layer read but written by no stage is **not** an error: UR-RES-8 imports fill
layers with no stage at all, and a reader of such a layer simply has no
dependency to wait on.

**One writer for the stale flag, one reader for the reasons.** The flag is
durable — it is a column in the `stages` table (`03-storage.md` 3.12), read
back by `StageStateReader::isStale` from a process that never links this
module. `StageRegistry` is the only thing that writes it. `StalenessGraph`
(4.5) computes *which* flags a change implies and explains *why*, and writes
nothing.

An earlier draft had both classes mutating: `markStale` here and
`propagateFrom` on the graph, with nothing saying whether either propagated.
That pair is worse than either alone. A caller reaching for the obvious name
and getting the non-propagating one invalidates a stage and leaves its
dependents current, which is silent, survives into the store, and is the exact
condition UR-STG-8 exists to prevent. Mutation now lives where the durable
state lives, and the graph that decides the extent of it is reachable through
`staleness()` rather than being a class nothing could obtain.

"A different configuration" in `declare` means `PipelineSpec::equals` over the
pipeline, the import and the object rule compared by value (4.2), plus an exact
comparison of the read-layer, written-layer, layer-restriction and
explicit-dependency fields. Comparing the serialised JSON instead would make staleness depend on key order and float formatting, so a
redeclaration that changed nothing could mark a slide's worth of downstream
work stale.

**Staleness follows the staleness graph (plan C, decisions 1 and 2).**
`markStale` walks the forward answer of 4.5 from the stage: the layer-read,
raster-read, layer-ordering, derived-from and explicit-dependency edges, not
the effective dependencies alone. It sets the flag through
`StageStateWriter::setStale` on the stage and on every stage the answer lists,
each once (the staleness graph is acyclic, 4.5); `clearStale` sets it
on that stage alone. A redeclaration that changes the declaration marks the
stage and every stage the forward answer lists under the old edges and under
the new ones, each once, in the same transaction as its record and rows (plan
A, below), so a changed stage is never current and a failed redeclaration
marks nothing. The staleness edges
are rebuilt in memory with the dependency graph on every declare and restore,
from the held definitions and never from `LayerRegistry::writerStageAt`, which
keeps a writer a redeclaration dropped. They are not persisted: the dependency
rows, `isRunnable` and the cycle check are unchanged, because `LayerOrdering`
and `DerivedFrom` do not gate running.

`markAffectedStale` is the same walk without the stage itself: it sets the flag
on every stage the forward answer lists, each once, under one hold of the
registry mutex (PR #16 finding 7), and never on the stage itself, which no
edge of the acyclic graph leads back to. `StageRunner` calls it at re-run
step 1 instead of scanning the stages for direct dependents. On a read-only
registry it throws `IoError` before it resolves the stage, as do `markStale`
and `clearStale`, so an observer asking about a stage the writer declared after
it opened gets `IoError`, not an unknown-stage error. `LayerLifecycle::drop`
still marks nothing (UR-STG-12).

**Plan A: persisted dependencies and restore (decision 7).** Every `declare`
rewrites the dependency rows of every stage (`clearDependencies`, then
`addDependency`) and records the declaring stage's written layers
(`addWrittenLayer`), so `StageStateReader` and `LayerRegistry::writerStageAt`
show the derived graph without linking this module, and a later declare repairs
the partial rows a store written before declares were one transaction can hold
(below). A redeclaration identical to the held one does the same in a writable
workspace (both writes repeat harmlessly) and marks nothing stale, so declaring
the stage again repairs its written-layer rows too; in a read-only workspace it
writes nothing. The in-memory state changes only once the declare has
committed. `declare`,
`markStale` and `clearStale` check first that the store is open, so a closed
workspace is an `IoError` rather than a misleading complaint about an
undeclared layer. The registry is complete when the workspace opens: its
constructor reads every stage row, rebuilds the definition with
`stageFromRecord`, and derives the graph from the definitions without writing
anything, so `openReadOnly` works. A declare in a reopened workspace therefore
derives from, and cycle-checks against, the stages persisted earlier. A row
whose record does not parse (an `InvalidArgumentError` or `InternalError` from
`stageFromRecord`; any other failure, an `IoError` in particular, propagates),
or whose explicit `dependsOn` names the stage
itself, is kept by name only: a warning naming the stage is logged, the stage
has an empty definition, so it derives no reads or writes of its own, and it is
never runnable. Redeclaring it with a real definition repairs it and marks it
stale. Layers a stage wrote under an earlier declaration stay recorded as its
written layers, because storage has no way to remove one. A stored `dependsOn`
naming a stage that is not stored is not damage: it stays unresolved, as at
`declare`.

The edges around an unreadable stage are not lost. At restore the stored
dependency rows on either side of it — its own and other stages' dependencies
on it — are pinned into the graph as non-explicit edges (storage records no
explicit flag), and every later `declare` carries the pins, so a reader of a
broken writer's layer stays blocked, the writer never being runnable, instead of
becoming runnable. Redeclaring the stage successfully drops its pins and normal
derivation resumes. A refresh keeps the pins it already holds for a stage that is
still unreadable, because a store written before declares were one transaction
can hold them empty, but drops every held pin with an end that was unreadable
and now parses: the writer redeclared that stage, and redeclaring drops every
pin around it whatever the other end, so once the redeclaration has finished
reader and writer hold the same pins (PR #17 review).

**A declare is one transaction: compute aside, write once, adopt.** Before it
writes, `declare` computes the candidate entries, pins and unresolved names, the
next dependency graph and staleness edges, the record and the copy of the
definition, and, for a redeclaration that changes the declaration, the stages to
mark stale (the stage, and every stage the forward answer lists under the current
edges and under the candidate's, each once). It then writes in one
`StageStateWriter::Batch` (SDS 03 §3.10a): for a new stage the stage row (which
gives the id, so the graph and staleness edges are derived again with it), the
written layers and every stage's dependency rows; for a changed redeclaration the
stale flags, the record, the written layers and every stage's dependency rows; for
an identical one, in a writable workspace only, the written layers and every
stage's dependency rows. After the commit it swaps in what it computed: the
definitions (the replaced one retired), the unreadable set, the pins, the graph,
the staleness edges and the unresolved names. The swap cannot throw, because
everything it needs is allocated before the commit. If anything throws before
the commit returns, the batch rolls back and the registry is as it was, so a
failed declare changes nothing in the store or in memory: a new stage leaves no
row, and a changed one keeps its old record, flags and rows. In a read-only
workspace no batch opens, and a new or changed declaration is refused by its first
write with `IoError`, as before. A store written before declares were one
transaction can still hold partial rows, which is why every declare still rewrites
every stage's rows.

**A refresh needs no snapshot of its own.** `restore` reads each stage's
configuration before any dependency row. With `declare` atomic, a commit landing
during a restore can pair only an old configuration with new rows; that
configuration differs from the one the writer now holds, so the next query sees
the change and restores again, reading both new. A restore that straddles a
commit can so hold a mixed state for one query at most; the next query converges
to the new state, and once the redeclaration has committed, reader and writer hold
the same pins. A single read snapshot for restore is not needed and is not added. `markStale`, `clearStale` and
`StageRunner`'s writes keep their separate commits.

`dependencyCount`, `dependencyAt`, `isExplicitDependency`,
`isRunnable` and `runBlocker` all read the registry's one in-memory graph; only the status and stale
flag of each dependency come from storage. Restore writes nothing.

**A read-only registry follows a live writer (UR-OBS-1).** An observer opens
with `openReadOnly` while the script process keeps declaring, so the graph
restored at open goes out of date while `count`, `at` and `configuration`,
which read the `stages` table directly, do not. Before `declare`,
`dependencyCount`, `dependencyAt`, `isExplicitDependency`, `isRunnable` and
`definition` answer, a read-only registry compares the stored stage count and
each stage's stored configuration with those it last restored; every declare
or redeclare changes one of them. When either differs it restores again, under
its mutex, building aside and swapping in, so a failure leaves the previous
state. Storage offers no cheaper change signal through its API. Stages are
never removed, so a stored count below the one restored means the store
cannot be read (it is closed), also when it closes between the comparison and
the restore: a restore that reads fewer stages than it holds keeps the snapshot, and
the registry then answers from what it last
read. A definition a refresh replaces is kept for the life of the registry,
so a reference from `definition()` never dangles. The writer registry is the
only writer, so it never re-reads.

## 4.4 Stage runner — `workspace/stage_runner.hpp`

```cpp
class StageRunner {
public:
    StageRunner(Workspace&, StageId);
    ~StageRunner();

    StageRunner& progress(ProgressObserver*);          // nullptr = none
    StageRunner& cancellation(const CancellationToken&);

    /// Runs the stage to completion. Throws StageError on failure, naming the
    /// stage and, for a tile-level fault, the tile.
    void run();

    bool    isRerun() const noexcept;
    int64_t objectsWritten() const noexcept;
    int64_t edgesAsserted() const noexcept;
    int64_t derivedEdges() const noexcept;   // the derived-from share of the above
    int64_t truncatedObjects() const noexcept;
    int64_t droppedPixels() const noexcept;
    int64_t removedObjects() const noexcept;   // what a refinement counted (SDS 05, 5.5)
    int64_t keptWholeObjects() const noexcept;
    int64_t oversizeObjects() const noexcept;
    int64_t objectsImported() const noexcept;    // an import stage's; else 0
    int64_t labelsRegistered() const noexcept;
    int64_t featuresSkipped() const noexcept;
    int64_t objectsAnnotated() const noexcept;   // an object stage's; else 0
    int64_t objectsSkipped() const noexcept;
};
```

**Thread-safety:** ThreadConfined; one runner at a time per workspace.
**Requirements:** UR-STG-3, UR-STG-5, UR-STG-6, UR-STG-7, UR-STG-10, UR-EXE-1,
UR-EXE-4, UR-EXE-5, UR-EXE-10, UR-RES-19, UR-RES-20, UR-RES-21, UR-SEG-11,
UR-SEG-14, UR-STG-14.

`run()` binds the definition's layer restriction to a mask source, constructs
a `Pipeline` from the definition's `PipelineSpec`, binds the stage's declared
layers and auxiliary rasters, and validates, all at the gate, before anything
is written. Only then does it prepare a re-run, wire the workspace's writers as
the sinks, and execute eagerly across the tile grid:

```cpp
PipelineSpec spec = def.pipeline();
LayerRegistry& layers = ws_.layers();

// ---- at the gate: build, bind and validate; nothing here writes ----
TileMaskSourcePtr mask;                            // null when unrestricted
if (def.hasLayerRestriction()) {                   // the one thing a spec
    LayerId src = def.layerRestriction();          // cannot express alone
    int32_t srcLevel = layers.coarsestAnalysisLevel(src);
    double  halfStep = srcLevel == 0          // level 0: the edges are exact
        ? 0.0 : LevelSelector(ws_.scene()).scaleOfLevel(srcLevel) / 2.0;
    mask = makeLayerMaskSource(ws_.store()->objects(), src, halfStep);
}

std::vector<std::shared_ptr<ObjectSource>> filtered;   // one per binding
std::vector<TileRasterSourcePtr> aux;              // coarse-to-fine inputs
for (int32_t i = 0; i < def.rasterLayerCount(); ++i) {
    ObjectSource* from = &ws_.store()->objects();
    if (filtersBeyondItsLayer(def.rasterQueryAt(i))) {   // a query-bound binding
        filtered.push_back(makeFilteredObjectSource(*from, def.rasterQueryAt(i)));
        from = filtered.back().get();              // (1.9)
    } else {
        filtered.push_back(nullptr);
    }
    aux.push_back(makeLayerRasterSource(*from, def.rasterLayerAt(i),
                                        def.rasterContentAt(i)));
}

std::vector<TileRasterSourcePtr> stored;           // persisted rasters (3.8)
for (int32_t i = 0; i < def.readRasterCount(); ++i)
    stored.push_back(ws_.store()->rasters().sourceFor(def.readRasterAt(i)));

Pipeline p(ws_.scene(), ws_.scratchConfiguration(), spec);   // scratch inside
p.memoryBudget(ws_.memoryBudget())                           // the workspace
 .stageName(def.name())                                     // progress, errors
 .maskSource(mask.get());                        // null when unrestricted
for (int32_t i = 0; i < def.writtenLayerCount(); ++i)
    p.bindLayer(layers.name(def.writtenLayerAt(i)), def.writtenLayerAt(i));
for (int32_t i = 0; i < def.rasterLayerCount(); ++i)             // coarse-to-
    p.auxiliaryRaster(def.rasterBindingAt(i), aux[i].get(),      // fine (5.5),
                      def.rasterLayerAt(i));                     // with its layer
for (int32_t i = 0; i < def.readRasterCount(); ++i)              // stored
    p.auxiliaryRaster(def.readRasterBindingAt(i),                // rasters
                      stored[i].get());                          // (3.8)
p.validate();                                      // a refusal: nothing changed
checkProvenanceLayers(prepared);                   // the layer kinds, below

// ---- the run: re-run preparation (below), then the writers ----
auto sink  = ws_.store()->objects().writerForStage(id_);
auto edges = ws_.store()->edges().writerForStage(id_);
auto notes = ws_.store()->annotations().writerForStage(id_);   // 3.7

RasterWriterPtr pixels;                            // null unless declared
if (def.writesAnyRaster())                                       // 3.8
    pixels = ws_.store()->rasters().writerForStage(id_, def.writtenRaster());

p.edgeSink(edges.get())                                      // UR-RES-5
 .annotationSink(notes.get())                                // 3.7
 .rasterSink(pixels.get());                        // null unless declared

p.runInto(*sink, progress_, cancel_);

sink->flush();        // endpoints first
edges->flush();       // then the edges naming them (3.6)
notes->flush();       // then the annotations naming them (3.7)
if (pixels) pixels->flush();   // last: builds the pyramid and publishes (3.8)

for (int32_t i = 0; i < def.writtenLayerCount(); ++i)   // on success only
    layers.recordAnalysisLevel(def.writtenLayerAt(i), p.analysisLevel());

ws_.store()->stageStateWriter().setStatus(id_, StageStatus::Complete);
ws_.stages().clearStale(id_);                          // current again
```

The raster flush is last and is the one that is not cheap: it builds the
pyramid down from the analysis level and only then commits the row that makes
the raster readable. A stage that fails before it leaves a declared,
unpopulated raster — a legal state — rather than a half-written one
(`03-storage.md` 3.8).

**Flush order is the same argument three times.** Objects commit first
because edges and annotations both reference them by identifier, and a batch
that named an object not yet in the store would break the foreign key that
`assertParent` and `assertLabel` are validated against. Annotations go last
rather than beside the edges for no deeper reason than that nothing references
*them*; the ordering between the two is free, and fixing it costs nothing and
removes a question.

The analysis level is recorded against each written layer **on success only**,
and after the flushes — a stage that fails has written no geometry and must not
coarsen a layer's stated precision. The level `LayerRegistry` records is the
maximum ever recorded, and discards do not lower it, so re-running this stage
at a finer level does not improve the recorded figure (`03-storage.md` 3.3).
Erring coarse is the safe side: a consumer that dilates by the recorded level
over-includes rather than missing objects.

**Filtered sources, and the layer kinds of a derived-from edge.** A binding
declared with a query (4.2) gets its raster from `makeFilteredObjectSource`
(`01-core.md` 1.9) over the store's objects, owned by the prepared run beside
the raster that borrows it; a binding declared with a layer alone, or with a
query that filters nothing beyond it, is built exactly as before, so no existing
stage changes. The runner also passes `rasterLayerAt(i)` to
`Pipeline::auxiliaryRaster`, so the pipeline knows which layer each binding
draws (`05-pipeline.md` 5.5), which is what a producer's provenance tags refer
to.

When a stage's operation names a provenance binding
(`Operation::provenanceBinding()`, `05-pipeline.md` 5.1) and tags its objects,
the run asserts, per stored tagged object, the edge the operation's
`provenanceEdge()` names (`05-pipeline.md` 5.5): by default a derived-from edge,
which storage accepts only from an object of a semantic layer other than the
pixel layer to an object of an undropped primitive layer (`03-storage.md` 3.6);
for `EmitEdge::Contains`, a parent edge with the tagged object as child, which
storage accepts only between two semantic layers where the parent's is a proper
ancestor of the child's; for `EmitEdge::NoEdge`, none.
The edges are asserted at the end of the run, so a stage storage would refuse
late is refused at the gate instead, in `prepare()` after `validate()` and
before anything is written: the runner maps the binding to its layer through
the definition and throws `InvalidArgumentError`, naming the stage, the
operation and the binding, when the binding is not one of the stage's layer
rasters (`validate()` checks that only with an edge sink bound, and the runner
binds its `EdgeWriter` after the gate; the text is `stage "<stage>": operation
"<operation>" tags objects with binding "<binding>", which is not a layer
raster`, whatever the edge), and otherwise judges the edge kind, naming the operation,
the binding, the provenance layer and the operation's target layer (the run
plan's, which `validate()` resolved):

- **`DerivedFrom`:** the provenance layer must be primitive and not dropped
  ("the provenance layer is not an undropped primitive layer, so its
  derived-from edges cannot be stored"), and the target layer semantic and not
  the pixel layer ("is not a semantic layer, so its derived-from edges cannot
  be stored").
- **`Contains`:** the provenance layer must be semantic, not the pixel layer
  and not dropped ("the tagged layer is not an undropped semantic layer, so its
  parent edges cannot be stored"), the target layer semantic and not the pixel
  layer ("is not a semantic layer, so its parent edges cannot be stored"), and
  the target layer a proper ancestor of the provenance layer ("is not a proper
  ancestor of layer ..., so its parent edges cannot be stored"), the checks
  `EdgeWriter::assertParent` makes. A cell layer is therefore declared above
  the nucleus layer.
- **`NoEdge`:** nothing beyond the binding being a layer raster; no edge is
  stored.

What the stage's other producers write is not judged: a primitive layer another
operation writes stores no derived-from edges. The check lives here and not in
`Pipeline::validate()` because the pipeline module has no layer kinds (a
`LayerId` carries none) and the runner holds the `LayerRegistry`. An operation
that switches tagging off through its `derivedFromEdges` parameter (false) is
not checked and may refine a semantic layer without lineage (`segment.expand_cells`
with `containsEdges` false still names its binding and is checked as `NoEdge`);
with no edge sink
(a `Pipeline` built directly) nothing is recorded and nothing checked, and one
with an edge sink keeps storage's refusal at the flush.

**What success records, in this order, after the flushes:** the analysis level
of each written layer, then the counters, then `setStatus(Complete)`, then
`StageRegistry::clearStale(id)`. The level goes first because a stage is
`Complete` only once everything it claims is recorded, and the stale flag is
cleared last because a stage that is `Complete` and still flagged is the
conservative state, while one cleared before it is `Complete` would be the
dangerous one.

**The counters.** `objectsWritten()` and `edgesAsserted()` are the
`emittedCount()` of the run's `ObjectWriter` and the `assertedCount()` of its
`EdgeWriter`, read after the flushes, so they count what was committed. Both
are 0 before `run()` and after a failed or cancelled run. `derivedEdges()` is the
pipeline's `provenanceEdgeCount()` (`05-pipeline.md` 5.5), the derived-from
edges asserted for tagged objects, a part of `edgesAsserted()` (the parent
edges of `Contains` tags count in `edgesAsserted()` only); it is 0 before
`run()` and after a failed or cancelled run, and each run reports its own. `truncatedObjects()` is the
pipeline's `truncatedObjectCount()` (SDS 05, 5.5), the objects operations dropped
as truncated, read after the run; it is 0 before `run()` and after a failed or cancelled run,
and each run reports its own count. It counts dropped tile views, not distinct
objects: each truncated object counts at least once, one dropped in several
tiles' views counts once per view, and the figure depends on the tile size; 0
means nothing was dropped. `droppedPixels()` is the pipeline's
`droppedPixelCount()` (SDS 05, 5.5), the pixels operations left out of every
object because no marker reaches them (`segment.watershed` with
`unreachedForeground` `"Drop"`, SDS 06 6.7), read after the run on the same
terms: 0 before `run()` and after a failed or cancelled run, and each run reports its own
count. `removedObjects()`, `keptWholeObjects()` and `oversizeObjects()` are
the pipeline's `removedObjectCount()`, `keptWholeObjectCount()` and
`oversizeObjectCount()` (SDS 05, 5.5), what a `segment.refine_objects` stage
removed, left whole and found oversize (SDS 06 6.10), read on the same terms:
0 before `run()` and after a failed or cancelled run, each run its own; each object counted
once, by the tile owning its first pixel inside the restriction, so the
figures do not depend on the tile size. The dropped-pixel count's unit is a pixel of the stage's analysis level inside the stage's
restriction, each counted once by the tile that owns it, so unlike
`truncatedObjects()` it does not depend on the tile size; 0 means nothing was
dropped.

**The restriction is resolved per tile, never whole.** `makeLayerMaskSource`
(`01-core.md` 1.9) hands the pipeline an object that answers one tile at a
time: query the source layer for the objects covering this tile, rasterise
them, widen by the source layer's half-step. Nothing about the restriction is
computed here, and no representation of the whole restricted region ever
exists.

An earlier draft did compute one, eagerly, as a polygon:
`spec.restrictToPolygon(dilate(unionOfLayer(ws_, src), halfStep))`. That works
for `tissue`, which unions to two or three rings. It does not survive
`restrictToLayer(cells)`, which unions to ten million disjoint rings — several
GB of geometry built before the first tile is read, against a 2 GB ceiling,
and then a point-in-polygon test against all of it per emitted object. The
union function it called, `unionOfLayer`, was never declared in any document,
which was the signal that the case had not been thought through. It is not
needed and does not exist. `core::dilate(Polygon, double)` was its only other
caller and is gone too (`01-core.md` 1.3).

**Layer binding.** At the gate, under the run slot and before anything is
written, the stage's bound pipeline is validated, so binding errors arrive
before any write. The check is the pipeline's alone (`Pipeline::validate()`,
5.5): for every operation that produces objects, its `targetLayer`, when present
and non-empty, must name one of the bound (that is, the stage's written) layers;
when absent or empty, exactly one layer must be bound; a non-string
`targetLayer` is refused, and so are two operations targeting one layer.
Raster-only operations are not consulted. A failure is raised as a `StageError`
naming the stage (`ErrorContext::stageName`), with the pipeline's error, which
names the operation and the layer, as its `cause`, and the operation name copied
when the original carries one. The stage is left as it was: no status change,
no discard, no stale marking. The runner keeps no copy of the resolution, so
the two cannot disagree.

**A measuring stage must annotate a layer.** `measure.intensity`,
`measure.texture` and `measure.spots` (`06-algorithm.md` 6.8) assert on the objects of the layer their
raster was bound from, and have no parameter that names a layer. A stage that uses
one of them declares that layer with `annotatesLayer` as well as
`readsLayerAsRaster`: the declaration is what records which stages annotated a
layer, and `describeWorkspace` lists asserted names by it. A stage that uses such an operation and declares no annotated layer is
refused at the gate, naming the stage and the operation. The gate recognises such an
operation by its catalog entry: it produces no objects and has a raster binding
parameter named `objects`. Whether the annotated layer is the measured one is not
checked.

**The mask source outlives the run.** `makeLayerMaskSource` borrows the object
store, and the `Pipeline` borrows the mask source, so the runner holds it in
`run()`'s scope across `runInto`. The half-step comes from
`coarsestAnalysisLevel(src)`, which is 0 for a layer written only at full
resolution; a stage that was never run contributes no level, and in that case
the stage is not runnable anyway, as its dependency is incomplete.

**The mask over-includes, never under-includes.** A layer analysed at level 4
has a boundary good to ±16 level-0 pixels (`03-storage.md` 3.3), so masking to
its geometry verbatim would silently drop objects that genuinely lie inside the
region — a nucleus 5 px inside true tissue can fall outside a staircase
boundary with 16-pixel treads. Two things now make the error one-sided, where
polygon dilation used to be the only one:

- The fill rule sets any pixel the geometry touches at all (`01-core.md` 1.17),
  so the mask is conservative to within one level pixel for free. This is the
  whole margin for a `cells` layer written at level 0, where the half-step is 0
  and the old polygon dilation did **nothing** — the case that most needed a
  margin was the case that got none.
- `dilateMask` adds `ceil(halfStep / levelScale)` level pixels on top, which is
  what covers a coarse source layer's staircase.

Over-inclusion is the cheaper error by a wide margin. An extra object at the
margin is visible, measurable and removable downstream; an object never
computed leaves no trace that anything is missing, and the count is simply
wrong with nothing to indicate it.

Note what this means for UR-STG-3's acceptance criterion in the multi-level
case: "produces no objects outside those regions" is satisfied against the
**dilated** mask, which is the region the stage was actually restricted to. A
test asserting against the undilated geometry would fail by design, and should
assert the one-sided property instead — no object of the restricted stage lies
outside the dilated region, and none that lies inside the undilated region is
missing.

Both writers are obtained for `id_` and neither takes a stage per call, so
nothing this stage writes can be attributed to another — the property
`discardStage` and `discardEdgesOfStage` rely on when a re-run replaces this
stage's output (3.5, 3.6, UR-STG-6).

The flush order is not incidental. An edge may name an object still sitting in
an unflushed object batch, so `EdgeWriter::flush` verifies its endpoints exist
and throws if one does not; flushing the objects first is what makes that check
pass for edges the stage legitimately asserted. Getting it backwards surfaces as
a `InvalidArgumentError` at the end of an otherwise complete run, which is
recoverable but wasteful, and the failure path then discards the stage exactly
as any other fault does.

Operation resolution, type and arity checking, and target-layer resolution all
happen inside `Pipeline::validate()` (5.5), which the runner calls at the gate
on the stage's fully bound pipeline, so that any definition error (an
unregistered operation, a binding error, a bad auxiliary binding) names the
stage and is refused before anything is written. The runner's remaining job is
the stage's own: gating on dependencies and staleness, discarding prior output
on re-run, recording state, and handling failure.

What validation at the gate does not see is the sinks: `validate()` does not
consult them, and the raster writer is obtained only after the re-run
preparation, because `RasterRegistry::writerForStage` creates the raster's
directory (3.8). The gate therefore makes the one refusal of that writer that
needs only reads itself (case 4 below: a raster another stage populated). What
remains inside the run, recorded `Failed`, is a second live writer of the
raster, a populated row whose file is missing (writerForStage still refuses it),
and a chain whose output the raster cannot take: `Pipeline` does not expose the
plan's output type, so that check is a follow-up. The object, edge and
annotation writers write nothing until given something.

**Gating comes before anything is written.** `run()` first throws `IoError`
when the workspace is read-only; that check needs no run slot. It then throws
`StageError`, with the stage's name in `ErrorContext.stageName` and in the
message, in six cases, checked in this order:

1. another `StageRunner` of the same workspace is inside `run()`;
2. the stage's record is unreadable (`StageRegistry::isUnreadable`);
3. a `dependsOn` name is unresolved, the stage not being declared yet
   (`unresolvedDependencyCount`): the message names the first missing stage;
4. a dependency is not `Complete`, or is stale: the message names the first
   such dependency in `dependencyAt` order;

   Cases 2 to 4 come from one `StageRegistry::runBlocker` call, under one hold
   of the registry mutex, so a declaration on another thread cannot land
   between a count and its accessor (PR #17 review);
5. the stage writes a raster that another stage populated
   (`RasterRegistry::isPopulated` and `writerStage`, reads only): the message
   names the raster and that stage, which alone may write it until it is
   discarded (ruling S47);
6. the stage's bound pipeline cannot be built (an auxiliary source that cannot
   be opened, say) or fails `Pipeline::validate()` (the layer binding below
   among others): the `cause` is the original error, the pipeline's naming the
   operation and the layer, and `ErrorContext.operationName` is copied when the
   original carries it (`validate()` sets it on every refusal of one operation).
   For an import stage this case is the check of its file ("Import stages" below):
   a file that is missing, cannot be opened or cannot be parsed; under
   `ImportPolicy::Strict`, a label the vocabulary lacks, whether a GeoJSON
   classification or a label mask's `labelValue`; or an unusable label mask.
   For an object stage it is the check of its rule ("Object stages" below).

The cancellation token is checked after these refusals, before the preparations
of case 6, and again after them. A token found cancelled at either check, or by
the GeoJSON file check while it reads, ends `run()` with a `CancelledError` and
nothing changed, for every kind of stage. A preparation that fails is reported as
its refusal. A cancellation that arrives after the last check ends the run as a
cancelled one (UR-STG-5, UR-EXE-10).

An error of the reads the gate makes (the stage's status, its record, its
dependencies, on a closed workspace say) is raised the same way, as a
`StageError` naming the stage with the original as its `cause`, so every error
leaving `run()` but `std::bad_alloc` names the stage.

A stale stage whose dependencies are current is runnable: re-running it is how
it becomes current. The first case is a run slot, a `std::atomic<bool>` in
`Workspace::Impl` taken by a RAII holder (`workspace/detail/run_slot.hpp`) for
the length of `run()` and released on every path out of it, so a second runner
fails fast instead of interleaving two runs' writers. The slot is taken before
the dependency check, so a re-run of a dependency cannot slip in between the
check and this run. Every refusal leaves the stage exactly as it was: no
status change, no discard, no stale marking. The messages name the stage, the
dependency and the operation, and for an import stage its file; the runner adds
no slide path to any message,
and a `StageError` that wraps another error carries the original's text
unchanged in its `cause` (UR-STG-10).

`isRerun()` is true when the stage's status at the start of the last `run()`
was not `Pending`: `Complete`, `Failed`, `Cancelled`, or `Running`. It is read first thing in
`run()`, so a refused run updates it too, and again once the run slot is held;
before any `run()` it answers for the status at construction. `Running` is what a process that
died mid-run leaves behind, and because the workspace has a single writer lock
no live process can own it.

**Layer binding** is where UR-STG-10's "each stage shall declare the layers it
writes" becomes enforceable rather than documentary:

1. For every layer in `writesLayer()`, the runner calls
   `Pipeline::bindLayer(registry.name(id), id)` (5.5), giving the pipeline the
   only name-to-`LayerId` mapping it will have.
2. For every **object-producing** operation — one that declares it emits
   objects — `Pipeline::validate()` reads the `targetLayer` string from its
   parameters. A non-empty name that is not among the bound layers is refused,
   and the runner raises it as a `StageError` naming the stage, with the
   pipeline's message naming the operation and the layer — so a stage that
   declares `nuclei` and runs an operation targeting `cells` is refused at the
   gate, before anything is written, not after an hour of tiles.
3. An empty or absent name on such an operation resolves to the single bound
   layer. Where the stage bound none, or more than one, `validate()` refuses
   instead of choosing — a stage emitting cells and nuclei in one pass must say
   which operation writes which.

Raster-only operations are not consulted, and a stage whose chain produces no
objects may legally declare no layer at all. All three steps run at the gate
(case 5 above): step 1 when the runner binds its `Pipeline`, steps 2 and 3 in
the `validate()` that follows, together with every other check `validate()`
makes, an unregistered operation's among them.

**The stage name travels with the run.** `StageRunner` passes `def.name()` to
`Pipeline::stageName` (5.5), so the `stageName` of every `onProgress` call and
the stage in every `TileError`'s context are the stage's own, which is what lets
the `StageError` it raises name the stage and the tile (UR-EXE-5).

**Whole-level chains need nothing here.** When the chain contains a
`WholeLevel` operation, `Pipeline::validate()` (5.5) lays the run out as a
single tile and checks the level against the memory budget before any pixel is
read. A level that does not fit surfaces as an `InvalidArgumentError` from
`p.validate()` at the gate, which the runner raises as a `StageError` refusal:
the stage has written nothing and is left as it was.

The same `validate()` covers the direct-pipeline path, where no stage performed
step 1: an operation whose target resolves to nothing is refused there too.

That a stage cannot write an undeclared layer is therefore checked twice, in
two modules: by the pipeline against the stage's bound layers, and in `storage`
at `emit` time against the registry (`03-storage.md` 3.3). The second is the
invariant — it holds for GeoJSON import and any future writer — and the first
exists to make the failure arrive before the work does.

**On failure or cancellation** the stage is recorded `Failed`, or `Cancelled`
for a `CancelledError`, its objects,
edges, annotations and raster are discarded, and a `StageDiscarded` event is
appended by each discard. The workspace is left in its prior consistent state
and no partial objects are visible to later stages (UR-STG-5). An observer that
had opted into in-flight objects sees the discard event and retracts them
(UR-OBS-4). The exceptions the run can raise, from the re-run preparation, the
tile run or the flushes, leave `run()` as follows (the gate's validation maps
them the same way, but records nothing, as it has changed nothing):

- `CancelledError` is re-thrown as a `CancelledError` carrying the stage name
  (UR-EXE-4).
- A `StageError` whose `stageName` is this stage passes through unchanged: it
  already names its stage. One naming another stage (for instance a nested
  runner's refusal, should it arrive unwrapped) is wrapped like any other
  `ProcessorError`, so the error leaving `run()` always names this stage. The
  gate's own refusals never reach this path; they leave the stage as it was.
- `std::bad_alloc` is re-thrown unchanged (C-6).
- Every other `ProcessorError` becomes a `StageError` with `stageName` the
  stage and `cause` the original's `what()`; the original's operation name and
  tile (`hasTile`, `tileX`, `tileY`) are copied when it has them, so a tile
  fault reads "stage nuclei, operation, tile (X, Y)" (UR-EXE-5). What is copied
  is left out of the `cause` text, so `what()` names the operation and tile once
  (PR #17 review).
- An exception that is not a `ProcessorError` is translated as `error.hpp`'s
  exception stance (C-6) requires: `std::system_error` (with
  `std::filesystem::filesystem_error`) and `std::ios_base::failure` become
  `IoError`, any other `std::exception` becomes `InternalError`, each with
  `stageName` the stage and `cause` the original's `what()`; an exception of a
  type that is not a `std::exception` becomes an `InternalError` naming the
  stage, with no cause.

Before any of these leaves `run()` the runner records the failure, best effort:
it abandons the raster writer (dropping it, which abandons its unflushed tiles;
the writers of objects, edges and annotations are already gone by then, and
flush what they hold as they are destroyed, which is why the discards come
after), runs the four discards, sets the counters to `{}`, and sets the stage
`Failed` or `Cancelled` with its outcome. Each step is tried
whatever the one before did. A step that itself throws is logged at `Error`,
naming the stage, and the original exception is the one that propagates: a
failure while recording a failure never replaces the failure being reported.
The analysis level is never recorded on failure, and the run slot is released
on every path, so a later `run()` of a runnable stage proceeds.
The re-run preparation below is inside the same guarded region: a failure of
`setStatus(Running)` or of a discard is recorded and raised like any other, so a
stage never stays `Complete` with part of its output gone. The runner adds no
slide path to the messages it builds; a wrapped error's `cause` carries the
original error's text unchanged. If `setStatus(Complete)` or `clearStale` throws after the analysis
level was recorded, the level stays recorded while the stage is `Failed`; the
level is the coarsest any writer used, so keeping it errs on the side of the coarser precision.

**On re-run** — `isRerun()` true — the objects the stage previously wrote, the
edges it previously asserted and the annotations it previously made are all
replaced, not duplicated (UR-STG-6). The order is fixed:

1. call `StageRegistry::markAffectedStale` on this stage: every stage the staleness
   graph reaches from it (4.5) is marked stale, whatever this run's outcome,
   because its inputs are about to be replaced; it is one locking public call
   of the registry and the runner is outside it, so there is no re-entrancy;
2. set the stage `Running`;
3. only then discard the prior output with `discardStage`,
   `discardEdgesOfStage`, `discardAnnotationsOfStage` and
   `discardRasterOfStage`.

The order makes the preparation crash-safe. A crash after step 1 leaves the
stage `Complete` with its output intact and its dependents merely stale, which
a re-run of them fixes; a crash after step 2 or during step 3 leaves the stage
`Running`, which the next run treats as a re-run. No point leaves the stage
`Complete` with part of its output gone, or its dependents looking current.
`isRerun()` is decided before step 1. All three steps sit inside the run's guarded
region, so a failure in any of them is recorded as above.

**A stage may read the raster it writes** (`readsRaster` and `writesRaster`
naming one raster); the declaration is legal. The gate opened that raster's
source on its prior file, which a re-run must neither read (the re-run would
see its own earlier output, and two runs over the same input would differ,
against UR-STG-6) nor hold open while step 3 deletes the file (on Windows the
delete would fail). So on a re-run, just before step 3, the runner unbinds and
drops each such source, and after step 3 re-acquires it with
`RasterRegistry::sourceFor` and binds it again: it then reads the raster as it
is after the discard, unpopulated, so as zero. Rebinding resets the pipeline's
plan, and `runInto` validates again.

A stage left `Running` by a dead process is a re-run too (decision 2), so what
that process had flushed is discarded and the next run ends with exactly the
objects of a clean run. A dependent made stale here is refused (`StageError`
naming the dependency) until the dependency completes again; it then runs, and
`clearStale` makes it current.

The discards are separate calls against separate tables because they delete by
different ownership: the first takes this stage's objects *and* every
annotation any stage hung on them, while the third takes this stage's claims
about objects it does not own and leaves those objects untouched. Objects
written by other stages are untouched, including objects this stage had
attached: re-running a `cells` stage that had attached existing nuclei leaves
those nuclei unchanged, and leaves them unattached until the re-run asserts its
edges. Because identifiers derive from geometry (decision 8), a re-run over
unchanged input reproduces the same identifiers, so the replacement is exact.

**On resumability** — v1 resumes only at stage granularity, but execution is
structured around a resumable unit of work: the runner passes everything
through `Pipeline::runInto`, whose unit is the tile, and keeps no per-tile state
of its own in v1 (UR-STG-7). The stage record reserves representation for
per-tile completion, and no signature here would need to change to add
tile-level checkpointing; `run()` would consult the reserved per-tile state and
skip completed units. No schema is added for it now.

Cancellation takes effect promptly, at the next tile boundary, and leaves the
workspace in the state UR-STG-5 requires.

### Import stages (UR-RES-20, UR-RES-21)

A stage declared with `importsFile` (4.2) runs under the same gate, the same
re-run preparation and the same recording of success, failure and cancellation as
a tile stage. Only what stands between them differs.

**The order of an import run.**

1. The refusals of the gate, in their order. The last one checks the file. For
   GeoJSON it opens the file and walks it once, read-only
   (`GeoJsonImporter::validate`, `03-storage.md` 3.11): a directory, a parse
   error and, under `Strict`, a label the vocabulary lacks are refused. For a
   label mask it opens the image, checks it, builds and validates the pipeline
   that traces it and, under `Strict`, checks every declared label: a wrong
   type, channel count or size and a label the vocabulary lacks are refused. A
   refusal is a `StageError` naming the stage and the path. It changes nothing:
   the status stays as it was, and so do the objects of an earlier import.
2. The re-run preparation (above): dependents stale, `Running`, the discards. This
   order, the file before the discards, is why a mistyped path never costs the
   objects already imported.
3. The import.
4. The counters, `Complete` and the cleared stale flag.

A failure or cancellation from step 2 on discards what the import stored and
records `Failed` or `Cancelled`. Its message names the file. A file that does not
parse refuses the run in step 1, before any discard. Only a file changed since
that check, mask pixels that cannot be read, a writer fault, an object the store
refuses or an anchor collision fails the stage in step 3, after the earlier
objects are gone.

**GeoJSON.** `GeoJsonImporter` (`03-storage.md` 3.11) reads the file into the
written layer in place of a pipeline. The stage's policy is stored as the
vocabulary's for the length of the import, only where the two differ, and the
previous one is restored however the import ends. The layer records no analysis
level, because imported geometry is at level 0.

**Label mask.** Scene 0 of the file is read through SlideIO. The mask must have

- one channel,
- samples of type `Int32` or a narrower integer type, and
- exactly the size of one level of the slide, which becomes the analysis level of
  the run and of the layer. The refusal lists the levels' sizes. Nothing is
  resampled.

The runner binds the mask as the raster `mask` through `makeSceneRasterSource`
(`masks`, `08-class-diagrams.md` D.8.1) and runs this pipeline over it, with the
stage's written layer as target:

```
pixel.from_auxiliary { auxiliaryName: "mask", plane: 0, outputType: <the mask's> }
segment.contours     { valueMode: "Distinct", valueMeasurement: "maskValue" }
```

The first operation reads no scene input, so no slide pixel is decoded
(`05-pipeline.md` 5.5). Each 4-connected region of one non-zero value becomes one
object, whatever the tile size, with the value as its measurement `maskValue`.
After the objects are flushed the stage asserts the label of each `labelValue` on
its own objects of that value. Objects of other values stay unlabelled. A label
`Strict` does not accept is refused at the gate, whether or not the mask holds its
value, and the stage's status is unchanged. Under `Permissive` the labels are
registered before the mask is traced.

SlideIO opens no TIFF of `UInt32` or 64-bit integers, so such a mask is refused as
a file that cannot be opened. `Byte`, `Int8`, `UInt16`, `Int16` and `Int32` masks
work. The runner's own refusal of 64-bit samples is for a driver that reports
them.

**What an import leaves behind.**

- A label registered under `ImportPolicy::Permissive` stays in the vocabulary when
  the run then fails or is cancelled. Labels are never removed, and another stage
  may already use it.
- A process that dies during a GeoJSON import leaves the stage's policy in force
  as the store's, because the restore never ran. The next import stage sets and
  restores its own; a caller who uses `GeoJsonImporter` directly should set the
  policy.
- The provenance record a GeoJSON file carries is not stored: it may describe
  another slide. The store keeps the path, in the stage record, and the counts.
  Keeping the file's provenance is a follow-up.

**The dependency on `masks`.** `makeSceneRasterSource` is the one thing the
workspace takes from `masks`. It is resolved inside the engine library, and
`masks` does not depend on `workspace`, so there is no cycle. `segment.contours`
and `pixel.from_auxiliary` are reached by name through the catalog, as every
operation is, so the workspace still does not link `algorithm`.

### Object stages (UR-STG-14)

A stage declared with `selectsObjects` and `objectRule` (4.2) runs an
`ObjectRule` (`05-pipeline.md`) over stored objects. It has the same gate, re-run
preparation and recording of success, failure and cancellation as a tile stage. It
builds no pipeline and reads no pixel.

**The gate.** In place of the pipeline's checks (case 6 above), in this order:

1. the selection's layer exists and is semantic (`declare` checked it too);
2. `OperationCatalog::createRule` creates the rule from its name and parameters. A
   name no rule has is refused, and the text says so when it is an operation's;
3. a label the selection filters on is one the vocabulary recognises
   (`VocabularyRegistry::isRecognised`). `declare` already refuses a label the
   store does not hold, so this case is a standard label a newer library wrote;
4. `ObjectRule::validate(context, view)` accepts the workspace and the stage's
   declaration. A rule whose parameter names a layer or a stage checks here that
   the stage declares it with `readsLayer` or `dependsOn`, so the staleness graph
   is never narrower than what the rule reads.

Between cases 3 and 4 the gate compares the stage's declaration with the rule's
factory (`OperationCatalog::ruleWritesRaster`), in this order:

- a stage that declares a raster for a rule that writes none is refused:
  `writes raster "r", which object.<rule> does not write`;
- a rule that writes a raster in a stage that declares none is refused:
  `object.density writes a raster, which the stage does not declare with
  writesRaster`;
- a declared raster of another sample type or plane count is refused:
  `raster "r" is Int32 with 1 plane; object.density writes Float64 with 1 plane`.

For a pipeline file, `SlideRun` makes the same comparison first, in its step 1 (SDS 09).

Case 5 above, a raster that another stage populated, applies to an object stage too.

An `InvalidArgumentError` of cases 2 and 4, or of the raster comparison, becomes a
`StageError` whose message is `stage "<name>" cannot run: ` and the error's own text,
for example `stage "flag" cannot run: parameter 'source' names stage "x", which the
stage does not declare with dependsOn`. A refusal changes nothing: the status, the
earlier annotations and the vocabulary stay as they were.

**The run.** After the re-run preparation, which removes the annotations, the parent
edges and the raster the stage wrote before and leaves the objects:

1. the stage's `EdgeWriter` is bound to the context, and so is the sink of its
   `RasterWriter` when the stage writes a raster, then `rule.prepare(context,
   selection)` runs, once. The rule registers its labels here;
2. one cursor over the selection, objects of `Complete` stages only, and
   `rule.apply(view, writer)` for each object, with the stage's
   `AnnotationWriter` as the sink;
3. `rule.finish(context)`, once. A rule that writes a raster hands its tiles to
   `context.raster()` here. The runner then checks the cancellation token again, so a
   cancellation that the rule finished too late to see still cancels the stage;
4. the annotation writer's flush, then the edge writer's, then the raster writer's,
   so the raster is published last, as for a tile stage. Then the counters, in which
   `edgesAsserted` is the edge writer's `assertedCount()`, and `Complete`.

A run that fails or is cancelled, in `finish` included, abandons the raster writer and
leaves the raster unpopulated, so its readers see zero. The previous raster was
discarded before the pass, so a `Failed` stage has none. Only a refusal at the gate
leaves the previous raster standing.

The edge writer and the raster sink are unbound on every way out of the pass. The
context outlives the discard of a failed run, and a writer flushes as it is destroyed:
one the context still held would store its pending edges after the discard.

Everything runs on the thread that called `run()`. After every
`batchSizeAnnotations()` objects, and at the end, the runner reports the objects
visited of the selection's count and checks the cancellation token. The stage's own
annotations and edges are invisible until it is `Complete`, so a batch committed during
the pass does not change what the cursor or the rule sees.

**The context.** `workspace/detail/rule_context.hpp` implements what a rule is
given. `StageRuleContext` answers from the store and the registries: the objects,
the asserted measurements, stages and layers by name, another stage's rule from its
definition, the workspace's pixel size, override included, a layer's parent, an object's
visible parent edge, the bound edge writer and raster sink, the scene's rectangle and
the memory ceiling of the workspace's configuration. The scene rectangle has origin
(0, 0) and the scene's width and height, the coordinates of objects and raster
tiles, not the scene's position in the slide. `StoreLabelResolver`
finds labels in the vocabulary, and `add` registers one it does not find as a
workspace-local label (`VocabularyRegistry::addLocal`), counting it in
`labelsRegistered`: the names are the caller's own classes, not an import's.
`DefinitionView` is the stage's declaration, in which only a `dependsOn` counts as
a dependency. A label a rule registered stays in the vocabulary when the run then
fails or is cancelled, as an import's does.

### Outcome and counters (UR-EXE-10)

The store keeps, beside each stage's status, how its last run ended
(`StageStateReader::outcome()`) and what it counted
(`StageStateReader::counters()`, `03-storage.md` 3.10 and 3.10a).

| Status | Outcome | Counters |
|---|---|---|
| `Running` | "" | "": cleared, in one transaction with the status |
| `Complete` | "" | the run's counters, when completed by this library version or later; a stage completed before the v3 migration has none ("") |
| `Cancelled` | `cancelled` | `{}` |
| `Failed` | the error's `cause()`, else its `what()`, cut to at most 4096 bytes on a character boundary | `{}` |

The counters of a `Complete` stage are one JSON object of integers with the keys
`objectsWritten`, `edgesAsserted`, `derivedEdges`, `truncatedObjects`,
`droppedPixels`, `removedObjects`, `keptWholeObjects`, `oversizeObjects`,
`objectsImported`, `labelsRegistered`, `featuresSkipped`, `objectsAnnotated` and
`objectsSkipped`, in that order: the values of the runner's accessors.
`objectsImported` and `featuresSkipped` are 0 for a stage with a pipeline or an
object rule, `labelsRegistered` is 0 for a stage with a pipeline, and
`objectsAnnotated` and `objectsSkipped` are 0 for a stage with a pipeline or an
import. For an object stage the two add up to the objects its selection matched.
For an import `objectsWritten` equals `objectsImported`;
`labelsRegistered` counts the labels this run added to the vocabulary, so a re-run
does not count them again; and `featuresSkipped` is the features GeoJSON's
importer skipped for their geometry, or for a label mask `truncatedObjects`. A
stage completed before the import counters existed has the first eight keys, and one
completed before the object-stage counters the first eleven.
Recording a failure is best
effort, as above.

`Cancelled` is treated exactly as `Failed` wherever a status is consulted. It is
not `Complete`, so it blocks dependents (`DependencyIncomplete`); the stage is
runnable again, and that run is a re-run; and staleness (4.5) reads it as it
reads `Failed`.

## 4.5 Staleness — `workspace/staleness_graph.hpp`

```cpp
enum class StalenessReason : int32_t {
    None, LayerRead, RasterRead, LayerOrdering, DerivedFrom,
    StageDependency, Reconfigured
};

/// A read-only view over the graph `StageRegistry` derives (4.3). It answers
/// questions and changes nothing; `StageRegistry::markStale` is what acts on
/// the answers.
class StalenessGraph {
public:
    /// Forward: what re-running `stage` would invalidate, and why each one.
    /// The reason belongs to the **pair**, not to the affected stage — one
    /// stage is commonly reached down more than one path.
    int32_t         affectedCount(StageId) const;
    StageId         affectedAt(StageId, int32_t index) const;
    StalenessReason reasonAt(StageId, int32_t index) const;
    const char*     reasonDetailAt(StageId, int32_t index) const;

    /// Reverse: why `stage` is stale now (durable data only). Zero when it is not stale. For a
    /// `Reconfigured` cause the stage is its own cause, which is reported as
    /// such rather than omitted.
    int32_t         causeCount(StageId) const;
    StageId         causeAt(StageId, int32_t index) const;
    StalenessReason causeReasonAt(StageId, int32_t index) const;
    const char*     causeReasonDetailAt(StageId, int32_t index) const;
};
```

**Thread-safety:** ThreadSafe, under `StageRegistry`'s lock — this is a view
over that registry's derived state, not an independent object. A reference from
`staleness()` stays valid across a `declare`; the graph behind it is recomputed
in place. **Requirements:** UR-STG-8, UR-STG-11.

Propagation follows five paths: the read-write relation over layers, the same
relation over **rasters**, the semantic layer ordering, the derived-from
relation, and any explicit `dependsOn`. Re-running the stage that writes `tissue` marks `cells` and
`nuclei` stale whether or not anything was declared between them, and
re-running a stage that writes a primitive layer marks the semantic layers
derived from it stale (UR-STG-11).

**The five edges (plan C, decision 1).** A layer is *above* another when it
lies further from the pixel layer in the layer hierarchy
(`LayerRegistry::isAbove`): `nuclei`, a child of `cells`, is above `cells`,
which is above `tissue`. For stages U and V (U ≠ V) there is
an edge U → V, one per reason, when:

- `LayerRead`: V reads (`readLayerAt`) a layer U writes;
- `RasterRead`: V reads (`readRasterAt`) the raster U writes;
- `LayerOrdering`: V writes a semantic layer strictly above
  (`LayerRegistry::isAbove(descendant, ancestor)`) a layer U writes, so the
  `tissue` writer reaches the `cells` and `nuclei` writers;
- `DerivedFrom`: V reads a *primitive* layer U writes and V writes at least
  one semantic layer; such a pair is reported as `DerivedFrom` instead of
  `LayerRead`, per pair: when V also reads a semantic layer U writes, only
  `DerivedFrom` is reported for U → V. A stage can only assert derived-from
  edges onto objects it has
  read, so a reads-based relation finds every derivation a run can produce;
  storage has no layer-level derived-from relation, and object-level edges
  are not consulted;
- `StageDependency`: V's explicit `dependsOn` names U.

The edges come from the in-memory definitions, never from
`LayerRegistry::writerStageAt`, which keeps a writer a redeclaration dropped.
An unreadable stage contributes its pinned edges with reason
`StageDependency`.

**An object stage (UR-STG-14)** gets its edges the same way. Its selection implies
`annotatesLayer`, and so `readsLayer`, so it has a `LayerRead` edge from every
writer of the selection's layer, one the selection names by `stage` included. Every
other layer it reads and every stage in `dependsOn` add theirs. A selection that
filters on a label, or bounds a measurement, that another stage asserts also depends
on that stage, and no edge derives it: name the asserting stage with `dependsOn`, or
this stage does not become stale when that one runs again.

**The staleness graph is acyclic (plan C, decision 1, amended by the final
review).** A cycle would never settle: re-running either stage on it would mark
the other stale, so "run every stale stage" would not end. The effective edges
— `LayerRead`, `RasterRead`, `DerivedFrom`, `StageDependency` and the pinned
edges — are the dependency graph of 4.3, which is already kept acyclic. A
`LayerOrdering` edge U → V is suppressed when it would close a cycle, that is,
when V already reaches U. The `LayerOrdering` edges are decided in ascending
(U, V) order of stage id, each against the effective edges plus the
`LayerOrdering` edges kept so far, so the result is deterministic and the same
after a reopen. The case is a `cells` stage that reads `nuclei`,
with `nuclei` above `cells`: the `nuclei` writer reaches it by `LayerRead`, and
the `LayerOrdering` edge from it back to the `nuclei` writer is suppressed. The
stage that reads the layer above re-asserts the parent links, so its effective
edge wins. `isRunnable` and the persisted dependency rows are unchanged:
`LayerOrdering` and `DerivedFrom` do not gate running.

**The forward answer (plan C, decision 2).** `affectedCount`, `affectedAt`,
`reasonAt` and `reasonDetailAt` list one entry per edge U → V in the subgraph
reachable from the stage S, with V the affected stage: breadth first from S,
the edges of one source ordered by ascending V and then by reason; a stage
reached down two paths appears twice, and S itself never appears, the graph
being acyclic. Each detail names the source stage and the artifact, for
example `reads layer "tissue" written by stage "background"` or
`writes layer "nuclei" above layer "tissue" written by stage "background"`.
The accessors take the registry's mutex, and a read-only registry first
follows a live writer. An unknown stage or an index out of range is an
`InvalidArgumentError`. The detail strings are interned in a pool the registry
keeps for its own life and never shrinks, so a string returned stays valid
for the life of the registry, across every later `declare()` and read-only
refresh; the pool grows only by details not seen before.

**The reverse answer (plan C, decision 3).** `causeCount`, `causeAt`,
`causeReasonAt` and `causeReasonDetailAt` answer from durable data alone (the
stored stale flag, its `staleSinceUnixMs`, status and `completedAtUnixMs`), so they are identical after
a reopen. A stage that is not stale has no causes. For a stale stage S the
causes are its incoming edges U → S where U has changed since S:

- U is stale (marking U is what reaches S); or
- U is `Running`: a run of U is replacing its output now; or
- U is `Failed` or `Cancelled` and completed at some time
  (`completedAtUnixMs(U) > 0`): a re-run of U failed or was cancelled, replacing the output S was built against. The store
  keeps no time for a run that did not complete, so this counts whenever it
  happened; or
- U is `Complete` and `completedAtUnixMs(U) > completedAtUnixMs(S)`, when S
  has completed; or
- U is `Complete`, S never completed, S's stale flag has a time
  (`staleSinceUnixMs(S) != 0`) and `completedAtUnixMs(U) >= staleSinceUnixMs(S)`:
  a re-run of U marks its dependents stale and then completes, so a U that
  completed at or after the flag was set is the likely marker. The comparison is
  `>=` because both can fall in one millisecond, and naming U then loses nothing.

A `Pending` source never ran, and a `Failed` or `Cancelled` one that never
completed never produced output, so neither is a cause by itself; this matters for
`LayerOrdering`, whose target runs without its source (PR #17 review). Each
source's state is read once, however many reasons join it to S. There is one
entry per qualifying edge, each with its own reason and detail, so a source
joined to S by two reasons appears twice, as in the forward answer; they are
ordered by ascending U, then by reason. When no edge qualifies, S is its own
single cause with reason `Reconfigured`. `None` is never reported. Causes need
no storage of their own. They take the same errors as the forward answer.

The detail of that self cause depends on what is known of S. A stage that
completed, or whose stale flag has a time, and has no changed source was
redeclared or marked stale directly: the detail is `the stage was redeclared or
marked stale directly`. Only a stage that never completed and whose flag has no
time (`staleSinceUnixMs(S) == 0`: a flag set before the store was upgraded to
format version 2, or one seen through a handle that opened a version 1 store
`ReadOnly`) has two histories that look the same from durable data: S
redeclared after U completed, and S marked by a re-run of U that has since
completed. It names no source, and the detail says only what is known: `the
stage has not completed: it was redeclared or marked stale directly, or a
source stage re-ran`. While U is still `Running`, or stale, it is named. The
store records when a stale flag was set (03, 3.10, 3.10a), so for a flag set
under version 2, S redeclared after U completed (in an earlier millisecond) is
its own cause, and S marked by a re-run of U that has since completed names U. A
redeclare in the same millisecond as U's completion reads as U's re-run, and a
flag already set keeps its first time, so U is named if it completed at or after
that time. The causes cache
key is unchanged: `setStale` already advances the store's
`revision()`.

**Cached answers (PR #17 review).** Iterating an answer by index would otherwise
recompute it on every call. The forward answer of a stage is computed once per
set of edges: the registry bumps a generation whenever it replaces them (every
declare and restore), and the answer depends on nothing else. The causes are
cached per stage under a key of that generation and
`StageStateWriter::revision()`, an in-memory count the store's writer advances
after every committed `setStatus` and `setStale`. The store's exclusive writer
lock makes that writer the only one of statuses, completion times and stale
flags while it is open, so the key follows every change — the registry's,
`StageRunner`'s, or a caller's straight through `StageStateWriter` — and reading
it costs no query. A read-only registry does not cache causes: its writer is
another process, whose changes advance no count it can see. Nor does a closed
store answer from the cache (`Store::isOpen`): its causes throw `IoError`, as
documented.

`RasterRead` is the one genuinely new edge the raster store adds. Every other
declaration in 4.2 reduces to `readsLayer` — `annotatesLayer`,
`restrictToLayer` and `readsLayerAsRaster` all do — so they travel the
`LayerRead` path and needed nothing here. A raster has no layer to reduce to,
so re-running the stage that writes one must reach its readers by an edge of
its own. The reason is reported separately rather than folded into
`LayerRead` because the two name different artifacts, and a person asking why
a stage is stale is better served by "the probability map was rebuilt" than by
a layer that was never involved.

An annotating stage needs no fifth path. `annotatesLayer` implies
`readsLayer` (4.2), so a stage that classifies `cells` is stale by `LayerRead`
the moment the stage writing `cells` re-runs — which is also the moment its
annotations were deleted along with their objects (`03-storage.md` 3.7). The
flag and the data therefore change together, and a stale classifier is one
whose claims are genuinely gone rather than merely suspect.

Three of the four are now the same kind of edge — a relation over layers — and
that is the point of deriving dependencies (4.3) rather than hand-declaring
them. `LayerRead` replaced `StageDependency` as the ordinary reason a stage is
stale, and `StageDependency` remains only for the explicit ordering edges,
which should be rare. A reason is worth reporting precisely because the four
paths reach different stages: `LayerOrdering` catches a `nuclei` stage that
never read `tissue` but sits above it in the hierarchy, and no reads-based
analysis would find it.

**Both directions are specified because both are asked.** `markStale` walks
the forward direction to decide the extent of an invalidation. A person looking
at a workspace asks the reverse — *why* is `cells` stale — and that question
has no answer from the flag alone, which is the whole reason this class reports
reasons rather than booleans. `LayerOrdering` in particular names a
relationship the user never declared and may not remember creating.

**There is no `requireNoStaleDependents`.** An earlier draft carried one,
described as "the UR-STG-8 gate". UR-STG-8 offers two arms — invalidate the
dependents, *or* refuse to proceed until they are invalidated — and this
library takes the first, in `StageRegistry::markStale`. The gate was the other
arm, left in place after the choice was made: nothing in 4.4's `run()` called
it, nothing in 4.7 called it, and the place its acceptance criterion points at
— a consumer querying `cells` and being told it is stale — is served by
`StageStateReader::isStale` from `storage`, which does not link this module and
could not have called it. A method on a permanent ABI that no caller can reach
is removed rather than carried.

UR-STG-8's acceptance therefore reads against the durable flag: re-running
`nuclei` marks a dependent `cells` stale, and a consumer querying `cells`
afterwards sees `isStale` true rather than objects whose parents are gone.

## 4.6 Layer lifecycle — `workspace/layer_lifecycle.hpp`

```cpp
class LayerLifecycle {
public:
    /// Declares a semantic layer. Delegates to the store's registry and
    /// records the declaration in the workspace.
    LayerId declareSemantic(const char* name, LayerId parent);
    LayerId declarePrimitive(const char* name);

    /// Discards every object of a primitive layer. Objects derived from it
    /// remain complete and queryable. Marks nothing stale.
    void drop(LayerId primitiveLayer);

    bool    isDropped(LayerId) const noexcept;
    bool    wasEverPopulated(LayerId) const noexcept;
    int64_t droppedObjectCount(LayerId) const noexcept;
};
```

**Thread-safety:** ThreadSafe. **Requirements:** UR-STG-10, UR-STG-12,
UR-RES-16.

`drop` throws `InvalidArgumentError` for a semantic layer — only primitive
layers are droppable, because only they sit outside the containment hierarchy.

Dropping does not invalidate the objects derived from the layer and does not
mark any semantic layer stale (UR-STG-12). Its acceptance criterion is that
dropping a superpixel layer holding more objects than the reference object
count leaves every semantic layer complete and queryable.

`wasEverPopulated` distinguishes a layer that was dropped from one that never
ran — UR-STG-12 requires the workspace report which, and the two are not the
same state.

## 4.7 Typical sequence

Not API, but the order these pieces are used in, because several constraints
only make sense together:

```cpp
auto ws = Workspace::create("analysis.swp", "slide.svs", 0, cfg);

// Layers are declared up front, before any stage runs (UR-STG-10).
auto pixel  = ws->layers().pixelLayer();
auto tissue = ws->layerLifecycle().declareSemantic("tissue", pixel);
auto cells  = ws->layerLifecycle().declareSemantic("cells",  tissue);
auto nuclei = ws->layerLifecycle().declareSemantic("nuclei", cells);

// What to compute is a value, built the same way whether a stage runs it
// or a direct caller does.
PipelineSpec bgSpec;
bgSpec.operation("segment.tissue_detect", tissueParams);

// One declared layer, so no operation needs to name a target.
StageDefinition bg("background");
bg.pipeline(bgSpec).writesLayer(tissue);
auto bgId = ws->stages().declare(bg);

PipelineSpec nucSpec;
nucSpec.then(makeStainDeconvolution(StainVectors::hematoxylinEosin()))
       .then(makeGaussianBlur(1.2, 0))
       .operation("segment.connected_components", nucParams);

// restrictToLayer implies readsLayer, so the dependency on "background" —
// the stage that writes tissue — is derived. Nothing names it.
StageDefinition nuc("nuclei");
nuc.restrictToLayer(tissue)
   .pipeline(nucSpec).writesLayer(nuclei);
auto nucId = ws->stages().declare(nuc);

StageRunner(*ws, bgId).progress(&observer).run();
StageRunner(*ws, nucId).progress(&observer).run();
```

`nucSpec` mixes both construction paths on purpose: the typed factories give
compile-time parameter checking, `operation` takes what a script or a
deserialised configuration supplies, and the spec records all three entries
identically (5.4).

A stage emitting two layers in one pass names the target on each operation
instead, and the runner checks both against the declaration:

```cpp
OperationParameters cellParams, nucParams;
cellParams.setString("targetLayer", "cells");
nucParams .setString("targetLayer", "nuclei");

PipelineSpec bothSpec;
bothSpec.operation("segment.connected_components", cellParams)
        .operation("segment.connected_components", nucParams);

StageDefinition both("cells_and_nuclei");
both.restrictToLayer(tissue)
    .pipeline(bothSpec)
    .writesLayer(cells).writesLayer(nuclei);
```

Omitting `targetLayer` there throws `StageError` rather than picking one (4.4).

The same `PipelineSpec` runs outside a workspace unchanged — no store, no
stage, no durability — which is the lazy path of UR-EXE-1:

```cpp
Pipeline preview(scene, cfg, nucSpec);
auto previewScene = preview.asScene();   // no pixels computed
```

The `nuclei` stage may legally run before any `cells` stage exists, writing
unattached nuclei that a later `cells` stage attaches by asserting edges
(UR-RES-5). The layer ordering constrains what contains what; it never
constrains what runs when.

That later `cells` stage is the case `readsLayer` exists for. It is restricted
by `tissue` and reads `nuclei` in order to attach them, without confining its
work to them:

```cpp
StageDefinition cel("cells");
cel.restrictToLayer(tissue)     // confines the work — implies readsLayer
   .readsLayer(nuclei)          // consulted, not confining
   .pipeline(cellSpec).writesLayer(cells);
```

Its derived dependencies are both writers: the `background` stage and the
`nuclei` stage. Re-running either marks it stale, and `isRunnable` waits for
both — none of which anyone had to write down.
