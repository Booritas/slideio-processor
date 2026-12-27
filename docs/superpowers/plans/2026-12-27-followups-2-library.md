# Follow-ups plan 2: library (slideio-processor)

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** The library pins the fixed SlideIO, validates an import file before discarding a stage's prior objects, reports all three import counters on `SlideRunResult`, describes a factory's parameters consistently through one visitor, and stops dilating a level-0 restriction layer.

**Architecture:** Each item is one task on the branch `feat/phase0-followups`, with its requirement and traceability lines in the same task. B2 moves read-only checks from `execute()` into `prepare()`, where a throw already leaves the stage untouched. B4 adds one non-pure virtual to `OperationFactory` and one by-name forwarder on `OperationCatalog`; the three readers switch to them.

**Tech Stack:** C++17, CMake, Conan 2, gtest, MSVC locally, GCC/Clang in CI (`-Werror`).

**Spec:** `docs/superpowers/specs/2026-12-27-phase0-followups-design.md`, Part B; parent `docs/superpowers/specs/2026-12-26-phase0-mcp-foundations-design.md`.

## Global Constraints

- Branch `feat/phase0-followups` from `main` (cfbb75b or later) in `D:/Projects/slideio/slideio-processor`. The plan 1 commit SHA (SlideIO) is named in the dispatch of Task 1.
- Build `./build.sh --skip-slideio` (Task 1 uses `./build.sh --rebuild-slideio` once), then `./run-tests.sh` ("the suite"; it does not rebuild). One build or suite at a time; the suite takes about 8 minutes. A gtest discovery error (`ParseTestList.cmake ... Syntax error`) on Windows is a known flake: rerun the build.
- CI compiles with GCC and Clang under `-Werror`: define a template with a deduced return type before its first use; no unused parameters; no STL types in exported signatures (UR-API-2); exported classes carry the module's `SLIDEIO_PROCESSOR_*_EXPORTS` macro.
- Error messages name the stage, the file and the label as today's messages do; a refusal raised from `StageRunner::prepare()` is wrapped by `rethrowForStage` into `StageError` "stage "<name>" cannot run: <cause>" (the missing-file refusal's form), and a `CancelledError` passes through unchanged.
- Every new or renamed test is added to the `// Requirements:` line of its file where a new ID appears, and to every row of that file in `docs/traceability.md` (manual tables; the row format is `| ID | \`tests/<module>/<file>\` | Suite.Test, ... |`).
- `docs/requirements.md`: version becomes 0.27 (draft), date 2026-12-27, and one "**Changes in 0.27**" paragraph (newest first, before 0.26) names every amended requirement; the plan's tasks each add their clause to that paragraph (Task 7 writes the paragraph first; later tasks append a clause).
- Commit messages: `fix(scope): ...`, `feat(scope): ...`, `docs: ...`, as the log shows.

## Review Focus

1. A GeoJSON file that validates in `prepare()` and is replaced by a malformed file before `execute()` reads it again: the stage ends Failed with no objects, as today. No test (a race with the file system); the runner's class comment says so (Task 3).
2. A Strict import whose file carries both a parse error and an unknown label: the first problem met in file order is reported (parse errors come from the reader before the label is read). Covered by the two single-fault tests; no extra test.
3. A Permissive re-run on a malformed file: validation walks the file under Permissive too, so the parse error is refused before the discard. Test `PermissiveRerunOnAMalformedFileKeepsTheObjects` (Task 2).
4. A third-party factory compiled against the public headers without overriding `forEachParameter`: the default loops `parameterCount`/`parameterAt`, so its description is unchanged. Test `ThirdPartyFactoryDescribesThroughTheDefaultVisitor` (Task 6).
5. A stage run at level 0 restricted to a level-0 layer whose object's bottom row is the anchor's row: admitted (the mask is half-open on integer edges, so the row is inside). Test `LevelZeroRestrictionAdmitsExactlyTheAnchorsInside` covers both the row above and the row itself (Task 7).

---

### Task 1: Pin SlideIO at the SamplesPerPixel fix

**Files:**
- Modify: `extern/slideio` (submodule pointer), `docs/requirements.md:1125-1127` (UR-RES-21 "Limit: sample types" note)

