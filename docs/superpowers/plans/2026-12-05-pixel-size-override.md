# Pixel-size Override on the Workspace Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A caller can set the level-0 pixel size of a workspace's scene. Micrometre measurements, `OperationContext::pixelSizeMicrons()` and the TIFF exports' resolution tags then use it instead of the slide's metadata. The Python bindings, `slideio-processor run` and the example scripts pass it.

**Architecture:**
- `Pipeline` gets an internal-use override that the executor prefers to the scene's resolution.
- The workspace stores the override in the store's `meta` table, applies the change table of spec §4.3 on create/open (a change marks every stage stale, in one batch), and hands the value to every stage run and to the TIFF exports.
- `SlideRun` and the bindings pass it through.

**Tech Stack:** C++17, GoogleTest, CMake/Conan (`./build.sh`, `./run-tests.sh`); Python 3.12, pybind11 wheel, pytest.

**Spec:** `docs/superpowers/specs/2026-12-05-pixel-size-override-design.md` (in slideio-processor, commit `a807573`)

## Global Constraints

**Where the work happens:**
- Library: the developer checkout `D:/Projects/slideio/slideio-processor`, branch `feat/pixel-size-override` (already created; the spec is its first commit). Leave the untracked `docs/algorithms/` and `tmp/` alone.
- Bindings, CLI, examples: `D:/Projects/slideio/slideio-processor-python`, on `main`. Its `main` has two local unpushed commits (`06b5c90`, `c9d99c5`); build on top of them and push nothing.

**Units and values:**
- The override is the level-0 pixel width in micrometres, one value for x and y.
- Valid: finite and > 0. Anything else (0, negative, NaN, ±infinity) raises `InvalidArgumentError` naming the value, before anything is created, opened for writing or changed.
- "The slide's own value" is `pixelSizeMicronsFromResolution(x, y)` of the scene's resolution in metres (0 when uncalibrated or anisotropic).
- Equality between values is exact `double` equality.

**Behaviour fixed by the spec:**
- No override: behaviour identical to today, implausible slide values included. The library never guesses.
- Not in `PipelineSpec` or the pipeline file.
- The store format stays version 2: the DDL and the golden fixtures under `tests/storage/data/` do not change. The override is one `meta` row.
- Exports do not check staleness.
- `measure.measure`'s second scene, the standalone `Pipeline`/`Executor` (when nobody sets the override) and `PipelineSceneSource` used as a scene keep their scene's metadata.

**Header comments:**
- New source and test files start with `// Requirements: UR-SEG-6, UR-STG-1, UR-STG-8`. Existing files keep their header and add a requirement only if they gain one.

**Pushes and merges:**
- Nothing is pushed or merged to `main` without the owner's explicit go-ahead. Task 5 stops for it.

## Review Focus

1. **Reusing a workspace without `--pixel-size-um` after a run with it.** The scripts must clear the stored override rather than inherit it. Pinned by `test_reused_workspace_drops_old_override` (Task 6).
2. **An override equal to the slide's own value on a fresh or un-overridden workspace.** Nothing is stored and no stage is marked stale. Pinned by `WorkspacePixelSize.RestatingSlideValueStoresNothing` (Task 2).
3. **A bad value on `open` of an existing workspace.** It is refused, with the stored override and every stage's state unchanged. Pinned by `WorkspacePixelSize.InvalidValueChangesNothing` (Task 2).
4. **A raster written at a level above 0.** Its TIFF resolution tag is the override × the level scale. Pinned by `WorkspaceExportPixelSize.RasterTagUsesOverrideTimesScale` (Task 3).
5. **An uncalibrated slide (no resolution) with an override.** The `.um`/`.um2` measurements appear, as on a calibrated slide. Pinned by `StagePixelSize.OverrideCalibratesUncalibratedSlide` (Task 3).

---

### Task 1: `Pipeline::pixelSizeMicrons` override in the executor

**Files:**
- Modify: `include/slideio/processor/pipeline/pipeline.hpp`, `src/pipeline/pipeline.cpp`, `src/pipeline/detail/pipeline_impl.hpp`
- Modify: `src/pipeline/executor.cpp:498` (the finishing sink and `bindings.pixelSizeMicrons`), `src/pipeline/detail/pipeline_scene_source.cpp:273`
- Test: `tests/pipeline/test_pixel_size.cpp`

