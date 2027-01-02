# SlideIO Processor

## Goal

An open-source, cross-platform C++ library providing **a catalog of
image-processing algorithms for images larger than memory** — in the spirit of
OpenCV, but where every algorithm is scale-aware by construction.

The user picks algorithms and composes them; the library handles tiling, halos,
memory budgeting, threading and persistence. An algorithm behaves the same on a
1,000-pixel thumbnail as on a 10-billion-pixel slide, and the caller writes the
same code either way.

The library builds on the [SlideIO](https://github.com/Booritas/slideio) reader
library, which supplies format decoding, zoom pyramids and the `Scene` raster
abstraction. `slideio-processor` is a separate project, versioned and released
independently.

**Research use only. Not for diagnostic use.**

## No fixed limits

The library imposes no limit of its own on image dimensions, pixel count,
channel count, or object count. Any limit is one inherited from SlideIO, the
platform, or available storage.

All eleven of SlideIO's channel data types are supported — `Byte`, `Int8`,
`UInt16`, `Int16`, `UInt32`, `Int32`, `UInt64`, `Int64`, `Float16`, `Float32`,
`Float64` — including scenes whose channels differ in type from one another.
Restrictions belong to individual algorithms, never to the library.

The figures below are **verification anchors, not ceilings**: they fix what the
test suite must demonstrate, and nothing in the design may treat them as bounds.

| Anchor | Value |
|---|---|
| **Reference slide** | 100,000 x 80,000 px, 3 x 8-bit channels (~24 GB uncompressed, 8x10^9 px) |
| **Reference object count** | 10 million objects in a single stage |
| **Memory ceiling** | Configurable, independent of both — default 2 GB |

## Key decisions

| Decision | Choice |
|---|---|
| **Relationship to SlideIO** | Separate library depending on SlideIO's public reader API, plus one additive contribution to it: the scene-source seam that makes a computed scene constructible from outside the tree (see *Raster execution*). No SlideIO internal header is consumed. Until a SlideIO release carries the seam, SlideIO is a git submodule (`extern/slideio`) pinned to a commit, installed locally and found with `find_package(slideio)` as a released package would be. |
| **What the library is** | A catalog of algorithms. The framework supplies scale; the catalog is the product. |
| **OpenCV compatibility** | Same spirit only — own names, parameters and numerics. Each algorithm therefore carries its own documented correctness reference. |
| **Channel contract** | The caller selects channels. Each algorithm declares its arity: *per-channel* (independent, mixed types always fine) or *joint* (may require uniform types, and must say so). |
| **Arithmetic** | 64-bit throughout for pixel counts, areas, indices and accumulators — 32-bit overflows at 2.1x10^9, which one reference slide already exceeds. |
| **Pixel types** | All 11 SlideIO types carried losslessly. Support declared per algorithm and matrix generated from the backend in use. |
| **Backend** | OpenCV 4 now, **migrating to OpenCV 5** when it reaches the Conan server — which closes the `UInt32`/`Int64`/`UInt64` gap with no requirement or API change. |
| **Raster execution** | Lazy pipeline exposed as a `Scene`, plus an explicit eager pass for global-context work. Reaching this required a **public extension seam in SlideIO** — `ISceneSource`, `SceneMetadata`, `makeScene` — because `Scene` is constructible only from a `CVScene`, whose header is deliberately not installed. The seam keeps OpenCV out of SlideIO's public headers, so the two projects stay independently releasable (open question 3). |
| **Object results** | Persistent, spatially-indexed store (SQLite + R\*Tree); read through streaming cursors, never materialised whole. Object identity is the geometry-derived anchor; the table is physically ordered by a monotonic rowid, because keying it by the anchor costs 4.1× on insert. |
| **Performance** | 30 minutes for segmentation and classification of the reference slide at the reference object count, on a named reference configuration (UR-EXE-8). One slide per workspace, so batch runs as independent single-writer stores. |
| **Multi-stage** | A durable *workspace* holds the object store and per-stage state. Stages are named, declare dependencies, and are individually re-runnable. |
| **Interruption** | Durable at stage boundaries in v1; format and execution model designed so tile-level checkpointing can be added without a breaking change. |
| **Object relations** | Parent/child, so stages attach to earlier stages (nucleus to cell to tissue region). |
| **Layers** | Objects belong to declared **layers**. Semantic layers — pixel layer, tissue, cells, nuclei — form a branching containment hierarchy and are the only participants in parent edges; primitive layers (superpixels, basins, fragments) are arbitrary, unordered, droppable, and linked to semantic objects by a many-to-many derived-from relation. |
| **Class labels** | A shipped standard vocabulary, documented and versioned; a workspace may add labels of its own at any time, marked as local wherever they are reported. |
| **Interop** | GeoJSON (QuPath-compatible), CSV/Parquet tables, pyramidal masks. |
| **Extensibility** | Public `Operation` interface with explicit halo, channel-arity and data-type contracts. |
| **Python** | Binding-friendly C++ API; bindings ship in a separate repository. |

## Documents

- [User Requirements](requirements.md) — the full specification: 90 numbered,
  testable requirements with acceptance criteria, non-goals, assumptions and
  open questions.
- [Module Structure](superpowers/specs/2026-09-28-module-structure-design.md) —
  the seven-module decomposition, its dependency rules, and the nine design
  decisions behind it.
- [Software Design Specification](superpowers/specs/sds/README.md) — the public
  API of all seven modules, one document per module plus shared conventions,
  with [class diagrams](superpowers/specs/sds/08-class-diagrams.md) of all
  seven and of the dependencies between them.
- [Observation requirements (draft)](requirements-9a-observation-draft.md) —
  UR-OBS-1..7 for live observation of a running analysis by a separate viewer
  process, plus two amendments to `requirements.md`. **Merged** into
  `requirements.md` v0.2 as §9a; the draft is kept only for its traceability table.
- [Scene source design](superpowers/specs/2026-10-08-scene-source-design.md) —
  the SlideIO addition (`ISceneSource`, `SceneMetadata`, `makeScene`) that makes
  "lazy pipeline exposed as a `Scene`" achievable, and the `Pipeline::asScene()`
  implementation on top of it. Resolves open question 3.
- [Scene source implementation plan](superpowers/plans/2026-10-08-scene-source.md) —
  eight TDD tasks delivering the SlideIO half, **delivered** as SlideIO PR #86
  (merged 2026-10-17). Excludes `Pipeline::asScene()`,
  which waited on the `pipeline` module existing; `Pipeline::asScene()` is
  **delivered** by pipeline plan C, built on that seam.
- [Storage implementation plan A](superpowers/plans/2026-10-20-storage-a.md) —
  plan A of three for the `storage` module: the SQLite store file and its schema,
  the layer and vocabulary registries, the object writer and queries, stage
  state and the event journal with cross-process observation. Edges, annotations,
  GeoJSON import and rasters follow in plans B and C. **Delivered** as PR #7
  (merged 2026-11-03).
- [Storage implementation plan B](superpowers/plans/2026-11-03-storage-b.md) —
  plan B of three for the `storage` module: parent and derived-from edges, label and
  measurement annotations, the effective-label raster, primitive-layer drop and
  GeoJSON import. **Delivered** with plan C as PR #8 (merged 2026-11-16).
- [Storage implementation plan C](superpowers/plans/2026-11-03-storage-c.md) —
  plan C of three for the `storage` module: persisted rasters (declaration, writer,
  registry, pyramidal BigTIFF files through libtiff), their journal events, the
  unreferenced-file sweep, and the freeze of store format v1. Completes the module.
  **Delivered** as PR #8 (merged 2026-11-16).
- [Pipeline implementation plan A](superpowers/plans/2026-11-16-pipeline-a.md) —
  plan A of three for the `pipeline` module: the engine library and the OpenCV
  backend adapter, the operation contract, parameters and catalog with its support
  matrix, `PipelineSpec` and its JSON record, level selection and the tile grid, and
  reductions. Adopts the whole-level operations proposal. **Delivered** as PR #9
  (merged 2026-11-16).
- [Pipeline implementation plan B](superpowers/plans/2026-11-16-pipeline-b.md) —
  plan B of three: `Pipeline` validation, planar block reads, per-tile chain
  evaluation, the worker pool and tile executor, restrictions, sinks, auxiliary
  rasters and the two-pass global context. **Delivered** as PR #10 (merged
  2026-11-17).
