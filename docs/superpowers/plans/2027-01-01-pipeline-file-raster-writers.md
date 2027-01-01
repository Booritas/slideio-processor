# Pipeline File Raster Writers Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** `PipelineFile::fromJson` refuses a file in which two stages write the same raster, so the file is refused before any stage runs.

**Architecture:** The parser (`src/run/pipeline_file.cpp`, `Impl::addStage` around line 361 where `writesRaster` is validated) already refuses repeated stage names by scanning the stages parsed so far; the new check does the same for the written raster name, kept per stage entry.

**Tech Stack:** C++17, CMake, GoogleTest, rapidjson.

**Spec:** `docs/superpowers/specs/2027-01-01-pipeline-file-raster-writers-design.md`

## Global Constraints

- Build `cmake --build build --config Release --parallel 8`; tests `./run-tests.sh -R '<regex>'`; one build or test run at a time.
- CI compiles with GCC and Clang under `-Werror`.
- The refusal is `InvalidArgumentError` through the parser's `fail()`, text exactly: `PipelineFile: raster '<r>' is written by stages '<a>' and '<b>'; a raster has one writer`, `<a>` the earlier stage in file order, `<b>` the one being parsed.
- Two stages writing different rasters, and a stage with `writesRaster` null beside one that writes, keep loading and round-tripping.
- Commit by explicit paths; never stage `build.log`, `tmp/`, `docs/algorithms/tissue-detection.md`.

## Review Focus

1. Three stages writing one raster: the refusal names the first two (Task 1 step 1 asserts the text for the second writer; a third never gets parsed).
2. A version 1 pipeline stage and a version 3 object stage naming the same raster: both carry `writesRaster`, both count (Task 1 step 1 uses one of each).
3. `toJson` → `fromJson` of a file that loaded stays loadable (the round-trip guard, Task 1 step 1).

---

### Task 1: The parser refusal, its tests and documentation

**Files:**
- Modify: `src/run/pipeline_file.cpp` (`StageEntry` ~50, `addStage` ~258-372), `include/slideio/processor/run/pipeline_file.hpp` (~118-131, the `fromJson` refusal list), `docs/superpowers/specs/sds/09-run.md` (~95-112, "Refused by fromJson"), `docs/traceability.md` (~627, UR-SPA-3 row for `test_pipeline_file.cpp`), `docs/superpowers/specs/2027-01-01-slide-run-raster-check-design.md` (an "As built" sentence: the same-raster follow-up is done, in this design)
- Test: `tests/run/test_pipeline_file.cpp` (helpers `file(layers, rasters, stages, exports)` ~55 and `refusal(call)` ~84; model on `RefusesUndeclaredStageReferences` ~548)

**Interfaces:**
- Produces: nothing public; `StageEntry` gains `std::string writtenRaster` (empty when null or absent), filled in `addStage` where `writesRaster` is validated; the scan of `stages` for the same name is done there, before `stages.push_back`.
- Consumes: `fail()` (~55), `requireRaster`, the existing repeated-stage-name scan (~262-266) as the pattern.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(PipelineFile, RefusesTwoStagesWritingOneRaster)   // rasters [{prob Float32 1}]; stage "first" (version 1 pipeline stage, writesRaster "prob") then stage "second" (version 3 object stage, selectsObjects layer "tissue", objectRule object.test.flag, writesRaster "prob"): refusal text contains "raster 'prob' is written by stages 'first' and 'second'; a raster has one writer"; with a third stage "third" also writing "prob" the text is the same (second is refused first)
TEST(PipelineFile, TwoStagesWritingDifferentRastersRoundTrip)   // rasters prob and heat (Float64 1); "first" writes prob, "second" writes heat, "third" has writesRaster null: fromJson succeeds; fromJson(toJson(file)) equals it (the file's existing equality helper or toJson comparison as RoundTrips does)
```

- [ ] **Step 2: Run** `./run-tests.sh -R 'PipelineFile'`. Expected: `RefusesTwoStagesWritingOneRaster` FAILS (no refusal), the round-trip test passes already (keep it as a guard).

- [ ] **Step 3: Implement** in `addStage`: store the written raster name in the entry; scan `stages` for an entry with the same non-empty `writtenRaster` and `fail(...)` with the exact text.

- [ ] **Step 4: Run** `./run-tests.sh -R 'PipelineFile|SlideRun|WorkspaceExport'`. Expected: all pass.

- [ ] **Step 5: Documentation**: the header's refusal list gains "when two stages name the same raster in writesRaster (a raster has one writer)"; SDS 09's paragraph gains the same in its voice; the UR-SPA-3 `test_pipeline_file.cpp` row gains both tests; `tests/run/test_pipeline_file.cpp:1` keeps its requirement IDs (UR-SPA-3 is not declared there: add it, and add both tests to the UR-SPA-3 row only, as the other rows of that file are per the IDs line 1 declares: check with `sed -n 1p tests/run/test_pipeline_file.cpp` and add the two tests to every row whose ID line 1 declares); the SlideRun raster-check design gets its "As built" sentence. Check: `for t in $(grep -o 'PipelineFile\.[A-Za-z]*' docs/traceability.md | sort -u); do grep -q "${t#*.}" tests/run/test_pipeline_file.cpp || echo "missing $t"; done` prints nothing.

- [ ] **Step 6: Commit**

```bash
git add src/run/pipeline_file.cpp include/slideio/processor/run/pipeline_file.hpp tests/run/test_pipeline_file.cpp docs/superpowers/specs/sds/09-run.md docs/traceability.md docs/superpowers/specs/2027-01-01-slide-run-raster-check-design.md
git commit -m "feat: a pipeline file refuses two stages writing one raster"
```