**Interfaces:**
- Produces: `Pipeline& Pipeline::pixelSizeMicrons(double micrometres);`
  - 0 (the default) means "the scene's own value".
  - A positive finite value replaces it for the measurements' micrometre twins and for `OperationContext::pixelSizeMicrons()`.
  - A negative value or a non-finite one throws `InvalidArgumentError` naming the value; the pipeline is unchanged.
  - Documented like the other setters (thread-safety ThreadConfined, requirement UR-SEG-6).

- [ ] **Step 1: Write the failing tests in `tests/pipeline/test_pixel_size.cpp`:**
  - `PixelSize.PipelineOverrideReplacesSceneValue`:
    - on `sceneWith(352.8e-6, 352.8e-6)`, a pipeline with a connected-components (or watershed) producer and `.pixelSizeMicrons(0.25)`;
    - assert every object's `area.um2` == `area` × 0.0625 and `perimeter.um` == `perimeter` × 0.25.
  - `PixelSize.PipelineOverrideReachesOperationContext`: a probe operation that records `context.pixelSizeMicrons()` sees 0.25.
  - `PixelSize.PipelineWithoutOverrideUsesScene`: the same pipeline without the setter gives `area.um2` == `area` × 352.8².
  - `PixelSize.PipelineOverrideRejectsInvalid`: −1, NaN and +inf each throw `InvalidArgumentError`. 0 is accepted and means the scene's value.

- [ ] **Step 2: Run them to verify they fail**

Run: `./build.sh && ./run-tests.sh --gtest_filter='PixelSize.*'`
Expected: the four new tests fail to compile or fail; the existing `PixelSize.*` tests pass.

- [ ] **Step 3: Implement the setter.** Store the value in the pipeline's impl. At both binding sites, use the override when it is > 0, else `levelZeroPixelSizeMicrons(scene)`.

- [ ] **Step 4: Run the tests to verify they pass, then the full suite**

Run: `./run-tests.sh`
Expected: all pass.

- [ ] **Step 5: Commit**

```bash
git add include/slideio/processor/pipeline/pipeline.hpp src/pipeline tests/pipeline/test_pixel_size.cpp
git commit -m "feat(pipeline): Pipeline::pixelSizeMicrons overrides the scene's pixel size"
```

### Task 2: Workspace stores the override and applies the change table

**Files:**
- Modify: `src/storage/detail/schema.hpp` (key `kMetaPixelSizeOverride = "pixel_size_override_um"`), `src/storage/detail/store_impl.hpp/.cpp` (`metaDouble`, `setMetaDouble`, `deleteMeta`)
- Modify: `include/slideio/processor/storage/store.hpp`, `src/storage/store.cpp`
- Modify: `include/slideio/processor/workspace/workspace.hpp`, `src/workspace/workspace.cpp`
- Test: create `tests/workspace/test_workspace_pixel_size.cpp` (add to `tests/workspace/CMakeLists.txt`); modify `tests/workspace/support/test_slide.hpp/.cpp`

**Interfaces:**
- Consumes: `StageStateWriter::Batch`, `StageRegistry` stale marking (`StageStateWriter::setStale`).
- Produces (store):
  - `std::optional<double> Store::pixelSizeOverrideMicrons() const;` — the stored value, read through a read connection.
  - `void Store::setPixelSizeOverrideMicrons(std::optional<double> micrometres);` — `nullopt` deletes the row. It is a non-durable write, so it can join a `StageStateWriter::Batch` on the calling thread. IoError on a read-only or closed store.
