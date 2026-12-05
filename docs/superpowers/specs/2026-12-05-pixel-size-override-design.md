# Pixel-size override on the workspace — design

Status: draft, 2026-12-05. Library branch `feat/pixel-size-override`; then a re-pin and
binding, CLI and example changes in slideio-processor-python.

## 1. Why

Plain TIFF files often carry a 72 or 96 dpi default in place of a real pixel size. SlideIO
reports it, and the library uses it as the level-0 pixel size: 72 dpi reads as 352.8 µm.
On MoNuSeg `TCGA-AO-A0J2-01A-01-BSA.tif` (really 0.25 µm per pixel) a 230-pixel nucleus
came out in `nuclei.csv` as `area.um2` = 28,623,996.9 instead of 14.4.

`examples/nucleus_segmentation.py` already notices such values and uses 0.25 µm (or
`--pixel-size-um`) for its own sizes and console figures. But the micrometre measurements
are computed inside the library from the slide's metadata, so the CSV and GeoJSON disagree
with the script and are wrong by a factor of about 2 million in area. The caller has no way
to tell the library the real pixel size.

## 2. Goal

A caller can set the level-0 pixel size of a workspace's scene. Every place where the
library now uses the slide's reported resolution for that workspace uses the set value
instead, so every calibrated output of a workspace-bound run agrees with it.

## 3. Non-goals and anti-goals

- **No guessing in the library.** Without an override the library uses what SlideIO
  reports, as now, implausible or not. (Decided: the alternative, treating values above
  20 µm as unknown, would put a magic threshold in a general library and drop the
  calibration of legitimate low-magnification images.) The 20 µm rule stays in the
  example scripts.
- **Not in the pipeline spec or pipeline file.** Pixel size is a property of the scan,
  not of the analysis. A pipeline file reused on a correctly calibrated slide must not
  carry an override with it. (Decided, option 1 of the two offered.)
- Not for anisotropic pixels: one value, used for x and y.
- Not for APIs that have no workspace: the standalone `Pipeline`/`Executor`, a pipeline
  used as a scene (`PipelineSceneSource`), and the second scene `measure.measure` reads
  keep using their scene's metadata, unless the caller sets `Pipeline::pixelSizeMicrons`
  itself; then the lazy scene's resolution metadata reports the override too, so a file
  written from it agrees with its objects (review of 2026-12-05).
- Anti-goal: a workspace whose stored micrometre values were computed with one pixel size
  while the workspace now claims another, without any stage being marked stale.

## 4. Behaviour

### 4.1 Setting it

- `Workspace::create` (both overloads) and `Workspace::open` (both writable overloads)
  accept an optional level-0 pixel size in micrometres. Existing calls compile and behave
  as now.
- Python: `Workspace.create(..., pixel_size_um=None)` and
  `Workspace.open(..., pixel_size_um=None)`.
- `SlideRun` gets a setter, `pixelSizeMicrons(double)`, used for the workspace it creates
  or opens. Python: `SlideRun(..., pixel_size_um=None)`. CLI:
  `slideio-processor run ... --pixel-size-um <µm>`.
- `openReadOnly` takes none; it reports the stored value.
- A value that is not finite or not above 0 raises `InvalidArgumentError` naming it,
  before anything is created or changed.
- A query on the workspace reports the pixel size in effect and where it came from (the
  override, or the slide), so a caller and the bindings can show it. Python:
  `Workspace.pixel_size_um` (float or None) and whether it is overridden.

### 4.2 Stored

- The override is stored in the store's existing `meta` key-value table under a new key.
  The DDL does not change, so the store format stays version 2 (`store_format.hpp`: only
  schema changes need version 3).
- Absent key: no override; the slide's metadata is used.
- A library built before this change ignores the key. Stored measurements stay as they
  were written; a stage that such a library re-runs uses the slide's metadata. This is
  documented, not prevented.

### 4.3 Changing it

On a writable open (or a `SlideRun`), comparing the requested value with the stored one:

| Requested | Stored | Result |
|---|---|---|
| none | anything | stored value kept, nothing marked |
| v | none, and v differs from the slide's own value | v stored, every stage marked stale |
| v | none, and v equals the slide's own value | nothing stored, nothing marked; the query reports "from the slide" |
| v | v | nothing changes |
| v | w ≠ v | v stored, every stage marked stale |

  "The slide's own value" is `pixelSizeMicronsFromResolution` of the scene's resolution:
  0 for an uncalibrated or anisotropic scene, so any v differs from it. *(Builder-check
  call.)*