- [Pipeline implementation plan C](superpowers/plans/2026-11-16-pipeline-c.md) —
  plan C of three: `SeamMerger` (seam joining, incremental close, spilling that
  never waits for memory), the UR-SEG-3 tiling-invariance suite,
  `Pipeline::asScene()` with nested pipelines sharing one budget, and the
  `pipeline_all.hpp` umbrella header. Completes the module. **Delivered** as
  PR #11 (merged 2026-11-18).
- [Algorithm implementation plan A](superpowers/plans/2026-11-18-algorithm-a.md) —
  plan A of three for the `algorithm` module: the module and its registry, and
  the point operations — fixed, Otsu and adaptive thresholds, explicit type
  conversion, colour space conversion and stain deconvolution. Filters and
  morphology follow in plan B, segmentation and measurements in plan C.
  **Delivered** as PR #12 (merged 2026-11-18).
- [Algorithm implementation plan B](superpowers/plans/2026-11-18-algorithm-b.md) —
  plan B of three: the eleven filter and morphology operations — Gaussian,
  median, Sobel, Scharr, Laplacian, Canny with its declared hysteresis bound,
  bilateral, and erode, dilate, open and close with structuring elements.
  **Delivered** as PR #13 (merged 2026-11-18).
- [Operation working set](superpowers/plans/2026-11-18-operation-working-set.md) —
  every operation declares the working memory one tile needs beyond the
  framework's buffers, and the per-tile memory reservation counts it, so the
  memory ceiling bounds operations' own scratch too. Precedes algorithm plan C.
  Its follow-up, [accumulation state and sequential OpenCV](superpowers/plans/2026-11-18-accumulation-state-and-sequential-opencv.md),
  makes global-context operations declare the state they accumulate, which the
  run reserves and each accumulation pass bounds, and runs the engine's OpenCV
  single-threaded, so Canny's and morphology's working sets no longer depend on
  the host's core count.
  **Delivered** as PR #14 (merged 2026-11-18).
- [Algorithm implementation plan C](superpowers/plans/2026-11-18-algorithm-c.md) —
  plan C of three: connected components, contours, marker-controlled watershed
  and tissue detection, with per-object measurements in pixel and calibrated
  units; objects pass through their producer's finishing step, operations see
  the scene's pixel size, and the merger joins 8-connected objects at tile
  corners and along seams, and joins fragments only within one join key, so
  regions touching across a seam stay apart. The segmenters measure at most
  three channels besides the one they segment. The catalog closes at
  twenty-four operations (it grew by two in requirements 0.14: the distance
  transform and hole filling; it has since grown to thirty-nine, `06-algorithm.md` 6.10). Segmenters measure the scene's samples
  (`OperationContext::sourceInput()`), not planes earlier steps transformed.
  **Delivered** as PR #15 (merged 2026-11-19).