- Produces (workspace):
  - A trailing `std::optional<double> pixelSizeMicrons = std::nullopt` on both `Workspace::create` overloads and both writable `Workspace::open` overloads. Existing calls compile unchanged.
  - `double Workspace::pixelSizeMicrons() const noexcept;` — the value in effect: the override if stored, else the slide's own value (0 when unknown). It keeps answering after `close()` with the last value.
  - `bool Workspace::pixelSizeOverridden() const noexcept;`
  - `void Workspace::clearPixelSize();`
    - Deletes the override and marks every declared stage stale, in one batch. Does nothing when none is stored.
    - IoError when the workspace is read-only or closed.
    - `InvalidArgumentError("Workspace::clearPixelSize: a stage is running in this workspace")` while the run slot is taken (take and release it via `detail::takeRunSlot`/`releaseRunSlot`).
  - `openReadOnly` reports the stored value through the same queries.
- Produces (test support): an optional `double dotsPerInch = 0` on `writeBlobSlide`/`writeTestSlide`. When > 0 it writes `TIFFTAG_XRESOLUTION`, `TIFFTAG_YRESOLUTION` and `RESUNIT_INCH`.

- [ ] **Step 1: Check that a 72 dpi test slide reports 352.8 µm.** Write the dpi option, open such a slide through SlideIO as the workspace does, and assert `pixelSizeMicronsFromResolution` ≈ 352.777… (25400 / 72).
  - If the driver reports 0 instead, record that in the report, and use an uncalibrated slide (slide value 0) wherever a test below says "72 dpi". The logic tested is the same.

- [ ] **Step 2: Write the failing tests `WorkspacePixelSize.*`.** Each declares two stages (`a`, and `b` depending on `a`), runs both to complete where staleness matters, then reopens.
  - `CreateStoresOverride`: create with 0.25 on a 72 dpi slide; `pixelSizeMicrons()` == 0.25 and `pixelSizeOverridden()`; after a reopen without a value, still 0.25.
  - `NoValueKeepsStored`: reopen with `nullopt`; both stages stay complete and not stale.
  - `RestatingSlideValueStoresNothing`: on a 72 dpi slide, create with 25400.0/72.0; `pixelSizeOverridden()` false; after runs, reopen with the same value and no stage is stale.
  - `SameValueChangesNothing`: stored 0.25, reopen with 0.25; nothing stale.
  - `NewValueMarksAllStale`: stored 0.25, reopen with 0.5; both stages stale; the value is 0.5.
  - `FirstOverrideMarksAllStale`: no override, complete stages, reopen with 0.25; both stale.
  - `ClearMarksAllStale`: stored 0.25, `clearPixelSize()`; both stale, `pixelSizeOverridden()` false, value back to the slide's.
  - `ClearWithoutOverrideDoesNothing`: nothing stale.
  - `InvalidValueChangesNothing`: for 0, −1, NaN, +inf: create throws `InvalidArgumentError` and leaves no store file behind; open of an existing workspace with stored 0.25 throws and leaves 0.25 and all stage states unchanged.
  - `ReadOnlyReportsOverride`: `openReadOnly` → 0.25 and overridden; `clearPixelSize()` throws IoError.
  - `ClearRefusedWhileRunning`: with the run slot taken (`detail::takeRunSlot`), `clearPixelSize()` throws `InvalidArgumentError`.
  - `StoreFormatUnchanged`: a new store still reports format version 2, and its schema matches `store-v2.schema.sql` (reuse the existing schema-snapshot check).

- [ ] **Step 3: Run them to verify they fail**

Run: `./build.sh && ./run-tests.sh --gtest_filter='WorkspacePixelSize.*'`
Expected: compile failure or FAIL.

- [ ] **Step 4: Implement.**
  - Validate the value first.
  - On open, apply spec §4.3's table: compare the request with the stored value and with the slide's own value.
  - A change writes the meta row and `setStale(stage, true)` for every declared stage inside one `StageStateWriter::Batch`, then commits.
  - The value is stored as a SQLite REAL.

- [ ] **Step 5: Run the tests, then the full suite**

Run: `./run-tests.sh`
Expected: all pass. The storage golden-fixture tests are unchanged and pass.

- [ ] **Step 6: Commit**

```bash
git add include/slideio/processor/storage/store.hpp include/slideio/processor/workspace/workspace.hpp src/storage src/workspace tests/workspace
git commit -m "feat(workspace): store a pixel-size override; a change marks every stage stale"
```