**Interfaces:**
- Consumes: the plan 1 commit on `Booritas/slideio` branch `fix/tiff-samples-per-pixel-default` (SHA in the dispatch).
- Produces: a library whose label-mask import accepts a greyscale TIFF without `SamplesPerPixel`.

- [ ] **Step 1: Write the failing test**

In `tests/workspace/test_import_stage.cpp`, suite `ImportStage`, next to `MaskFixture` tests, add `MaskWithoutSamplesPerPixelTagImportsAsOneChannel`: write the mask with libtiff directly (the fixture's `write` sets the tag; this test needs a file without it, so write a 8-bit single-strip greyscale TIFF of the fixture's level-0 size with `TIFFSetField` calls omitting `TIFFTAG_SAMPLESPERPIXEL`, values 0 except one 10x10 square of value 7 at (10,10)), declare the import with `{{7, "Tumor"}}`, run, and assert `runner.objectsImported() == 1` and the stored object's bounds `(10,10,10,10)` as the other mask tests read them. Add `UR-RES-21` to nothing (already on the file's line).

- [ ] **Step 2: Run it to verify it fails**

Run: `./build.sh --skip-slideio && ./build/bin/Release/slideio_processor_workspace_tests.exe --gtest_filter='ImportStage.MaskWithoutSamplesPerPixelTagImportsAsOneChannel'` (adjust the executable path to what `run-tests.sh` runs).
Expected: FAIL with a `StageError` naming the channel count (the mask reads as 0 channels).

- [ ] **Step 3: Move the submodule**

```bash
git -C extern/slideio fetch origin fix/tiff-samples-per-pixel-default
git -C extern/slideio checkout <plan 1 SHA>
git add extern/slideio
./build.sh --rebuild-slideio
```
Expected: SlideIO rebuilds and installs (about 20 minutes); the library builds against it.

- [ ] **Step 4: Run the test and the suite**

Run: the Step 2 filter, then `./run-tests.sh`.
Expected: PASS; `100% tests passed`.

- [ ] **Step 5: Amend UR-RES-21's limit note**

In `docs/requirements.md` the "Limit: sample types" note under UR-RES-21 gains the sentence: "A TIFF that lacks the `SamplesPerPixel` tag is read as one channel, the TIFF default, from SlideIO <plan 1 SHA, 7 chars> on." Add the test to the UR-RES-21 rows of `docs/traceability.md` for `tests/workspace/test_import_stage.cpp`.

- [ ] **Step 6: Commit**

```bash
git add extern/slideio tests/workspace/test_import_stage.cpp docs/requirements.md docs/traceability.md
git commit -m "build: pin SlideIO <7-char SHA>; a TIFF without SamplesPerPixel imports as a one-channel label mask"
```

### Task 2: Validate a GeoJSON import before the discard

**Files:**
- Modify: `include/slideio/processor/storage/geojson_import.hpp` (class `GeoJsonImporter`, ~169-213), `src/storage/geojson_import.cpp` (pre-pass ~228-242), `src/workspace/stage_runner.cpp` (`prepare()` ~240-250, `checkImportFile` ~415)
- Test: `tests/storage/test_geojson_import.cpp` (suite `GeoJsonImport`), `tests/workspace/test_import_stage.cpp` (suite `ImportStage`)