- **Plan C review follow-up** — the PR #15 review findings deferred to one PR
  after #15 merges, each a spec or public-API change rather than a defect:
  1. `segment.connected_components` and `segment.contours` declare a halo of
     1 they never read; drop it, amending SDS 06 and re-checking the working
     sets and tiling tests.
  2. The level-0 pixel-size rule exists twice (`detail::levelZeroPixelSizeMicrons`
     and `scenePixelSizeMicrons` in `measure.cpp`); move it to one helper in
     core.
  3. The tile filter avoids a copy only when its target is the run's
     `FinishingSink`, found by `dynamic_cast`; give `ObjectSink` an
     ownership-taking emit instead.
  4. `FinishingSink` copies every record even when the producer keeps the
     default `finishObject()`; let an operation declare that it has no
     finishing step, so the copy is skipped.
  5. Seam edge contacts (`SeamEdgeContact`) stay in memory after their
     fragment is spilled but are not charged to the budget, as seam points now
     are.
  6. Joining scans every waiting edge contact of a tile pair under the
     merger's lock; index them by seam line and position.
  The `ObjectSink` and `Operation` vtables change: the new virtuals are
  appended after the existing ones, acceptable before the first release, as
  there are no published binaries.
  **Implemented** and merged into `main` (1d03935) without a PR; see
  [the plan](superpowers/plans/2026-11-19-plan-c-followup.md), whose Rulings
  section records the deviations.
- [Whole-level operations](superpowers/specs/2026-10-11-whole-level-operations.md)
  — an operation cannot declare that it needs the analysis level in one block,
  and §6.7's coarse watershed already depends on getting it. Proposes
  `tileRequirement()`, a declared per-pixel working set, and enforcement in
  `Pipeline::validate()`. **Adopted** with pipeline plan A, which amends SDS 05
  and 08; the enforcement lands in plan B, and a whole-level chain is forced to
  one tile.
- [Workspace implementation plan A](superpowers/plans/2026-11-19-workspace-a.md) —
  plan A of three for the `workspace` module: `Workspace` (the directory binding one
  slide scene to a store, the writer lock, the read-only open), `LayerLifecycle`,
  `StageDefinition` with its durable record, and `StageRegistry` with derived
  dependencies, redeclaration, staleness along the effective dependencies and
  restore at open. Plan B is `StageRunner` (SDS 04 §4.4); plan C is
  `StalenessGraph` (§4.5, adding the layer-ordering and derived-from paths and
  `StageRegistry::staleness()`) and `declareCoarseToFine`.
  **Implemented**; merged and pushed to `main` (48a2955).
- [Workspace implementation plan B](superpowers/plans/2026-11-20-workspace-b.md) —
  plan B of three for the `workspace` module: `StageRunner` (SDS 04 §4.4). It
  gates a run before writing anything (read-only, one runner per workspace,
  unreadable record, incomplete or stale dependency, layer binding), binds the
  layer restriction and the auxiliary and stored rasters, flushes objects,
  edges, annotations and the raster in that order, and records the analysis
  level, `Complete` and the cleared stale flag on success. On failure or
  cancellation it discards the stage's output and records `Failed`, best
  effort, so the run's own exception is the one that propagates; on a re-run,
  including a stage left `Running` by a dead process, it marks the direct
  dependents stale, sets the stage `Running`, and only then discards the prior
  output. Annotation-target checks are deferred (decision 7).
  **Implemented**; merged to `main` (merge commit 491e2a9).
  - **Resolved (test seams): the test-only seams were exported from release builds.**
    The CMake option `SLIDEIO_PROCESSOR_TEST_SEAMS` (default ON) compiles the
    `detail::*ForTesting` functions, `detail::trackForCloseTesting` and the branches
    that read them out of a build made with `./build.sh --no-test-seams`;
    `scripts/check-no-test-seams.sh` checks the export tables (SDS 00 C-15). Six more
    engine functions only tests call across the library boundary are exported only with
    the option ON (`SLIDEIO_PROCESSOR_ENGINE_TEST_EXPORTS`), and the check covers them.