### Task 3: Stage runs, TIFF exports and `SlideRun` use the override

**Files:**
- Modify: `src/workspace/stage_runner.cpp:183` (call `pipeline.pixelSizeMicrons(...)` when `workspace.pixelSizeOverridden()`)
- Modify: `src/run/workspace_export.cpp:111,139`
- Modify: `include/slideio/processor/run/slide_run.hpp`, `src/run/slide_run.cpp:155-157`
- Test: create `tests/workspace/test_stage_pixel_size.cpp`; modify `tests/run/test_workspace_export.cpp`, `tests/run/test_slide_run.cpp`

**Interfaces:**
- Consumes: `Pipeline::pixelSizeMicrons(double)` (Task 1); `Workspace::pixelSizeMicrons()`, `pixelSizeOverridden()`, `clearPixelSize()` and the trailing `create`/`open` parameter (Task 2).
- Produces:
  - `SlideRun& SlideRun::pixelSizeMicrons(double micrometres);` — validated as in Task 2, at the call; it is passed to the workspace's `create`/`open`.
  - `SlideRun& SlideRun::useSlidePixelSize() noexcept;` — the run calls `clearPixelSize()` after opening.
  - The last of the two calls wins. Without either, `run()` passes `nullopt`.

- [ ] **Step 1: Write the failing tests:**
  - `StagePixelSize.OverrideReachesMeasurements`: on a 72 dpi blob slide with override 0.25, a stage with a segmenter; every stored object's `area.um2` == `area` × 0.0625.
  - `StagePixelSize.OverrideCalibratesUncalibratedSlide`: on a slide with no resolution and override 0.25, `area.um2` is present and equals `area` × 0.0625.
  - `StagePixelSize.NoOverrideAsToday`: without an override, a 72 dpi slide gives `area.um2` == `area` × (25400/72)².
  - `StagePixelSize.RerunAfterChangeRewritesValues`: run with 0.25, reopen with 0.5, re-run; the values are `area` × 0.25.
  - `WorkspaceExportPixelSize.CsvAndGeoJsonCarryOverride`: the exported CSV `area.um2` column equals `area` × 0.0625.
  - `WorkspaceExportPixelSize.LabelMaskTagUsesOverride`: the label-mask TIFF's resolution reads back as 0.25 µm.
  - `WorkspaceExportPixelSize.RasterTagUsesOverrideTimesScale`: a raster written at level 1 (scale 2) reads back as 0.5 µm.
  - `SlideRun.PixelSizeOverrideApplied`: `.pixelSizeMicrons(0.25)` → the CSV `area.um2` == `area` × 0.0625.
  - `SlideRun.UseSlidePixelSizeClears`: a second run with `.useSlidePixelSize()` re-runs the stages and the values use the slide's value.
  - `SlideRun.InvalidPixelSizeRefused`: `.pixelSizeMicrons(0)` throws `InvalidArgumentError`.

- [ ] **Step 2: Run them to verify they fail**

Run: `./build.sh && ./run-tests.sh --gtest_filter='StagePixelSize.*:WorkspaceExportPixelSize.*:SlideRun.*'`
Expected: the new tests fail.

- [ ] **Step 3: Implement the three call sites and the two `SlideRun` setters.**

- [ ] **Step 4: Run the full suite**

Run: `./run-tests.sh`
Expected: all pass.

- [ ] **Step 5: Commit**

```bash
git add include/slideio/processor/run/slide_run.hpp src/workspace/stage_runner.cpp src/run tests/workspace tests/run
git commit -m "feat: stage runs, TIFF exports and SlideRun use the workspace's pixel-size override"
```

### Task 4: Requirements, SDS and traceability

