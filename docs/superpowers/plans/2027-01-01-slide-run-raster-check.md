# SlideRun Raster Check Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** `SlideRun` refuses, before any stage runs, a pipeline file whose object stage and object rule disagree on the written raster.

**Architecture:** Step 1 of `SlideRun::run` (`validateOperations` in `src/run/slide_run.cpp`) already builds every rule; after that loop it reads each object stage's `writesRaster` from its record, the declaration from the file's `rasters`, and compares with `OperationCatalog::ruleWritesRaster`, refusing with the same three cases the runner's gate refuses, in SlideRun's voice.

**Tech Stack:** C++17, CMake, GoogleTest, rapidjson.

**Spec:** `docs/superpowers/specs/2027-01-01-slide-run-raster-check-design.md`

## Global Constraints

- Build `cmake --build build --config Release --parallel 8`; tests `./run-tests.sh -R '<regex>'`; one build or test run at a time.
- CI compiles with GCC and Clang under `-Werror`.
- Refusals are `InvalidArgumentError` with `ErrorContext::stageName` set, thrown before the workspace is created or opened; texts exactly: `SlideRun: stage '<s>' writes the raster '<r>', which its object rule '<rule>' does not write`; `SlideRun: stage '<s>' uses the object rule '<rule>', which writes a raster the stage does not declare with writesRaster`; `SlideRun: stage '<s>' writes the raster '<r>' of type <T> with <n> plane(s); its object rule '<rule>' writes <U> with <m> plane(s)` (`<T>`, `<U>` from `dataTypeName`; singular `plane` for 1).
- The check runs after the `createRule` loop, so bad parameters are refused first as today.
- Commit by explicit paths; never stage `build.log`, `tmp/`, `docs/algorithms/tissue-detection.md`.

## Review Focus

1. A stage record whose `writesRaster` names a raster the file's `rasters` does not declare: `PipelineFile::fromJson` already refuses it (header line ~126); the check must not assume the lookup succeeds without that guarantee (Task 1 step 3 asserts it by reading the file's refusal list).
2. An object stage with `writesRaster` null and a rule that writes none: no refusal, no change (Task 1, `DensityStageWritesItsRaster` and the flag-rule files keep passing).
3. The refusal comes before the workspace directory exists (Task 1, each refusal test asserts `!fs::exists(workspace)`).

---

### Task 1: The step-1 check and its tests

**Files:**
- Modify: `src/run/slide_run.cpp:102-160` (`objectStagesOf`, `validateOperations`)
- Test: `tests/run/test_slide_run.cpp` (next to `DensityStageWritesItsRaster` ~859 and `UnusableObjectRuleFailsFirst` ~903)

**Interfaces:**
- Produces: in `slide_run.cpp`, `objectStagesOf` also returns, per object stage, the record's `writesRaster` name (empty when null): change it to return a small struct `{StageDefinition definition; std::string writtenRaster;}` or a parallel vector, the builder's choice; a function `void checkWrittenRasters(const PipelineFile& file, const std::vector<...>& objectStages)` called at the end of `validateOperations`, looking the raster up by name among `file.rasterAt(0..rasterCount()-1)` (`RasterDeclaration::name()`, `type()`, `planeCount()`) and calling `OperationCatalog::instance().ruleWritesRaster(name, type, planes)`.
- Consumes: `OperationCatalog::ruleWritesRaster` (`include/slideio/processor/pipeline/operation_catalog.hpp`), `RasterDeclaration` accessors (`storage/raster_store.hpp`), `dataTypeName` (`core/data_type.hpp`), the test rules `object.test.flag` (writes none) and `object.test.raster` (Float64, 1) from `tests/pipeline/test_support/test_rules.hpp` (`registerTestRule()`, `registerRasterTestRule()`).

- [ ] **Step 1: Write the failing tests**, modelled on `UnusableObjectRuleFailsFirst` (a `messageOf` lambda catching `InvalidArgumentError`, `EXPECT_FALSE(fs::exists(workspace))`), with a file built like `DensityStageWritesItsRaster`'s (import stage + object stage, `rasters` declared):

```cpp
TEST(SlideRun, AStageWritingARasterItsRuleDoesNotIsRefusedFirst)   // object.test.flag with "writesRaster":"r", rasters [{r Float64 1}]: message contains "stage 'flag' writes the raster 'r', which its object rule 'object.test.flag' does not write"; workspace absent
TEST(SlideRun, ARuleWritingARasterTheStageDoesNotDeclareIsRefusedFirst)  // object.test.raster with "writesRaster":null: "stage 'raster' uses the object rule 'object.test.raster', which writes a raster the stage does not declare with writesRaster"
TEST(SlideRun, ARasterOfAnotherFormatIsRefusedFirst)   // object.test.raster with "writesRaster":"r", rasters [{r Int32 1}]: "stage 'raster' writes the raster 'r' of type Int32 with 1 plane; its object rule 'object.test.raster' writes Float64 with 1 plane"
TEST(SlideRun, ABadRuleParameterIsRefusedBeforeTheRasterCheck)   // object.test.flag without label and with "writesRaster":"r": the message is the missing-parameter one, not the raster one
```

- [ ] **Step 2: Run** `./run-tests.sh -R 'SlideRun'`. Expected: the four new cases FAIL (the first three run the stage and fail at the gate or create the workspace; the fourth passes already, keep it as a guard).

- [ ] **Step 3: Implement** `checkWrittenRasters` as in Interfaces; confirm from `include/slideio/processor/run/pipeline_file.hpp` (~122-130) that `fromJson` refuses a `writesRaster` naming an undeclared raster, and state that in a comment where the lookup is done (an `InternalError` if it ever fails).

- [ ] **Step 4: Run** `./run-tests.sh -R 'SlideRun|PipelineFile'`. Expected: all pass.

- [ ] **Step 5: Commit**

```bash
git add src/run/slide_run.cpp tests/run/test_slide_run.cpp
git commit -m "feat: SlideRun refuses an object stage whose written raster disagrees with its rule before any stage runs"
```

---

### Task 2: Documentation

**Files:**
- Modify: `include/slideio/processor/run/slide_run.hpp:25-34` (step 1 paragraph), `docs/superpowers/specs/sds/09-run.md:~168` (step 1), `docs/traceability.md:~628` (the UR-SPA-3 `test_slide_run.cpp` row gains the four tests), `docs/superpowers/specs/2027-01-01-density-rasters-design.md` ("As built": the follow-up is done), `docs/superpowers/specs/2027-01-01-slide-run-raster-check-design.md` (an "As built" line only if Task 1 departed from it).

- [ ] **Step 1: Write** the step-1 sentences (after the rules are built, each object stage's written raster is checked against its rule: the three cases, refused before the workspace exists) in the header and SDS 09 in their existing voice; the traceability row; the design notes.
- [ ] **Step 2: Check** `for t in $(grep -o 'SlideRun\.[A-Za-z]*' docs/traceability.md); do grep -q "${t#*.}" tests/run/test_slide_run.cpp || echo "missing $t"; done` prints nothing.
- [ ] **Step 3: Commit**

```bash
git add include/slideio/processor/run/slide_run.hpp docs/superpowers/specs/sds/09-run.md docs/traceability.md docs/superpowers/specs/2027-01-01-density-rasters-design.md docs/superpowers/specs/2027-01-01-slide-run-raster-check-design.md
git commit -m "docs: SlideRun's step-1 raster check in the header, SDS 09, traceability and the density design"
```