- There is also an explicit way to clear the override (return to the slide's metadata):
  a live method on an open, writable workspace (C++ `clearPixelSize()`, Python
  `Workspace.clear_pixel_size()`), and a `SlideRun` option with a CLI flag
  (`--slide-pixel-size`) that clears before the run. Clearing a stored value marks every
  stage stale; clearing when nothing is stored does nothing. *(Builder-check call.)*
- Setting a value is only through `create`, `open` and `SlideRun`; there is no live
  setter. `clearPixelSize()` is the one live mutation, and it is the one refused during a
  long call. *(Builder-check call: smaller API, one way to set.)*
- Equality is exact on the double.
- Comparing with the slide's own value when nothing is stored avoids marking stages stale
  when the override merely restates the metadata.
- "Every stage" is all declared stages, complete or not; marking uses the existing
  staleness machinery (UR-STG-8), so a stale stage re-runs on its next `run_stage` or
  `SlideRun` and its dependents follow.
- The change and the marking are one store transaction.
- Changing the value while a long call (stage run, export) runs on the same workspace is
  refused as other mutations are.

### 4.4 Used

For a workspace with an override, the override replaces `scene->getResolution()` in:

- the micrometre measurements (`.um`, `.um2`) of every segmenter's objects
  (`executor.cpp` → `FinishingSink`, `measurement_finish.cpp`);
- `OperationContext::pixelSizeMicrons()`, which built-in and Python operations read
  (Python `TileContext.pixel_size_um`);
- the resolution tag of the label-mask and raster TIFF exports
  (`workspace_export.cpp`).

Everything else is unchanged: tile geometry, levels and all pixel parameters.

### 4.5 Exports of stale stages

Exports do not check staleness, as today (decided). After a pixel-size change and before
the stages re-run, a direct `Workspace.export` writes the CSV/GeoJSON with the micrometre
values stored under the old pixel size, while a label-mask or raster TIFF export already
carries the new resolution tag. `SlideRun` and the example scripts re-run stale stages
before exporting, so they are not exposed. The workspace and export documentation says so.

## 5. The example scripts (slideio-processor-python)

`nucleus_segmentation.py` and `tissue_detection.py` make the workspace use the pixel size
they use themselves (from `--pixel-size-um`, else the slide's). They differ for a slide that
reports an implausible or no pixel size: `nucleus_segmentation.py` assumes 0.25 µm for a
value above 20 µm; `tissue_detection.py` makes no assumption (owner decision 2026-12-05): it
ignores its size filters, leaves the workspace on the slide's value and warns that the µm
columns follow it unless `--pixel-size-um` is given. Otherwise:

- when it differs from what the slide reports, they pass it to `Workspace.create`/`open`;
- otherwise they pass none, and on a reused workspace that holds an override they call
  `clear_pixel_size()` (so a run without `--pixel-size-um` does not inherit an earlier
  run's value). *(Builder-check call.)*

They print the pixel size in effect and whether it overrides the slide. The CSV and GeoJSON micrometre columns then
match the console. `examples/nucleus_segmentation.md` drops any note that the CSV uses the
slide's value, and its option reference says the override also reaches the exports.

## 6. Documents

- Requirements (0.20): amend UR-SEG-6 so calibrated units use the resolution metadata
  reported by SlideIO *or the pixel size the caller sets on the workspace*; record the
  decision in §17's table.
- SDS: the workspace section (create/open/openReadOnly, the meta key, staleness on change),
  the store section (the new meta key), the execution section (where the pixel size comes
  from), the export section (resolution tag). Traceability updated.
- README (library and bindings): the new parameter.

## 7. Tests the change must have

- Override applied: a segmenter stage on a scene reporting 352.8 µm with an override of
  0.25 writes `area.um2` = area px × 0.0625; the CSV and GeoJSON exports carry it; the
  label-mask and raster TIFF resolution tags are 0.25 µm (× the level scale for rasters).
- `OperationContext::pixelSizeMicrons()` returns the override (C++ and a Python operation).
- No override: behaviour identical to today, including a scene with no resolution (no
  micrometre values).
- Persistence: reopening without a value keeps the override; `openReadOnly` reports it.
- Each row of the table in 4.3, including "restates the slide's value" and clearing;
  dependents of a marked stage are stale; a stale stage re-runs and rewrites its values.
- Invalid values (0, negative, NaN, infinity) refused before any change.
- Refused during a long call.
- An existing version-2 store without the key opens and behaves as today; the golden
  fixtures are unchanged.
- Python: `pixel_size_um` on `Workspace.create/open` and `SlideRun`; the CLI flag; the
  example scripts' tests check that the CSV `area.um2` equals area px × pixel².

## 8. Left to the builder

- Exact C++ spelling: overloads, an options struct, or a setter on the workspace
  (source compatibility of existing calls is required).
- The meta key's name and the query's exact shape.
- How the override reaches the executor: stage runs build `Pipeline(workspace.scene(), ...)`
  (`stage_runner.cpp`) and `executor.cpp` reads the scene's resolution; an internal
  binding next to `pixelSizeMicrons` is expected.
- `scenePixelSizeMicrons` and `sceneIsCalibrated` (`measure.cpp`) take no workspace and
  stay as they are.