**Files:**
- Modify: `docs/requirements.md` (version 0.20, a "Changes in 0.20" entry, UR-SEG-6, the §17 decision table)
- Modify: `docs/superpowers/specs/sds/03-storage.md` (the meta key), `04-workspace.md` (create/open/openReadOnly, queries, `clearPixelSize`, the change table, exports' staleness as spec §4.5), `05-pipeline.md` (`Pipeline::pixelSizeMicrons`), `07-reporting.md` or `09-run.md` (TIFF tags, `SlideRun` setters)
- Modify: `docs/traceability.md`, `README.md`

**Interfaces:**
- Consumes: the names from Tasks 1–3.

- [ ] **Step 1: Amend UR-SEG-6.** Calibrated units use "the resolution metadata reported by SlideIO, or the pixel size the caller sets on the workspace". Its acceptance criterion adds "with an override, area in um^2 equals area in px^2 × the override squared". Add the §17 decision row (2026-12-05: override on the workspace, not in the pipeline file; no guessing in the library; exports do not check staleness).
- [ ] **Step 2: Update the SDS sections and traceability** so every new public function in Tasks 1–3 has its contract (parameters, throws, thread-safety, requirements) and a traceability row. Add the parameter to the README's workspace and `SlideRun` sections.
- [ ] **Step 3: Verify**

Run: `grep -n "0.20" docs/requirements.md && grep -n "pixelSizeMicrons\|clearPixelSize\|useSlidePixelSize" docs/superpowers/specs/sds/*.md docs/traceability.md`
Expected: every new name appears in the SDS and in traceability.

- [ ] **Step 4: Commit**

```bash
git add docs README.md
git commit -m "docs: pixel-size override in requirements 0.20, SDS and traceability"
```

### Task 5: Merge checkpoint, re-pin, Python bindings and CLI

**Files (slideio-processor-python):**
- Modify: `extern/slideio-processor` (submodule pointer)
- Modify: `src/workspace.cpp`, `slideio_processor/workspace.py`, `src/slide_run.cpp`, `slideio_processor/run.py`, `slideio_processor/cli.py`, `README.md` (the new parameters), `CLAUDE.md` (one line in "Workspaces and results")
- Test: `tests/test_workspace.py`, `tests/test_slide_run.py`, `tests/test_cli.py`, `tests/test_operation_raster.py` (or wherever a Python operation reads `TileContext`)

**Interfaces:**
- Consumes: the C++ API of Tasks 2 and 3.
- Produces:
  - `Workspace.create(path, slide, *, scene=None, configuration=None, pixel_size_um=None)` and `Workspace.open(path, *, slide=None, scene=None, configuration=None, pixel_size_um=None)`.
  - `Workspace.pixel_size_um` → `float | None` (None when the value in effect is 0) and `Workspace.pixel_size_overridden` → `bool`.
  - `Workspace.clear_pixel_size()` runs inside `_mutation()`, so it is refused with `InvalidArgumentError` during `run_stage`/`export`.
  - `SlideRun(pipeline, slide, workspace, out, *, scene=0, slide_id="", configuration=None, pixel_size_um=None, slide_pixel_size=False)`; passing both raises `InvalidArgumentError`.
  - CLI `run`: `--pixel-size-um <float>` and `--slide-pixel-size`, mutually exclusive.
  - The Python argument checks run before native calls (CLAUDE.md "Messages"). A non-number, bool or bad value raises `InvalidArgumentError` naming `repr(value)`.

- [ ] **Step 1: STOP and ask the owner to approve pushing `feat/pixel-size-override` and merging it to `main` of Booritas/slideio-processor.** Report the full-suite result. Do not continue without an explicit yes.
- [ ] **Step 2: After the merge, move the submodule to the merge commit**

Run: `git -C extern/slideio-processor fetch origin && git -C extern/slideio-processor checkout <merge sha> && git -C extern/slideio-processor submodule update --init --recursive`

- [ ] **Step 3: Write the failing tests.** Fixture: a 72 dpi copy of the blob slide, written with Pillow (`dpi=(72, 72)`).
  - `test_workspace.py::test_pixel_size_override_round_trip`: create with 0.25 → `pixel_size_um == 0.25`, overridden; reopen without → still 0.25; `clear_pixel_size()` → not overridden and the slide's value (≈ 352.78).
  - `test_workspace.py::test_pixel_size_invalid_refused`: 0, -1, `float("nan")`, `"0.25"` and `True` each raise `InvalidArgumentError`.
  - `test_workspace.py::test_clear_pixel_size_refused_during_long_call`, in the style of the existing long-call tests.
  - `test_run_stage.py::test_override_reaches_csv`: run `nuclei_definition()` with 0.25, export CSV; `area.um2` == `area` × 0.0625 for every row.
  - `test_operation_raster.py::test_tile_context_pixel_size_is_override`: a Python operation records `context.pixel_size_um`; it is 0.25.
  - `test_slide_run.py::test_pixel_size_um_and_slide_pixel_size`: the override applies; both together raise.
  - `test_cli.py::test_run_pixel_size_flags`: `--pixel-size-um 0.25` applies; both flags together are an argparse error.
- [ ] **Step 4: Implement the bindings** (GIL released around every native call, as CLAUDE.md requires).
- [ ] **Step 5: Build, install, and run the suite from outside the checkout** (per CLAUDE.md)

Run: `$env:SLIDEIO_INSTALL_DIR='D:/Projects/slideio/slideio-processor/build/slideio-install/release'; python build_deps.py; python -m pip wheel . --no-deps -w dist; python -m pip install --no-deps --force-reinstall --no-cache-dir dist/slideio_processor-0.1.0-*.whl; cd <empty dir>; python -m pytest D:/Projects/slideio/slideio-processor-python/tests -v`
Expected: all pass; `python scripts/check_pins.py` passes.

- [ ] **Step 6: Commit**

```bash
git add extern/slideio-processor src slideio_processor tests README.md CLAUDE.md
git commit -m "Pin slideio-processor <sha>; pixel_size_um on Workspace, SlideRun and the run CLI"
```

### Task 6: Example scripts pass the pixel size they use

**Files (slideio-processor-python):**
- Modify: `examples/nucleus_segmentation.py:571-574`, `examples/tissue_detection.py` (its create/open), `examples/nucleus_segmentation.md`
- Test: `tests/test_example_nucleus_segmentation.py`

**Interfaces:**
- Consumes: `Workspace.create/open(pixel_size_um=)`, `pixel_size_overridden`, `clear_pixel_size()` (Task 5).
- Produces: a helper shared in spirit by both scripts.
  - `workspace_pixel_size(scene, pixel_um) -> float | None`: returns `pixel_um` when it differs from the slide's own value, else None.
  - The slide's own value is `scene.resolution[0] * 1e6` when x and y agree and it is > 0; else 0.

- [ ] **Step 1: Write the failing tests in `tests/test_example_nucleus_segmentation.py`:**
  - `test_override_passed_for_implausible_slide`: a 72 dpi stained slide; `main([...])` with no `--pixel-size-um`; CSV `area.um2` == `area` × 0.0625.
  - `test_no_override_for_calibrated_slide`: the existing `stained_slide` fixture (calibrated); after `main`, `Workspace.open_read_only(ws).pixel_size_overridden` is False.
  - `test_reused_workspace_drops_old_override`: run with `--pixel-size-um 0.5`, then again on the same workspace without it, on a calibrated slide; the second run's CSV uses the slide's value, and the workspace is not overridden.
  - `test_workspace_pixel_size_helper`: returns None when equal to the slide's value, and the value otherwise, including for an uncalibrated scene.
- [ ] **Step 2: Implement.**
  - Create: pass `pixel_size_um=workspace_pixel_size(...)`.
  - Open: pass the same; when it is None and `ws.pixel_size_overridden`, call `ws.clear_pixel_size()` before declaring the stages.
  - Print `pixel size: <v> um (override)` or `pixel size: <v> um (from the slide)`.
  - Do the same in `tissue_detection.py`.
- [ ] **Step 3: Update `examples/nucleus_segmentation.md`.** Section 3.2 says the CSV, GeoJSON and TIFF tags use the same pixel size as the console. The troubleshooting row about `area.um2` disagreeing is not needed, so add none. The option reference row for `--pixel-size-um` says it also reaches the exports.
- [ ] **Step 4: Run the suite from outside the checkout** (as in Task 5, Step 5)
Expected: all pass.
- [ ] **Step 5: Commit**

```bash
git add examples tests/test_example_nucleus_segmentation.py
git commit -m "examples: pass the pixel size in use to the workspace, so the exports match the console"
```