**Interfaces:**
- Produces: `static void GeoJsonImporter::validate(const Store& store, const char* path, ImportPolicy policy, const CancellationToken& token);` — walks the whole file with `FeatureWalk` as the pre-pass does, throws `InvalidArgumentError` for a parse error (the reader's message) and, under `ImportPolicy::Strict`, for a label the vocabulary lacks (the same message as `throwUnknownLabel`: "feature N of the file <path> has the label 'X', which the vocabulary does not hold (import policy Strict)"); registers nothing; checks the token per feature through `FeatureWalk::next`; returns normally otherwise. The policy is the argument, never the store's stored policy.
- Consumes: `FeatureWalk` and `Impl::resolve` in `geojson_import.cpp`; the label lookup must become a free or static function usable without an `Impl` (it only needs `store.vocabulary().find`).

- [ ] **Step 1: Write the failing storage tests**

In `tests/storage/test_geojson_import.cpp`:
```cpp
TEST_F(GeoJsonImport, ValidateAcceptsAFileWhoseLabelsTheVocabularyHolds)   // Strict, labels registered beforehand: no throw, vocabulary unchanged
TEST_F(GeoJsonImport, ValidateRefusesAnUnknownLabelUnderStrictAndRegistersNothing)  // InvalidArgumentError whose message holds "the label 'Tumor'" and "(import policy Strict)"; vocabulary size unchanged
TEST_F(GeoJsonImport, ValidateUnderPermissiveIgnoresLabelsButRefusesAParseError)  // unknown label: no throw and nothing registered; a truncated file ("{\"type\":\"FeatureCollection\",\"features\":[{") : InvalidArgumentError
TEST_F(GeoJsonImport, ValidateStopsOnACancelledToken)  // CancellationSource cancelled before the call: CancelledError
```
The suite is a `TEST_F` fixture (`GeoJsonImport`, see `StrictRejectsNamingTheLabelAndWritesNothing` :214 for how a file and the vocabulary are set up); reuse it.

- [ ] **Step 2: Run them to verify they fail**

Run: the storage test executable with `--gtest_filter='GeoJsonImport.Validate*'`.
Expected: compile error (`validate` undeclared) — add the declaration first if the executable must build, then FAIL on the missing definition.

- [ ] **Step 3: Implement `validate`**

Declare it in the header with a doc comment in the file's style (what it checks, what it throws, UR-RES-20). Implement it by extracting the pre-pass loop (~228-242) into a function both `validate` and `import` call; `import` keeps calling it (the file is read three times on a run: validate in prepare, pre-pass, import pass).

- [ ] **Step 4: Run the storage tests to verify they pass**

Expected: 4 PASS; the rest of `GeoJsonImport.*` unchanged.

- [ ] **Step 5: Write the failing runner tests**

In `tests/workspace/test_import_stage.cpp`, suite `ImportStage`, modelled on `AMissingFileFailsBeforeTheOldObjectsAreDiscarded` (:404):
```cpp
TEST(ImportStage, RerunOnAMalformedFileKeepsTheObjectsAndTheStatus)
// first run: 2 squares -> Complete, 2 objects; writeFile(path, "{\"type\":\"FeatureCollection\",\"features\":[{") ; mark stale (declare again or the fixture's way); run -> expectStageError(..., "cannot run"); status() == Complete; storedObjects() still 2; states().outcome unchanged
TEST(ImportStage, RerunWithANewUnknownStrictLabelKeepsTheObjectsAndTheStatus)
// first run Complete with 1 object; rewrite with squareFeature carrying qupathClass("my-weird-class"); run -> StageError with "my-weird-class" and "cannot run"; status Complete; 1 object; vocabulary unchanged
TEST(ImportStage, PermissiveRerunOnAMalformedFileKeepsTheObjects)
// declareImport(ImportPolicy::Permissive); as the first test
```
Change `StrictUnknownLabelFailsTheStageNamingIt` (:314): the error now comes before the run; assert `StageError` whose message holds the stage name, the path and `'my-weird-class'` (or the label the test uses), `status() == StageStatus::Pending`, no objects, and `states().outcome(id)` is `""` (no Failed outcome recorded).

- [ ] **Step 6: Run them to verify they fail**

Expected: the three new tests FAIL (status Failed, 0 objects); the changed test FAILs on the status assertion.

- [ ] **Step 7: Call `validate` from `prepare()`**

In `StageRunner::prepare()` (~250), after `checkImportFile(path)` for a GeoJSON import, call `GeoJsonImporter::validate(store, path, definition.importPolicy(), cancel)` inside the same try that `rethrowForStage` wraps (so the message becomes `stage "<name>" cannot run: <cause>` and a `CancelledError` passes through). Do not touch `execute()`.

- [ ] **Step 8: Run the suite**

Run: `./build.sh --skip-slideio && ./run-tests.sh`.
Expected: `100% tests passed`.

- [ ] **Step 9: Commit**

```bash
git add include/slideio/processor/storage/geojson_import.hpp src/storage/geojson_import.cpp src/workspace/stage_runner.cpp tests/storage/test_geojson_import.cpp tests/workspace/test_import_stage.cpp
git commit -m "fix(workspace): a GeoJSON import is validated before the stage's prior objects are discarded"
```

### Task 3: Validate a label mask's Strict labels before the discard; cancellation; docs

**Files:**
- Modify: `src/workspace/stage_runner.cpp` (`prepareMaskImport` ~356, `resolveMaskLabels` ~855, `runMaskImport` ~840), `include/slideio/processor/workspace/stage_runner.hpp:48-58` (class comment) and the `run()` doc (~143-159), `docs/requirements.md` (UR-RES-20), `docs/traceability.md`
- Test: `tests/workspace/test_import_stage.cpp`

**Interfaces:**
- Produces: `static void checkMaskLabels(const Store& store, const StageDefinition& definition);` — under `ImportPolicy::Strict`, throws `InvalidArgumentError` naming the first declared `labelValue` name the vocabulary lacks (the message `resolveMaskLabels` uses today); otherwise returns. `resolveMaskLabels` keeps registering under Permissive and is still called from `runMaskImport`.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(ImportStage, MaskRerunWithANewUnknownStrictLabelKeepsTheObjectsAndTheStatus)
// MaskFixture: first run with declare({{7,"Tumor"}}) after registering "Tumor" -> Complete, N objects; declare again with {{7,"Tumor"},{9,"my-weird-class"}} (a changed declaration, so the stage is stale); run -> StageError holding "my-weird-class" and "cannot run"; status Complete; objects unchanged
TEST(ImportStage, ACancelledTokenRefusesTheRunBeforeAnythingChanges)
// GeoJSON fixture, first run Complete with 1 object; rewrite the file with 2 squares; mark stale; CancellationSource source; source.cancel(); runner.cancellation(source.token()); EXPECT_THROW(runner.run(), CancelledError); status Complete; 1 object; outcome unchanged
```
Change `StrictUnknownMaskLabelFailsTheStageNamingIt` (:540) as Task 2 changed its GeoJSON twin: `StageError` with "cannot run" and the label, status Pending, no outcome.

- [ ] **Step 2: Run them to verify they fail**

Expected: FAIL (mask: status Failed; cancel: status Cancelled with the objects discarded).

- [ ] **Step 3: Implement**

Split `resolveMaskLabels` so that `checkMaskLabels` holds the Strict lookup and is called from `prepareMaskImport` inside the `rethrowForStage` try; in `prepare()`, call `cancel.throwIfCancelled()` once before the import checks (a pre-cancelled token is refused before anything changes; `CancelledError` passes `rethrowForStage` unchanged). Confirm `CancellationToken::throwIfCancelled` is the token's method (it is what `FeatureWalk::next` calls).

- [ ] **Step 4: Run the suite**

Expected: `100% tests passed`.

- [ ] **Step 5: Documentation**

- `stage_runner.hpp:48-58`: rewrite the import paragraph: a file that is missing, cannot be opened or parsed, or (Strict) names a label the vocabulary lacks is refused before the run starts, so the stage and its earlier objects stay as they were, with `StageError` "cannot run"; a cancellation before the run starts is a `CancelledError` with nothing changed; a file that validates but then fails while importing (changed between the checks, unreadable mask pixels, a writer fault) leaves the stage Failed with no objects, and a cancellation after the start leaves it Cancelled.
- `run()`'s `@throws` lines (~143-159) agree with that.
- `docs/requirements.md` UR-RES-20: replace the sentence "A file that is missing or cannot be opened shall be refused before the objects of an earlier import are discarded." with "A file that is missing, cannot be opened or parsed, or names a label a strict stage does not accept, shall be refused before the objects of an earlier import are discarded."; in the acceptance, "an unknown label fails a strict stage with the stage, the file and the label named" becomes "an unknown label is refused by a strict stage before any discard, with the stage, the file and the label named"; "a missing file leaves" becomes "a refused file leaves". Add the new tests to every UR-RES-20 and UR-RES-21 row for `test_import_stage.cpp` in `docs/traceability.md`, and the renamed/changed ones stay listed.

- [ ] **Step 6: Commit**

```bash
git add src/workspace/stage_runner.cpp include/slideio/processor/workspace/stage_runner.hpp tests/workspace/test_import_stage.cpp docs/requirements.md docs/traceability.md
git commit -m "fix(workspace): a label mask's strict labels and a cancelled token are refused before the discard; UR-RES-20 amended"
```

### Task 4: `SlideRunResult` reports labels registered and features skipped

**Files:**
- Modify: `include/slideio/processor/run/slide_run_result.hpp` (after `stageObjectsImported` ~202-213; `addStage` ~250-252), `src/run/slide_run_result.cpp` (Impl::Stage ~16-26, accessor ~100-102, `addStage` ~116-122), `src/run/slide_run.cpp` (~261, ~311, ~314-315)
- Test: `tests/run/test_slide_run.cpp` (`SlideRun.ImportStageRunsFromAFile` :724, `SlideRun.ImportPathOverridesTheFilesPath` :749)

**Interfaces:**
- Produces: `int64_t stageLabelsRegistered(int32_t index) const;` and `int64_t stageFeaturesSkipped(int32_t index) const;` on `SlideRunResult`, documented like `stageObjectsImported` (0 for a stage that did not run or imports no file; `InvalidArgumentError` out of range; "for a label mask, the truncated objects" for features skipped). `addStage` gains two trailing `int64_t` parameters `labelsRegistered, featuresSkipped`.

- [ ] **Step 1: Write the failing tests**

In `SlideRun.ImportStageRunsFromAFile` add assertions beside the `stageObjectsImported` ones: a file with one point feature and one square whose label a Permissive stage registers → `stageFeaturesSkipped(i) == 1`, `stageLabelsRegistered(i) == 1`; for the pipeline stage both are 0; out of range throws `InvalidArgumentError` as the existing out-of-range assertion does (same index).

- [ ] **Step 2: Run to verify it fails** — compile error on the missing accessors.

- [ ] **Step 3: Implement** the two fields, accessors, `addStage` parameters, and the fill in `slide_run.cpp` from `runner.labelsRegistered()` / `runner.featuresSkipped()`.

- [ ] **Step 4: Run the suite** — `100% tests passed`.

- [ ] **Step 5: Docs** — `docs/superpowers/specs/2026-12-26-phase0-mcp-foundations-design.md:375-376` ("the three counters on the stage result") is now true; no edit. `docs/traceability.md` UR-API-2 and UR-STG-13 rows for `test_slide_run.cpp` list the (unchanged) test names; nothing to add unless a test was added.

- [ ] **Step 6: Commit**

```bash
git add include/slideio/processor/run/slide_run_result.hpp src/run/slide_run_result.cpp src/run/slide_run.cpp tests/run/test_slide_run.cpp
git commit -m "feat(run): SlideRunResult reports the labels registered and features skipped of an import stage"
```

### Task 5: `forEachParameter` on the factory and the catalog

**Files:**
- Modify: `include/slideio/processor/pipeline/operation_catalog.hpp` (`OperationFactory` after `parameterAt` :248; `OperationCatalog` beside its by-name `parameterCount`/`parameterAt` ~543-556), `src/pipeline/operation_catalog.cpp` (`writeParameters` 74-103; the by-name forwarders ~418-424), `src/workspace/stage_runner.cpp:516-526` (`assertsMeasurements`), `src/run/workspace_summary.cpp:167-179` (`measurementSelectionOf`)
- Test: `tests/pipeline/test_operation_catalog.cpp` (suite `OperationCatalog`; `DescribedFactory` :560, `StubFactory` :89), `tests/pipeline/public_only/third_party_operation.cpp` (`InvertFactory` :56) with its test `OperationCatalog.ThirdPartyOperationRoundTripsThroughTheCatalog` (:436)

**Interfaces:**
- Produces, on `OperationFactory`:
  ```cpp
  /// Visits every parameter declaration create() accepts, in index order, through one call,
  /// so a factory whose declarations can change between calls answers with one consistent
  /// set. The default loops parameterCount() and parameterAt(). Each descriptor handed to
  /// `visit` stays valid for the life of the factory. Must be safe to call concurrently.
  virtual void forEachParameter(void (*visit)(const ParameterDescriptor&, void*), void* context) const;
  ```
  and on `OperationCatalog`: `void forEachParameter(const char* operation, void (*visit)(const ParameterDescriptor&, void*), void* context) const;` (by name, `InvalidArgumentError` for an unknown operation like the other by-name readers).
- The three readers use the catalog's or the factory's visitor. `writeParameters` collects `const ParameterDescriptor*` in one visit into a local vector, then writes `properties` and `required` from that vector.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(OperationCatalog, DescribeReadsAFactoryThroughOneVisit)
// a SwappingFactory (local class deriving from StubFactory) whose parameterCount() returns 2 on the first call and 0 afterwards, and whose parameterAt throws; it overrides forEachParameter to visit two fixed descriptors ("a" integer default 1, "b" text default ""): describe() JSON lists exactly a and b in properties and the required list is consistent (both calls go through the one visit; without the override the old two-call path would throw)
TEST(OperationCatalog, ForEachParameterByNameVisitsInIndexOrder)
// register DescribedFactory; catalog.forEachParameter(name, visit, &names) collects names == the parameterAt order; unknown name throws InvalidArgumentError
TEST(OperationCatalog, ThirdPartyFactoryDescribesThroughTheDefaultVisitor)
// InvertFactory (no override): catalog.forEachParameter("invert" or its name, ...) visits parameterCount() descriptors; describe() unchanged from a saved expectation in the existing round-trip test
```

- [ ] **Step 2: Run to verify they fail** — compile error (no `forEachParameter`).

- [ ] **Step 3: Implement** the factory default, the catalog forwarder (lock and lookup as the by-name `parameterAt` does, then call the factory outside the lock as `describe` does), `writeParameters` on one collected visit, and switch `assertsMeasurements` and `measurementSelectionOf` to `catalog.forEachParameter(name, ...)` with a small context struct each (stop early is not available; the visit sees every descriptor, which is fine).

- [ ] **Step 4: Run the suite** — `100% tests passed`; `PublicOnly.ThirdPartyOperationBuildsFromPublicHeaders` still compiles (public-only object library).

- [ ] **Step 5: Docs** — `docs/requirements.md` UR-ALG-9 (describe) acceptance gains "a factory's declarations are read through one visit (`forEachParameter`), so a factory that swaps its declarations between calls describes one consistent set"; the "Changes in 0.27" paragraph notes the added virtual (ABI change; no ABI promise before 1.0). Traceability rows for UR-ALG-9 / `test_operation_catalog.cpp` gain the three tests. No SDS passage documents `parameterCount` (checked by grep), so the SDS is not edited.

- [ ] **Step 6: Commit**

```bash
git add include/slideio/processor/pipeline/operation_catalog.hpp src/pipeline/operation_catalog.cpp src/workspace/stage_runner.cpp src/run/workspace_summary.cpp tests/pipeline/test_operation_catalog.cpp docs/requirements.md docs/traceability.md docs/superpowers/specs/sds/
git commit -m "feat(pipeline): OperationFactory::forEachParameter describes a factory's parameters through one visit"
```

### Task 6: No dilation for a level-0 restriction layer

**Files:**
- Modify: `src/workspace/stage_runner.cpp:256-261`, `docs/superpowers/specs/sds/04-workspace.md:1105-1107` (sketch), `docs/requirements.md` (UR-STG-3 acceptance :1264-1265), `docs/traceability.md`
- Test: `tests/workspace/test_import_stage.cpp` (a GeoJSON import gives an exact level-0 rectangle; the `Fixture` there has `squareFeature(x, y)` fixed at 10x10) or `tests/workspace/test_stage_runner.cpp` (suite `StageRunner`, `Fixture(SlideKind::Blobs)`: 600x600, discs of radius 20 centred at 100/300/500, so the top-left disc's top row is y = 80 at x = 100, which is its anchor: `Polygon::anchor()` is the topmost-then-leftmost vertex, `src/core/geometry.cpp:285`)

**Interfaces:**
- Consumes: `StageDefinition::restrictToLayer`, an import stage as the restriction layer, the nuclei chain `chainFor(128.0, "Below", nullptr)` from the StageRunner fixture, or the equivalent in the import fixture.

- [ ] **Step 1: Write the failing test**

In `tests/workspace/test_stage_runner.cpp`, suite `StageRunner`:
```cpp
TEST(StageRunner, LevelZeroRestrictionAdmitsExactlyTheAnchorsInside)
// Declare an import stage "regions" (GeoJSON, Strict) whose file holds one rectangle feature with corners (60,40)-(140,80) exclusive, i.e. its last row is 79, one above the top-left disc's anchor row 80; run it. Declare "nuclei" (the fixture's threshold chain) restricted to "regions"; run; EXPECT no object whose bounds start at y == 80 near x == 100 (objectsOf("nuclei") holds no object intersecting the disc). Rewrite the rectangle to (60,40)-(140,81) (last row 80), declare "regions" again, run both; EXPECT exactly one such object.
```
Write the rectangle with a local helper (a `Polygon` feature string with the four corners; `squareFeature` is fixed-size).

- [ ] **Step 2: Run to verify it fails** — the first expectation fails (the disc is admitted with the rectangle ending at row 79).

- [ ] **Step 3: Implement** in `stage_runner.cpp:258-260`:
```cpp
const int32_t sourceLevel = layers.coarsestAnalysisLevel(source);
const double halfStep = sourceLevel == 0 ? 0.0 : LevelSelector(workspace.scene()).scaleOfLevel(sourceLevel) / 2.0;
```
with the comment "a layer written at level 0 has no half-step: its edges are exact (SDS 01 §1.x)".

- [ ] **Step 4: Run the suite** — `100% tests passed`; in particular `StageRunner.RestrictionKeepsObjectsInsideTheLayer`, `RestrictionToCoarseLayerIsOneSided`, `RestrictedObjectCrossingIntoASkippedTileIsNotTruncated`, `Refine*`, `LayerMaskSource.*`, `Restriction.*` unchanged.

- [ ] **Step 5: Docs** — the SDS sketch at `04-workspace.md:1105-1107` mirrors Step 3; UR-STG-3 acceptance gains ", and a stage run at level 0 and restricted to a layer written at level 0 admits exactly the objects whose anchors lie inside that layer's objects"; traceability UR-STG-3 rows for `test_stage_runner.cpp` gain the test; "Changes in 0.27" names the behaviour change (edge objects one pixel outside a level-0 restriction are no longer admitted).

- [ ] **Step 6: Commit**

```bash
git add src/workspace/stage_runner.cpp tests/workspace/test_stage_runner.cpp docs/superpowers/specs/sds/04-workspace.md docs/requirements.md docs/traceability.md
git commit -m "fix(workspace): a level-0 restriction layer is not dilated; UR-STG-3 acceptance pins the anchor rule"
```

### Task 7: Spec wording and the requirements version

**Files:**
- Modify: `docs/superpowers/specs/2026-12-26-phase0-mcp-foundations-design.md:368-370`, `docs/requirements.md:1-20`

- [ ] **Step 1: Spec** — "overrides it for one run, so a file reused across slides names each slide's mask or GeoJSON at run time" becomes "overrides it for every run of that `SlideRun` object (the override is stored and never cleared), so a file reused across slides names each slide's mask or GeoJSON at run time".

- [ ] **Step 2: Requirements header** — version `0.27 (draft)`, date 2026-12-27, and the "**Changes in 0.27**" paragraph (placed before "Changes in 0.26"): "**UR-RES-20, UR-RES-21, UR-STG-3 and UR-ALG-9 amended**: an import file is validated before an earlier import's objects are discarded; a TIFF without `SamplesPerPixel` is a one-channel mask; a level-0 restriction layer admits exactly the anchors inside its objects; a factory's parameters are described through one visit (`OperationFactory::forEachParameter`, a new virtual on an exported class). Design `superpowers/specs/2026-12-27-phase0-followups-design.md`. No requirement was renumbered." Tasks 1, 3, 5 and 6 may have added their clauses already; this task makes the paragraph read as one.

- [ ] **Step 3: Commit**

```bash
git add docs/superpowers/specs/2026-12-26-phase0-mcp-foundations-design.md docs/requirements.md
git commit -m "docs: requirements 0.27; import_path override lasts for the SlideRun's life"
```
