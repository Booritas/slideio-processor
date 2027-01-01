# SDS 09 — `run`

**Module:** `run` · **Library:** `slideio-processor-engine` · **Depends on:** `core`, `config`, `pipeline`, `storage`, `reporting`, `workspace`, `masks` (and so SlideIO)

The whole-slide run: a pipeline file that describes what to do to a slide, and
`SlideRun`, which does it to one slide scene. Added by the slide-run work
(Python bindings project 1; design
[`2026-11-22-python-bindings-design.md`](../2026-11-22-python-bindings-design.md)
§4.1, §4.2 and §8). It is the single-slide entry point that the planned
`slideio-process` CLI, the Python bindings and later batch processing wrap.

Conventions in [00-conventions.md](00-conventions.md).

---

## 9.1 Dependencies

`run` is an engine OBJECT library, linked into the engine. It depends on
`workspace` (the workspace, its registries, `StageRunner`), `masks`
(`rasteriseLabels`, `MaskWriter`), `pipeline` (`PipelineSpec`,
`OperationCatalog`, the level table) and the data library (`reporting`'s writers,
`storage`'s registries, `core`, `config`).

It never depends on `algorithm`. A run reaches operations by name through
`OperationCatalog`, the same way `workspace` does, so the catalog's contents —
built-ins, a host's own operations, Python operations registered by the
bindings — can change without touching `run`. `src/CMakeLists.txt` fails the
configure if `slideio-processor-run` ever links `slideio-processor-algorithm`.
Its tests may link the algorithm test support (`tests/algorithm/support`, the
`test.disks` label-image operation); the library may not.

---

## 9.2 Pipeline file — `run/pipeline_file.hpp`, `run/export_spec.hpp`

A versioned JSON document describing one slide run completely, naming no slide.

```json
{ "formatVersion": 1,
  "requires": ["mylab.models"],
  "layers":  [ { "name": "tissue" },
               { "name": "nuclei", "parent": "tissue", "kind": "semantic" } ],
  "rasters": [ { "name": "prob", "type": "Float32", "planes": 1, "compression": "Deflate" } ],
  "stages":  [ <stage record of SDS 04 §4.2, stageRecordVersion 1, 2 or 3> ],
  "exports": [ { "kind": "csv", "file": "nuclei.csv", "layer": "nuclei", "measurements": ["area"] },
               { "kind": "geojson", "file": "nuclei.geojson", "layer": "nuclei" },
               { "kind": "labelMask", "file": "nuclei-mask.ome.tif", "layer": "nuclei" },
               { "kind": "rasterTiff", "file": "prob.ome.tif", "raster": "prob" } ] }
```

- **`requires`** lists Python modules that provide operations. C++ treats it as
  opaque: a host that can import Python modules loads them before the run
  resolves operations; the C++ CLI, which cannot, fails naming the first
  operation the catalog lacks.
- **Defaults.** A layer's `parent` defaults to the pixel layer and its `kind` to
  `"semantic"` (the other kind is `"primitive"`, which has no parent); a raster's
  `compression` to `RasterDeclaration`'s default, Deflate; a CSV export without
  `measurements` exports every measurement (`ColumnSchema::standard().allMeasurements()`).
- **Stages** are kept as the records they are, unknown keys included (the
  optional `nondeterministicOperations` of SDS 04 among them). Every layer and
  raster a record names (in `readsLayers`, `writesLayers`, `annotatesLayers`,
  `restrictToLayer`, `readsLayersAsRaster`, `selectsObjects`, `writesRaster` and
  `readsRasters`)
  must be one the file declares, the pixel layer excepted: a run declares only
  the file's layers and rasters (9.3 step 3), so an undeclared name would
  otherwise fail after the workspace was created. The names are resolved to ids
  when the file is run.
- **An import stage** (UR-STG-13) is a record of version 2: `pipeline` is null and
  `import` names the kind, path, label policy and label values (SDS 04 §4.2). The
  file's own `formatVersion` stays 1. Its path is a default that
  `SlideRun::importPath` replaces per run (9.3), so one file still serves many
  slides. `fromWorkspace` copies the path the workspace's stage was declared with.
  Such a path can carry a patient identifier in its file name (PHI under HIPAA,
  personal data under GDPR), so review it before sharing a pipeline file taken
  from a workspace.
- **An object stage** (UR-STG-14) is a record of version 3: `pipeline` is null,
  `selectsObjects` names the layer and filters of its objects, and `objectRule` the
  rule and its parameters (SDS 04 §4.2).

`class PipelineFile` (copyable, pimpl): `fromJson(const char*)`,
`load(const char* path)`, `toJson(char*, int32_t)` sized as
`PipelineSpec::toJson` is, the builders `require` and `addExport`,
count-and-index readers for requires, layers (name, parent or null, kind),
rasters (`RasterDeclaration`), stages (name, record JSON) and exports, `equals`,
and `fromWorkspace(Workspace&)`, which takes every non-pixel layer, every raster
and every stage record of a development workspace. The raster registry cannot
report a raster's compression, so `fromWorkspace` omits it and the default
applies when the file is loaded. A workspace in which two stages write the same
raster is refused with `InvalidArgumentError`, as `fromJson` would refuse the
file; the message names the raster and both stages. This includes a workspace
whose abandoned stage still declares the raster another stage completed: the
remedy is to redeclare one of the two stages under its own name with another
raster (or with none, when its rule or pipeline writes no raster) in a writable
workspace, since neither `StageRegistry` nor `PipelineFile` removes a stage. `fromJson(toJson(x))` gives an equal file.

`class ExportSpec` (copyable, pimpl): `kind()` (`enum class ExportKind { Csv,
GeoJson, LabelMask, RasterTiff }`), `file()`, `layer()`, `raster()`, and the
measurements by count and index; built through a named constructor per kind
(`csv`, `geoJson`, `labelMask`, `rasterTiff`) and, for CSV, `measurement()`.

**Refused by `fromJson`** with `InvalidArgumentError`: a wrong `formatVersion`;
a missing, mistyped or unknown member; an unknown export kind; duplicate layer,
raster, stage or export-file names (export files compared case-insensitively);
a layer parent that is not an earlier layer; a stage record whose version is not
1, 2 or 3; a stage whose `pipeline` does not
parse with `PipelineSpec::fromJson`; an import stage whose `pipeline` is not null
or whose `import` is malformed (the message names the member); an object stage whose
`pipeline` is not null, whose `selectsObjects` names no layer or whose `objectRule`
is malformed; an export `file` that is empty, `.` or
`..`, contains `/`, `\`, `:` or a control character, ends in `.`, a space or
`.partial` (any case: the writers' temporary name), or is a Windows device name
(CON, PRN, AUX, NUL, COM1 to COM9, LPT1 to LPT9, any case, with or without an
extension); any string holding a NUL (`\u0000`), which read as a C string would
end early; a stage record naming a layer or raster the file
does not declare (the message names the stage and the member); two stages naming
the same raster in `writesRaster`, since a raster has one writer (the message
names the raster and both stages); and an export
naming a layer or raster the file does not declare. Messages name stages,
layers, rasters, export kinds and members at fault; project decision 2026-11-23 lets messages carry
paths and argument values, but these validation messages need neither.

---

## 9.3 `SlideRun` — `run/slide_run.hpp`

```cpp
class SlideRun {                                       // ThreadConfined, pimpl
public:
    SlideRun(const PipelineFile& file, const char* slidePath, int32_t sceneIndex,
             const char* workspacePath, const char* exportDirectory,
             const Configuration& configuration);
    SlideRun& progress(ProgressObserver* observer) noexcept;
    SlideRun& cancellation(const CancellationToken& token) noexcept;
    SlideRun& slideId(const char* id);                 // default ""
    SlideRun& pixelSizeMicrons(double micrometres);   // level-0 pixel size; finite, above 0
    SlideRun& useSlidePixelSize() noexcept;           // clear the override; last call wins
    SlideRun& importPath(const char* stage, const char* path);  // the file one import stage reads
    SlideRunResult run();
};
```

**The pixel size (UR-SEG-6, UR-STG-8).** `pixelSizeMicrons(micrometres)` sets the level-0
pixel size, in micrometres, that the stages measure with and the label-mask and raster TIFF
exports are tagged with, in place of the slide's own. It is validated at the call: not
finite or not above 0 is an `InvalidArgumentError` whose message,
`pixelSizeMicrons: the pixel size must be a finite number above 0, got <value>`, names the
value (project decision 2026-11-23), and the run is unchanged. At `run()` it is passed to
`Workspace::create` or `Workspace::open` (04 §4.1), so it is stored in the workspace and a
change from the stored value marks every stage stale, which step 4 then re-runs.
`useSlidePixelSize()` makes `run()` clear the stored override after the workspace is
opened or created (`Workspace::clearPixelSize()`), which marks every stage stale when one was
stored. The last of the two calls wins; with neither, the workspace keeps what it has.
Both are ThreadConfined; `useSlidePixelSize` does not throw. `SlideRun.PixelSizeOverrideApplied`,
`UseSlidePixelSizeClears`, `LastPixelSizeCallWins` and `InvalidPixelSizeRefused` test them.

The pixel size is committed, with its stale-marking, when the workspace is opened or created in
step 2 of `run()`, before the file's layers and stages are declared (step 3). A later refusal (for
example a declaration that conflicts with the workspace) therefore leaves the change stored and
the stages stale; the next run re-runs them.

**The import path (UR-STG-13).** `importPath(stage, path)` replaces the path of one
import stage for this run; the kind, the label policy and the label values stay the
file's. It is callable once per stage, and a later call for the same stage
replaces the path. A null or empty argument is an `InvalidArgumentError` at the
call. The names are checked in step 1 and the paths applied in step 3. The path is
part of the stage's declaration, so a run with another path than the workspace
holds marks the stage and its dependents stale, and step 4 re-runs them. So does a
later run without the call, which declares the file's own path again.

The slide, the scene index, the workspace directory and the export directory
are run arguments; the file names none of them. The constructor opens nothing
and refuses only null or empty paths and a negative scene index.

`run()` works in five steps, in this order.

1. **Validate operations.** For every operation of every stage, in file order,
   `OperationCatalog::isRegistered` must hold; the first that does not is an
   `InvalidArgumentError` naming the operation and its stage. Then each is built
   with `OperationCatalog::create(name, parameters)`, whose errors propagate.
   Nothing has been created yet: a bad file leaves no workspace and no export
   directory. Validation must come before declaration (step 3): an operation
   unregistered when its stage is declared counts as deterministic, so its
   stage record would lack the `nondeterministicOperations` key (SDS 04).
   An object stage's rule is validated the same way, with
   `OperationCatalog::isRule` and `createRule`. A rule named in a pipeline and an
   operation named as an `objectRule` are refused as being of the other kind, not as
   unregistered.
   When every rule has been built, each object stage's written raster is checked
   against `OperationCatalog::ruleWritesRaster`. A stage whose record writes a
   raster its rule does not, a rule that writes a raster its stage does not
   declare with `writesRaster`, and a declared plane type or plane count other
   than the rule's are each an `InvalidArgumentError` naming the stage, the rule
   and, when the stage declares one, the raster. The runner's gate refuses the
   same three, but only once the stages before the object stage have run.
   An import stage has no operations to validate. Every `importPath()` must name
   an import stage of the file; another name is a `StageError` naming it.
2. **Open or create the workspace.** The workspace exists when its directory
   holds a store file, `<workspace>/workspace.store`, which is what
   `Workspace::open` requires (Workspace's fixed layout, SDS 04 §4.1). For an
   existing workspace, a `slidePath` that does not exist fails the run with
   `IoError` "SlideRun: the slide cannot be found", naming the slide by its path. Otherwise
   the store alone is opened with `Store::open(..., OpenMode::ReadOnly)` and its
   provenance read, as `Workspace`'s own scene check does; no slide is opened,
   so the run opens the slide once, through `Workspace::open`. When the recorded
   slide is not `std::filesystem::equivalent` to `slidePath` (a recorded slide
   that has moved or been deleted is equivalent to nothing), or its scene index
   differs, the run is refused with an `InvalidArgumentError`
   whose message, `SlideRun: the workspace (<workspace>) belongs to another slide
   or scene than the slide (<slide>), scene <index>`, names the workspace and the
   slide given to the run by their paths (SDS 00 "Paths in diagnostics"). A refused run leaves the store's contents,
   its stage records and every file other than SQLite's `-wal` and `-shm`
   sidecars unchanged, and creates no other file or directory. The sidecars are
   SQLite's housekeeping, not data: the read-only open may create or touch them,
   as any viewer's open does, but it takes no writer lock, clears no scratch
   and migrates no store. `SlideRun.RefusesAWorkspaceOfAnotherSlide` snapshots
   every file and directory of a cleanly closed workspace (no sidecars) and
   compares their bytes after each refusal, sidecars excepted, with the stage
   records. `SlideRun.AMovedSlideNamesItsPath` moves the slide of a
   workspace: a run naming the old path gets the `IoError`, a run naming the new
   path the refusal, and both messages name their path. Otherwise
   the workspace is opened with `Workspace::open`. Any other path is made with
   `Workspace::create`.
3. **Declare.** Each layer of the file is declared through `LayerLifecycle`,
   unless the workspace has a layer of that name: it is reused when it has the
   same kind and, for a semantic layer, the same parent, and refused otherwise
   with an `InvalidArgumentError` naming it. Each raster likewise, compared by
   plane type and plane count. Then every stage is built with
   `detail::stageFromRecord`, an import stage with its `importPath()` when the run
   has one, and declared with `StageRegistry::declare`. An
   identical declaration changes nothing; a changed one rewrites the record and
   marks the stage and its dependents stale, by the existing rules (SDS 04 §4.3).
   *Known limit.* Every stage is declared before any runs, and `stageFromRecord`
   resolves the label an object stage selects by. On a new workspace a file whose
   object stage selects by a label that a stage of the same file registers is
   therefore refused here with an `InvalidArgumentError`, and a retry is refused the
   same way, because the classifying stage never runs. Standard labels are not
   affected. The way around it is to select by the measurement `class` that the
   classifying stage asserts (`measurementAtLeast` and `measurementAtMost` see
   asserted values) and to name that stage with `dependsOn`.
4. **Run stages.** Repeatedly, the first stage in file order that is not
   `Complete`, or is stale, and is runnable runs with a `StageRunner`. When
   stages still need running but none is runnable, the first of them is refused
   with a `StageError` naming it and its `RunBlocker` (the unresolved or blocking
   dependency's name included). Workspace stages the file does not name are left
   alone. The staleness graph is acyclic, so the loop ends.
   An import stage runs like any other. Its file is opened only here, so a missing
   one is the `StageError` of SDS 04 §4.4, after the stages before it have run.
5. **Write exports.** The export directory is made when missing. Each export is
   written to `<file>.partial` in it and renamed onto `<file>` only once
   complete; the writers own that protocol (SDS 07 §7.3, §7.6), so `SlideRun`
   passes them the final path. The kinds map as follows:

   | Kind | Writer | Reads |
   |---|---|---|
   | `csv` | `CsvWriter`, schema `ColumnSchema::standard()` with the listed measurements, or `allMeasurements()` | `ObjectQuery().layer(layer)` |
   | `geojson` | `GeoJsonExporter`, default schema | `ObjectQuery().layer(layer)` |
   | `labelMask` | `rasteriseLabels` over the scene's full level-0 rect, then `MaskWriter` | the layer's objects |
   | `rasterTiff` | `RasterTiffWriter`, named after the raster | `RasterRegistry::sourceFor(raster)` over the whole scene, at the scale of `writtenAtLevel` in the scene's level table, or at `writtenScale` when the two differ by one level-0 pixel or more, as for a density grid: one sample per cell |

   The label mask and the raster carry the workspace's pixel size when it has one:
   the override when one is stored, else the slide's x pixel size, which is
   the x resolution alone, so an anisotropic slide keeps its x tag, when the slide
   reports one; for the raster, times the scale it is exported at. A workspace with no
   override tags exactly as before the override existed.

   **Exports do not check staleness** (UR-SEG-6; SDS 04 §4.1, "The pixel size
   override"). `SlideRun` re-runs stale stages in step 4 before it writes, so its
   exports carry values computed under the pixel size in effect; a direct
   `writeExport` or Python `Workspace.export` after a pixel-size change and before the
   stages re-run writes CSV and GeoJSON with the old stored micrometre values and a
   TIFF with the new tag.

   **No slide path in any export.** The workspace records the slide path, and a
   slide file name can carry patient identifiers (PHI under HIPAA, personal data
   under GDPR; the design's anti-goals forbid slide paths in exports). Every CSV
   and GeoJSON export is written with `slideId(id)` set to the run's
   `slideId()`, empty by default, so its provenance carries that id in place of
   the path (SDS 07 §7.3, §7.5); the rest of the provenance is unchanged. The
   label-mask and raster TIFF exports carry no identifier at all: their OME-XML
   holds only the image name (the raster's name, or empty for a mask) and the
   pixel size. `SlideRun.ExportsCarryNoSlidePath` checks every export file's
   bytes for the path as given, its absolute form and its file name. An export naming a layer or raster the
   workspace lacks, or a raster no stage has written, is an
   `InvalidArgumentError` naming it.

   **`writeExport` — `run/workspace_export.hpp`.** Step 5's writing of one export
   is a free function, `ExportResult writeExport(Workspace&, const ExportSpec&,
   const char* path, const char* slideId, ProgressObserver*, const CancellationToken&)`
   (concurrent readers of the workspace are allowed; one `writeExport` per
   workspace at a time, and none during a stage run of it), which `SlideRun`
   calls for each export and the Python bindings call for a workspace export. It writes the
   kind's file to `path`, the full path, through the writer of the table above,
   so a workspace export is byte-identical to the run's (CSV and GeoJSON provenance
   aside, which is the store's, not the call's). It reads the workspace only, so a
   read-only workspace works; it makes no directory (the parent of `path` must
   exist), and a null `slideId` is `""`. Refusals are `InvalidArgumentError`
   starting `"writeExport: "`: a null or empty `path`, a layer or raster the
   workspace does not hold, a raster no stage has written, each naming it. A
   cancelled write returns the writer's `ExportResult` with `wasCancelled()`
   true and leaves no file; `SlideRun` turns that into its `CancelledError`
   and keeps its own directory creation and pre-export checks.
   `WorkspaceExport.*` tests it.

**Progress and cancellation.** The observer and token are forwarded to every
`StageRunner` and every writer, and the token is also checked before each
export. A cancelled run throws `CancelledError`. A writer removes its partial
files when cancelled or failing, so no `.partial` file is left; an export file
a previous run completed is left as it was, because a rename replaces it only
on completion.

**The workspace** is closed when `run()` returns or throws, so its writer lock
is released and a second `SlideRun` over it, or a `Workspace::open`, can follow.

**Messages** name the file's entities — stages, layers, rasters, operations,
export kinds, and, by the project decision of 2026-11-23 (the software runs in a secure
environment: messages may carry paths and argument values), the paths and argument values
a refusal concerns, as the workspace refusals of step 2 and the `pixelSizeMicrons`
refusal do. Errors from the workspace,
the runner and the writers propagate as they are.

**Determinism (UR-QA-3).** A second run of an unchanged file runs nothing and
rewrites byte-identical CSV and GeoJSON. Two runs of one file over one slide
into two fresh workspaces give CSV and GeoJSON that differ only in the
provenance's store creation time (`created_at_unix_ms` / `createdAtUnixMs`),
which SDS 07 §7.1 rule 2 carries in every export; `SlideRun.ExportsAreDeterministic`
blanks that one value and compares the rest byte for byte.

---

## 9.4 `SlideRunResult` — `run/slide_run_result.hpp`

Copyable, pimpl, count-and-index accessors:

- per stage, in file order: `stageName`, `stageRan` (false when it was
  `Complete` and current), `stageObjectsWritten`, `stageTruncatedObjects` and
  `stageDroppedPixels` (`StageRunner::objectsWritten()`, `truncatedObjects()`
  and `droppedPixels()` of its run; 0 when it did not run). The truncated count
  is one per dropped tile view, not per distinct object (SDS 05, 5.5): at least
  one per truncated object, possibly more, depending on the tile size; 0 means
  nothing was dropped. The dropped-pixel count is the pixels of the stage's
  analysis level its operations left out of every object because no marker
  reaches them (`segment.watershed` with `unreachedForeground` `"Drop"`), inside
  the stage's restriction, each counted once, so it does not depend on the tile
  size; 0 means nothing was dropped. `stageRemovedObjects`,
  `stageKeptWholeObjects` and `stageOversizeObjects` (`StageRunner::removedObjects()`,
  `keptWholeObjects()` and `oversizeObjects()`; 0 when it did not run) are what a
  `segment.refine_objects` stage removed, left whole and found oversize, each
  object counted once, so independent of the tile size (SDS 05, 5.5).
  `stageObjectsImported` (`StageRunner::objectsImported()`) is the number of
  objects an import stage stored, equal to its `stageObjectsWritten`, and 0 for a
  stage with a pipeline or one that did not run. `stageObjectsAnnotated` and
  `stageObjectsSkipped` (`StageRunner::objectsAnnotated()` and `objectsSkipped()`)
  are the selected objects an object stage's rule annotated and skipped, 0 for any
  other stage and one that did not run;
- per export, in file order: `exportFile` (the plain name of the file) and
  `exportBytes` (`ExportResult::bytesWritten()`, the file's size).

A run that throws returns no result.

---

## 9.5 What batch processing adds later

The first version runs one slide in one process (design D5). Batch processing
is a set of additions around `SlideRun`, none of which changes the pipeline
file (design §8):

- **Batch store mode:** a storage open option using SQLite's rollback journal
  and an exclusive lock for the whole run, for cluster file systems where WAL
  is unreliable.
- **Status file per slide:** queued, running (stage and progress), done, failed
  (error type and message), replaced atomically; a clear exit code. `run()`'s
  five steps are where it would be updated.
- **Batch manifest:** for every slide, the files written and the outcome, from
  `SlideRunResult`.
- **`run_batch(pipeline, slides, parallel=N)`** on a workstation, and a
  `status` command reading the status files on a cluster.
- **Slide identifiers:** exports and the manifest name slides by an ID the
  researcher supplies, never by file name. Each slide's id reaches its exports
  through `SlideRun::slideId()` (§9.3).