- [Workspace implementation plan C](superpowers/plans/2026-11-20-workspace-c.md) —
  plan C of three for the `workspace` module: `StalenessGraph` (SDS 04 §4.5) over
  five edge paths (layer read, raster read, layer ordering, derived-from, explicit
  dependency) with forward answers and durable reverse causes,
  `StageRegistry::staleness()` and `markAffectedStale` (re-run step 1 now follows
  all five paths), a `dependsOn` that may name a stage declared later
  (`unresolvedDependencyCount/At`), `declareCoarseToFine`, and the follow-ups of
  plans A and B (a read-only refresh never shrinks to empty and keeps the pins of a
  still-unreadable stage, `IoError` from `markStale` and `clearStale` on a
  read-only registry, the operation name on type and arity errors, a disc in the
  dilation band of the coarse-restriction test). The final review made the
  staleness graph acyclic (a layer-ordering edge that would close a cycle is
  suppressed), so re-running every stale stage settles.
  **Implemented**; merged to `main` via PR #17 (merge commit 8e0b2f3).
  - **Resolved (mask-source restrictions): restricted objects crossing into a
    skipped tile were stored truncated.** A pre-existing pipeline defect the
    final review found: `RestrictionFilter::skips` skipped a tile with no mask
    pixel, and the seam merger closed the component without that tile's
    fragments. Fixed for restrictions whose grid spans the scene (mask sources,
    such as the workspace restrict-to-layer path) by the
    [restricted-object truncation plan](superpowers/plans/2026-11-20-restriction-truncation.md):
    a skipped tile is deferred, and after the final pass each deferred tile an
    open object reaching out of an evaluated tile expects is evaluated on demand
    (SDS 05 §5.5, "The tile mask"). The ROI and polygon edge route was fixed afterwards:
    see the next entry. Cost: UR-IMG-5's "reads only intersecting tiles"
    is now a strong tendency, not a guarantee. Reproducer
    `StageRunner.RestrictedObjectCrossingIntoASkippedTileIsNotTruncated` is
    enabled. **Effect on stored results (QA/regulatory):** the object
    identifiers of affected objects change, because a whole object's anchor
    differs from the truncated one's; counts can fall, because a truncated
    object admitted by its old anchor is dropped when the whole object's anchor
    lies in a skipped tile; and results previously stored by restricted stages
    are affected and are not marked stale. Re-run restricted stages and record
    the change in the verification evidence.
  - **Resolved (ROI and polygon restrictions): an object crossing the ROI or
    polygon grid-region edge was stored truncated.** The same defect as the
    mask-source one, on the route the first fix left open: the tile grid spanned
    the ROI's or the polygon's bounding box, so the region's outer boundary was
    not a seam and an object anchored inside that crossed the edge was stored
    cut there, or an object whose true anchor lay outside was stored with the
    cut part's anchor. Fixed by the
    [ROI and polygon edge truncation plan](superpowers/plans/2026-11-20-roi-edge-truncation.md):
    an object-producing tiled run's grid spans the level, the region becomes a
    `RunPlan` field bounding `rect`, the raster written and accumulation, tiles
    outside the region are skipped without a mask, and the deferred-tile
    machinery above carries objects across the edge (SDS 05 §5.5, "The region
    edge"). Chains with a WholeLevel operation still stop at the region edge by
    design. Reproducer `SeamRun.RoiEdgeObjectIsNotTruncated` is enabled, with
    polygon, scene-edge and ROI-plus-mask-source cases. **Effect on stored
    results (QA/regulatory):** the identifiers of affected objects change,
    because a whole object's anchor differs from the truncated one's; objects
    previously stored cut become whole; objects whose true anchor is outside
    the ROI or polygon are no longer stored, so counts can fall; `tilesTotal`
    grows for ROI and polygon object runs, because it counts the level grid;
    and results previously stored by ROI- or polygon-restricted stages are
    affected and are not marked stale. Re-run those stages and record the
    change in the verification evidence.
    Also changed for ROI and polygon object runs: `tilesSkipped` now counts the
    out-of-region tiles; the per-tile memory check uses a full tile, so a tiny
    ROI on an object chain can now be refused by the memory ceiling where it was
    accepted before (a stage that ran earlier can fail validation, with the
    same message); and a float accumulation (a global-context reduction) folds
    over different tile boundaries, so its result, and any objects thresholded
    by it, can differ in the last bits from earlier runs.
  - **Resolved (durable stale-flag provenance): a stage that never completed
    could not be told redeclared from marked by a source's re-run.** The store
    now records when each stale flag was set (`StageStateReader::staleSinceUnixMs`,
    [stale-since plan](superpowers/plans/2026-11-21-stale-since.md)), and
    `StalenessGraph`'s causes name the source of a never-completed stage from it
    (SDS 04 §4.5, "The reverse answer"). **Effect on stored workspaces
    (QA/regulatory):** store format version 2. A version 1 store is upgraded in
    place on its first writable open by this library: an ordinary
    `Workspace::open` (as against `Workspace::openReadOnly`) and `Store::open` in
    `ReadWrite` mode are writable opens. Older library versions then refuse it,
    and a read-only open (`Workspace::openReadOnly`, `Store::open` in `ReadOnly`
    mode) leaves it at version 1. Causes reported for
    stages that never completed change from the ambiguous detail ("the stage has
    not completed: it was redeclared or marked stale directly, or a source stage
    re-ran") to a named source or the plain "redeclared" detail, except for flags
    set before the upgrade, which keep the ambiguous detail. Archive a copy of a
    version 1 store before opening it writable if it must stay readable by an
    older release.
  - **Resolved (ROI restrictions): ROI admission was not exact at levels above
    0.** (The widened ROI mask described below is superseded in part by the
    anchor-level-pixel entry after it: the ROI mask is `mapToLevel(roi)` again.) The ROI's anchor test floored the anchor to a level pixel and read the
    level mask, whose edges come from the `llround` level mapping of the
    rectangle. At a non-integer scale the two disagreed by up to one level-0
    column or row at the ROI's edges: an anchor on the ROI's first column could
    be refused and one just past its far edge admitted. At an integer scale
    above 1 the rule was not exact either, contrary to what this entry said
    before: an ROI edge inside a level pixel also admitted anchors up to one
    level pixel outside it. Fixed by the
    [exact ROI admission plan](superpowers/plans/2026-11-21-roi-exact-admission.md):
    an ROI is tested in level 0, at the anchor, half-open, in
    `RestrictionFilter::inRoi`, applied by `admits` (so by the seam merger) and
    by the tile object filter; the level mask's ROI part is widened to cover
    every level pixel holding an ROI anchor, so skipping stays sound. Level 0
    and runs restricted only by a polygon or a mask source are unchanged; the
    ROI mask an operation sees through `mask()` can be one level pixel wider on
    its left and top edges at a non-integer scale (advisory, SDS 05 §5.5). **Effect on stored
    results (QA/regulatory):** at levels above 0, objects anchored just outside
    an ROI edge are no longer stored, and objects on its first column or row
    are no longer dropped, so counts at an ROI's edges can change. Re-run
    ROI-restricted stages at levels above 0 and record the change in the
    verification evidence.
    At a non-integer scale, when the ROI's mapped start falls on a tile
    boundary, the strip of tiles just before the ROI is now evaluated instead of
    skipped, so `tilesSkipped` and `droppedByRestriction` can change for such
    runs; stored results are unaffected by that.
  - **Resolved (polygon and mask-source restrictions): the level pixel of an
    anchor.** A polygon or a mask source was tested at `floor(anchor / scale)`,
    while the level-to-level-0 mapping uses `llround(L * scale)` for pixel
    corners, so at a non-integer scale a mask-source restriction (the workspace
    restrict-to-layer path) could test an object's anchor one level pixel to its
    left or above. Fixed by the
    [anchor level pixel plan](superpowers/plans/2026-11-21-anchor-level-pixel.md):
    `RasterMask::testLevel0` tests the level pixel that is the inverse of the
    mapping (the largest `L` with `llround(L * scale) <= x`), and
    `RestrictionFilter` finds the same pixel. The floor-only widening of the
    tile mask and of the ROI mask that compensated for the old rule is removed
    (SDS 05 §5.5). **Effect on stored results (QA/regulatory):** at levels whose
    scale is not an integer, runs restricted by a polygon or a mask source
    (workspace restrict-to-layer) can keep or drop different objects along the
    restriction's edges. The mask an ROI-restricted operation sees loses the
    extra left/top column or row added on 2026-11-21, and `tilesSkipped` can
    change. At such levels a global-context operation that honours `mask()`
    (`threshold.otsu`) in an ROI-restricted run accumulates over one column and
    one row fewer at the ROI's left and top edges than on main since e45ce9b, so
    its threshold and the objects it yields can change; re-run those stages too
    and record the change in the verification evidence. Level 0 and integer
    scales are unchanged. Re-run affected stages and record the change in the
    verification evidence; stored results are not marked stale automatically.
  - **Resolved (stage declarations): a declare was not one transaction.** Each
    of its writes committed on its own, so a reader refreshing between a
    redeclaration's new record and its dependency rows could re-pin a row the
    writer then dropped and keep disagreeing with the writer, and a declare
    that failed part way left the stage row, the record or stale flags behind.
    Fixed by the
    [single-transaction declare plan](superpowers/plans/2026-11-21-single-transaction-declare.md):
    `StageStateWriter::Batch` groups a thread's writes into one transaction
    (SDS 03 §3.10a), and `StageRegistry::declare` computes everything aside,
    writes its rows in one batch and adopts what it computed only after the
    commit, so a failed declare changes nothing in the store or in memory (SDS
    04 §4.3). `markStale`, `clearStale`, `StageRunner`'s writes and
    `declareCoarseToFine` across its two declarations keep their separate
    commits. Stored results are unaffected.
- [Reporting implementation plan A](superpowers/plans/2026-11-21-reporting-a.md) —
  plan A for the `reporting` module (SDS 07): the module in the data library
  (core, config and storage only), `ExportResult`, `materialise` (UR-RES-6),
  `ColumnSchema` with per-store column resolution, and `CsvWriter` (UR-RES-9,
  UR-RES-11, UR-RES-15, UR-SEG-6, UR-QA-3): '#' provenance lines, the effective
  label set with workspace-local flags, parent ids, WKT geometry, calibrated
  measurement twins, and a `.partial` file renamed into place only on success.
  Storage gains `ObjectStore::measurementNameCount/At` (SDS 03, SDS 08).
  **Deferred: Parquet (UR-RES-10).** By user decision on 2026-11-21 the Parquet
  writer (SDS 07 §7.4) waits until its dependency is chosen; UR-RES-10 is not
  met by plan A. GeoJSON export and mask rasters are plans B and C.
  **In progress** on `feat/reporting-a`.
  - **Resolved in reporting plan B: later-stage measurements are exported.**
    Values a later stage asserted are exported in stage-qualified columns
    `<stage name>/<name>`, listed by `AnnotationStore::assertedMeasurementColumnCount/At`
    and selected by `ColumnSchema::assertedMeasurement()` or `allMeasurements()`
    (plan B decision 9, user decision 2026-11-21; SDS 07 §7.2). By ruling C a
    name only later stages assert still gives a row column, empty in every row
    (no row values are lost, and no scan is needed). Under `Calibrated` a row
    twin name some stage asserts is not used, so an asserted-only `n.um` no
    longer hides the rows' pixel values of `n` (SDS 07 §7.2).
  - **Open (per-row store lookups in the CSV export).** Each row runs
    `AnnotationStore::labelCount`/`labelAt`, which re-run the effective-labels
    query, and `EdgeStore::parentOf`, which prepares a fresh join
    (`src/storage/annotation_store.cpp`, `src/storage/edge_store.cpp`): about
    3–4 statement compiles per row with labels and parents on. Since reporting
    plan B, a schema with asserted-measurement columns adds
    `assertedMeasurementCount` plus `assertedMeasurementAt` and
    `measurementAssertedBy` for each visible assertion, read once per row
    (`src/reporting/detail/columns.cpp`, `readAssertedValues`). Correct, but slow
    at 10 million objects (UR-RES-8). Fix: a storage-side batched read alongside
    the object cursor, or cached prepared statements; then a 1-million-object
    benchmark. The GeoJSON export (reporting plan B) makes the same per-object
    lookups. Column resolution adds one scan of `measurement_assertions` per
    export, for any writer: `AnnotationStore::assertedMeasurementColumnCount()`
    reads every (stage, name) pair at once into a snapshot that
    `assertedMeasurementColumnAt()` indexes (final review of plan B); the table
    has no `(stage_id, name_id)` index, so the scan is of the whole table.
  - **Open (per-object record copy in the GeoJSON export).** To select and
    rename measurements, `GeoJsonExporter` copies each object's record, geometry
    included, into a reused `ObjectRecord` before `GeoJsonWriter::writeFeature`
    (`src/reporting/geojson_exporter.cpp`, `copyMeasurements`). Bounded memory,
    but one polygon copy per feature; same family as the per-row lookups above.
    Fix: a writer overload taking the measurements apart from the record, or a
    record view, with the batched-read work.
  - **Open (CSV under `Calibrated`: base without its twin).** A store that
    holds a twin `n.um2` for some objects gives the column `n.um2` alone, so an
    object with `n` but no `n.um2` gets an empty cell and its pixel value is
    not exported (plan A behaviour, SDS 07 §7.2). `BothColumns` keeps both.
    Fix, if wanted: fall back to the pixel value in a separate column, or
    document `BothColumns` for mixed-calibration stores.
  - **Resolved for `SlideRun` exports (PHI/PII: slide identifier in export provenance).** The CSV
    provenance line `slide_id` is the slide path as the store holds it (the
    workspace stores the path it opened), and a path may carry identifiers
    (accession number, medical record number, patient name, user name) that are
    PHI or personal data under HIPAA and GDPR. Today the only control is
    `provenanceHeader(false)`, which drops all provenance (UR-RES-11). Fix: an
    option to redact the slide identifier, or to write only its basename or a
    hash, so provenance can travel without the path (SDS 07 §7.3). Since
    reporting plan B the GeoJSON export's `provenance.slideId` carries the same
    path (SDS 07 §7.5). Belongs with the other pre-release PHI items.
    `CsvWriter::slideId()` and `GeoJsonExporter::slideId()` now replace the
    store's identifier with one the caller chooses (null keeps the store's, so
    existing callers are unchanged), and `SlideRun` sets it to its own
    `slideId()`, empty by default, so no `SlideRun` export carries the slide
    path (Python bindings project 1, task 5). A direct caller of the writers
    must still set it.
- [Reporting implementation plan B](superpowers/plans/2026-11-21-reporting-b.md) —
  plan B for the `reporting` module: `GeoJsonExporter` (SDS 07 §7.5; UR-RES-8,
  UR-RES-11, UR-RES-15, UR-RES-18, UR-QA-3) streams a query's objects through
  `core::GeoJsonWriter` as QuPath-shaped features, with provenance, the layer,
  the effective labels marked standard or local, the measurements a
  `ColumnSchema` selects (later-stage ones as `<stage>/<name>` keys; non-finite
  values left out) and, with `includeParent(true)`, `parentId`
  (`GeoJsonWriter::writeFeature` overload, SDS 01 and SDS 08). `CsvWriter` and
  the exporter share one export driver (`.partial` file, progress,
  cancellation, name cache). `coordinatePrecision` and `quPathCompatible` are
  dropped from the design. **In progress** on `feat/reporting-b`.
  - **Open (layered GeoJSON import).** A layered GeoJSON import mode in
    `storage` that maps features to layers by name and restores parent edges
    from `parentId` (UR-RES-15, user decision 2026-11-21). Today
    `GeoJsonImporter` puts every feature into one target layer, so the export
    round trip keeps geometry, classification and measurements only.
  - **Open (twin edge cases in column resolution).** Found in the re-review of
    plan B (SDS 07 §7.2):
    1. A baseless pair `n.um` + `n.um2` exports only `n.um2`; `n.um` is never
       written under any unit policy (one twin per base).
    2. Under `PixelsOnly` a baseless twin gives an empty base column `n` in CSV
       and no key in GeoJSON, so the twin's value is hidden.
    3. CSV skips a baseless twin whose base equals a fixed column name (for
       example `layer.um2` alone).
    Possible fix: let a base keep both twins, and write a baseless twin's own column
    under every policy.
- [Reporting implementation plan C](superpowers/plans/2026-11-21-reporting-c.md) —
  plan C for raster export and label masks (SDS 07 §7.6). Task 1 adds storage's
  opt-in OME-TIFF pyramid layout (`PyramidLayout::OmeSubIfds`, SDS 03 §3.8),
  which SlideIO's `OMETIFF` driver opens with every level. Task 2 adds
  `RasterTiffWriter`, which writes any tile raster source as a lossless
  pyramidal OME-TIFF; Task 3 `makeLabelMaskSource`, a label-mask tile source
  driven by an object query; both are in the data library. Task 4 adds the
  `masks` engine module: `rasteriseLabels`, a lazy label-mask scene, and
  `MaskWriter`, which writes a label mask or processing map, given as a SlideIO scene, through `RasterTiffWriter`.
  **In progress** on `feat/reporting-c`.
  - **User decisions (2026-11-21).**
    1. Masks live in the engine library, as the `masks` module, not in
       `reporting`: `rasteriseLabels` and `MaskWriter` call SlideIO's DLLs,
       which embed OpenCV, and the data library must never load it.
       Everything that needs no SlideIO call stays in the data library.
    2. slideio-converter is not used: it writes only JPEG and JPEG 2000, and a
       label mask must be lossless. Masks are written by storage's lossless
       pyramid writer through `RasterTiffWriter`.
    3. Dropped from SDS 07's first draft: `rasteriseLabels`' `level`
       parameter, `MaskWriter::tileSize` and `pyramidLevels`, and
       `MaskCompression::Jpeg`; `MaskCompression` became `RasterCompression`.
  - **Open (physical resolution for `rasteriseLabels`' scene).** The scene
    reports resolution 0, so a mask written from it carries no pixel size
    unless the caller sets `MaskWriter::resolution()`. The store records the
    slide's calibration; the scene could report it.
  - **Open (SlideIO OME-TIFF compatibility on each SlideIO upgrade).** The
    masks tests read every written file back through SlideIO's `OMETIFF`
    driver; rerun them, and recheck the OME-XML attributes the layout relies
    on (SDS 03 §3.8), whenever the SlideIO submodule moves.
  - **Open (label-mask performance).** `makeLabelMaskSource` costs two SQLite
    reads per admitted object per tile when the query has no `label()` filter
    (`AnnotationStore::labelCount` and
    `labelAt`, through the store's connection pool) and a copy of its geometry
    (`ValueCursor` copies each `ObjectRecord` to relabel it). A dense mask, or a
    reduced read whose tiles each cover many objects, pays this for every object
    in every tile it meets. Possible fixes: read the effective first labels for a
    tile's objects in one query, and relabel without copying the geometry.
  - **Done (single-tile level reads in SlideIO's OME-TIFF driver).** SlideIO
    stretched a level that fits in one tile: the level's one tile rectangle is
    the level itself, but the driver read the whole 512×512 TIFF tile and
    `TileComposer::composeRect` resized it onto the level. `OTScene::readTile`
    now crops the tile (Booritas/slideio PR #102), the `extern/slideio`
    pointer includes the fix, and the OME layout no longer writes one-tile
    pages striped. The masks tests read both the base-level and the
    coarsest-level case back through SlideIO.
- **Python bindings project 1** —
  [design](superpowers/specs/2026-11-22-python-bindings-design.md),
  [plan](superpowers/plans/2026-11-22-slide-run.md). The C++ half of the Python
  bindings: the operation nondeterminism flag, the truncated-object count,
  `LabelImageOperation`, the pipeline file (`PipelineFile`, `ExportSpec`) and
  `SlideRun`, which runs a pipeline file against one slide scene and writes its
  exports atomically ([SDS 09](superpowers/specs/sds/09-run.md)), in a new
  engine module `run` that never links `algorithm`.
  **In progress** on `feat/slide-run`.
  - **Follow-up: the `slideio-process` CLI** (module design §5.3) over
    `SlideRun`: pipeline file, slide, scene, workspace and export directory as
    arguments; progress to the terminal; a clear exit code.
  - **Follow-up: batch processing** (design §8), each an addition around
    `SlideRun` that leaves the pipeline file unchanged: a batch store mode
    (rollback journal and an exclusive lock for cluster file systems), a status
    file per slide replaced atomically, a batch manifest of files and outcomes,
    `run_batch(pipeline, slides, parallel=N)` and a `status` command, and slide
    identifiers the researcher supplies in place of file names.
  - **Resolved for `SlideRun` exports (slide paths in exports).** The CSV and
    GeoJSON writers took the slide identifier from the store's provenance, the
    slide path, and a slide file name can carry patient identifiers (PHI under
    HIPAA, personal data under GDPR; the design's anti-goals forbid slide paths
    in exports). `SlideRun::slideId()`, empty by default, is now written in its
    place (`CsvWriter::slideId()`, `GeoJsonExporter::slideId()`); the label-mask
    and raster TIFF exports carry no identifier. Batch's researcher-supplied
    slide identifiers pass through `SlideRun::slideId()`.
  - **Accepted (store creation time in exports).** The provenance carries the
    store's creation time, so two `SlideRun`s of one file over one slide into
    two fresh workspaces give CSV and GeoJSON that differ in that one value;
    `SlideRun.ExportsAreDeterministic` blanks it before comparing. A second run
    over the same workspace is byte-identical. Ruled acceptable (2026-11-22):
    comparing two fresh workspaces may ignore only that value.
  - **Open (no multi-scene test slide).** `SlideRun.RefusesAWorkspaceOfAnotherSlide`
    checks the scene-index refusal with a scene index the single-scene test
    slide lacks; a test slide with two scenes would test it against a real
    second scene.
- [Multiresolution segmentation](superpowers/specs/2026-10-11-multiresolution-segmentation.md)
  — whether Baatz & Schäpe region merging fits this design. It does, seeded
  from a partition rather than from pixels: the fusion factor depends only on
  additive per-segment aggregates, so growth needs no pixels and the existing
  global-context contract carries it at level 0. **Decided** by
  [the design](superpowers/specs/2026-10-12-multiresolution-segmentation-design.md),
  which ships it as `segment.multiresolution`, the catalog's twenty-seventh
  operation (requirements 0.21 amends UR-SEG-9), with
  [its plan](superpowers/plans/2026-12-06-multiresolution-segmentation.md). The
  framework gains `Operation::accumulatedStateBytesOver`, so a state that grows
  with the level is reserved and refused before a run, and
  `Operation::resolveForRun`, through which `validate()` lets the operation
  derive its seed scale from the memory ceiling; `Pipeline::resolvedParameters`
  exposes it. The design's closing section records the amendments made while
  building it: lattice seeds with bounded per-seed minimax fields, the state
  declaration, the settled thresholds. **Implemented** on
  `feat/multiresolution-segmentation` (2026-12-06), not yet merged.
  - **Follow-up: persist the resolved bag** on the stage record, the resolved
    configuration of the
    [analysis-resolution note](superpowers/specs/2026-10-13-analysis-resolution.md)
    §5; until then a derived seed scale is reported by the pipeline only.
- [Object refinement](superpowers/specs/2026-12-10-object-refinement-design.md)
  — revisiting the objects an earlier stage stored: a stage selects them by an
  `ObjectQuery` (a measurement bound, a label, a region) and replaces each one
  no larger than a declared size by what a chain of operations segments inside
  it, none, one or several, each result linked to its source by the derived-from
  relation (UR-SEG-11, requirements 0.23). **Decided** by the design, with
  [its plan](superpowers/plans/2026-12-10-object-refinement.md). It ships as
  `segment.refine_objects` and `pixel.distance_weight`, the catalog's
  twenty-eighth and twenty-ninth operations, and extends the framework in four
  places: a layer read as a raster through a query
  (`StageDefinition::readsLayerAsRaster` with an `ObjectQuery`, recorded in the
  stage record's `query` key, rasterised through `makeFilteredObjectSource`);
  a provenance tag on emitted objects that becomes a derived-from edge, which
  `StageRunner` checks against the layer kinds before writing; `BlockChain`, a
  chain of catalog operations evaluated on an in-memory block; and the opt-in
  measurement kind `PlaneMean`, `plane.<i>.mean` over a segmenter's input
  planes. **Implemented** on `feat/object-refinement` (2026-12-11), not yet
  merged.
  - **Follow-up: bindings.** `reads_layers_as_raster` taking an `ObjectQuery`,
    an action helper that spells the `actions` JSON, and a third stage in
    `examples/nucleus_segmentation.py`, after the library merges.
  - **Follow-up: merge action.** Joining two raw objects that are fragments of
    one nucleus (SDS 06 §6.10).
- [Phase 0 foundations for an agent-driven server](superpowers/specs/2026-12-26-phase0-mcp-foundations-design.md)
  — a cancelled stage is recorded as such, operations and workspaces describe
  themselves as JSON (UR-EXE-10, UR-ALG-9, UR-API-8); arithmetic on planes,
  imports as stages and intensity measured under another layer's objects
  (UR-PIX-10 to UR-PIX-12, UR-SEG-13, UR-SEG-14, UR-RES-20, UR-RES-21,
  UR-STG-13).
  - **Resolved (cancellation outcome): a cancelled stage was recorded as
    failed, and the store did not say how a run ended.** **Effect on stored
    workspaces (QA/regulatory):** store format version 3. A version 2 store, and
    a version 1 store through version 2, is upgraded in place on its first
    writable open by this library (`Workspace::open`, or `Store::open` in
    `ReadWrite` mode). The upgrade adds two columns to `stages`, `outcome` and
    `counters`, both empty for the stages already there. A stage can now have
    the new status value `Cancelled` (4). Older library versions then refuse the
    store as a newer format. A read-only open of a version 1 or 2 store
    (`Workspace::openReadOnly`, `Store::open` in `ReadOnly` mode) works, leaves
    it at its version, and reports an empty outcome and no counters. Archive a
    copy of an older store before opening it writable if it must stay readable
    by an older release.
  - **Resolved (imports as stages): an import had no stage definition, so it
    could not be declared, replayed or carried by a pipeline file.** **Effect on
    stored workspaces (QA/regulatory):** stage record version 2. A stage that
    imports a file is recorded with `stageRecordVersion` 2, a null `pipeline` and
    an `import` member that names the kind, the path, the label policy and the
    label values. Every other stage is still recorded as version 1, unchanged.
    This library reads both versions. The store format stays version 3 and
    nothing is migrated. A library that reads only version 1 opens such a store,
    but keeps the import stage by name only and cannot run it; it refuses a
    pipeline file that holds one. The counters of a stage completed by this
    library have three more keys, `objectsImported`, `labelsRegistered` and
    `featuresSkipped`; counters already stored keep their eight.
  - **Known limit: label masks of `UInt32` or 64-bit integers.** SlideIO opens no
    TIFF of those types, so the import refuses such a mask. Reading `UInt32`
    needs a change in SlideIO.
  - **Known limit: `measure.intensity`, `measure.texture`, `measure.spots` and the
    declared object size.** An object with parts farther apart than `maximumObjectSizePx`, or
    whose pixels at the side of the walked rectangle lie under an object with a
    smaller id, is measured over the visible pixels and not counted truncated
    (SDS 06 §6.8).
  - **Follow-up: provenance of an imported file.** The stage records the path and
    the counts. The provenance a GeoJSON file carries is not stored.
- [Label rasters as geometry](superpowers/specs/2026-10-11-label-raster-geometry.md)
  — whether objects should be stored as an id-filled raster in HDF5 instead of
  polygons. Yes as a persisted companion to the object table: the anchor raster
  already exists per tile and pixel-local operations become trivial. No as a
  replacement, and no to HDF5. Design note; nothing amended.
- [Storage measurements](superpowers/specs/2026-10-10-storage-measurements.md)
  — the two measurements the spike left open, taken: the physical key scheme
  (2.39×), the annotation schemas (`WITHOUT ROWID`, interned measurement names,
  808 MB per slide), and the factor that dwarfs them both — annotation write
  order, at 24.6×. Raw logs and benchmark sources attached. SDS 03 is now
  freezable.
- [Spike findings, open questions 3 and 4](superpowers/specs/2026-10-07-spike-q3-q4-findings.md)
  — the two load-bearing questions, measured. Question 3 resolved **no**, and
  the "lazy pipeline exposed as a `Scene`" decision above now rests on the
  scene-source seam rather than on implementing `Scene` from outside; question 4
  resolved **yes**, with a 4.1x insert cost that made the physical-key change of
  SDS 03 §3.12 mandatory once UR-EXE-8 set a 30-minute bar. Consequences applied;
  two measurements remain open and are named in SDS 03 §3.12.
