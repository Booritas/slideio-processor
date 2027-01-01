# Density Rasters Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A catalog rule `object.density`, run by an object stage that writes a raster, bins selected objects into a coarse grid (count, count per mm², sum or mean of a measurement) and persists it as a Float64 raster that later stages read back.

**Architecture:** The object-rule framework gains a `finish` hook, a raster sink and two context accessors; the registry and runner let an object stage write a raster when its rule's factory declares one. The rule itself lives in `src/workspace/rules/density.cpp` beside the other built-in rules. The storage pyramid's float reducer learns to skip NaN so `Mean` maps keep usable overviews.

**Tech Stack:** C++17, CMake, GoogleTest, rapidjson; the repository's `./run-tests.sh -R '<regex>'` and `cmake --build build --config Release --parallel 8`.

**Spec:** `docs/superpowers/specs/2027-01-01-density-rasters-design.md`

## Global Constraints

- Build with `cmake --build build --config Release --parallel 8`; run tests with `./run-tests.sh -R '<regex>'`. One build or test run at a time on this host.
- CI compiles with GCC and Clang under `-Werror`: no unused parameters, no sign-compare, no shadowing.
- Every engine header follows the repository's Doxygen conventions (`@brief`, `@param`, `@return`, `@throws`, `@par Thread-safety`, `@par Requirements` where the class has one); see `include/slideio/processor/pipeline/object_rule.hpp` for the style.
- Refusal texts of a rule: `InvalidArgumentError` whose message is `object.density: parameter '<key>' <problem>`, through a `refuse(key, problem)` helper as in `src/workspace/rules/neighbours.cpp`.
- A refusal of the runner's gate is a `StageError` whose message is `stage "<name>" cannot run: ` followed by the cause (the existing `prepareObjects` wrapping).
- The rule's raster is `Float64` with one plane; the grid's tiles carry level 0 and a `slideRect` in level-0 pixels whose width is `tileColumns × c`, so the writer derives the scale `c`.
- Cells align to the scene origin `(x0, y0)` from `RuleContext::sceneRect()`; cell `(i, j)` holds level-0 pixels `[x0 + i·c, x0 + (i+1)·c) × [y0 + j·c, y0 + (j+1)·c)`; the grid is `ceil(W/c) × ceil(H/c)`.
- The cell side: `cellSizePx`, or `max(1, llround(cellSizeUm / pixelSize))`.
- Empty cells: 0 for `Count`, `Density`, `Sum`; NaN for `Mean`. `Density` is count divided by `(c · pixelSize / 1000)²` mm².
- Memory: the grid is refused at `validate` when `columns × rows × bytesPerCell` exceeds `RuleContext::memoryCeilingBytes()`, 8 bytes a cell for `Count` and `Density`, 16 for `Sum` and `Mean`.
- Commit by explicit paths; never `git add -A`; never stage `build.log`, `tmp/`, `docs/algorithms/tissue-detection.md`.
- No new requirement number other than UR-SPA-3; requirements document version 0.37.

## Review Focus

1. A scene whose width or height is not a multiple of the cell: the last column and row must exist and count the objects in them (Task 4, `TheLastPartialCellCounts`).
2. A `Mean` cell whose only objects lack the measurement: NaN, not 0, and those objects counted as skipped (Task 5, `MeanOfObjectsWithoutTheMeasurementIsNaN`).
3. An object whose anchor lies outside the scene rectangle (possible after an import of a larger collection): skipped, never an out-of-range write (Task 4, `AnAnchorOutsideTheSceneIsSkipped`).
4. A density stage that fails after binning: the raster stays unpopulated and reads as zero, no half-written file (Task 2, `AFailureInFinishLeavesNoRaster`).
5. A Float raster whose 2 × 2 block is entirely NaN: the coarse sample is NaN, not 0 (Task 3, `FloatsSkipNaNInTheMean`).

---

### Task 1: The framework: `finish`, the raster sink, the context accessors, the descriptor member

**Files:**
- Modify: `include/slideio/processor/pipeline/object_rule.hpp` (`StageDeclarationView` ~82-132, `RuleContext` ~219-368, `ObjectRule` ~381-437, `ObjectRuleFactory` ~450-507)
- Modify: `src/pipeline/object_rule.cpp` (default bodies, if the file holds the destructors; else the file that does)
- Modify: `src/workspace/detail/rule_context.hpp`, `src/workspace/detail/rule_context.cpp` (`StageRuleContext`, `DefinitionView`)
- Modify: `src/pipeline/operation_catalog.cpp:151-159` (`writeRuleDescription`), `include/slideio/processor/pipeline/operation_catalog.hpp:~613` (the descriptor's documented members)
- Modify: `tests/pipeline/test_support/test_rules.hpp` (a test rule that writes a raster)
- Modify: every test class deriving `RuleContext` or `StageDeclarationView`: `tests/pipeline/test_object_rule.cpp`, `tests/workspace/test_object_neighbours.cpp`, `tests/workspace/test_object_relate.cpp`, `tests/workspace/test_object_score.cpp` (find them with `grep -rn "public RuleContext\|public StageDeclarationView" tests`)
- Test: `tests/pipeline/test_operation_catalog.cpp`, `tests/pipeline/test_object_rule.cpp`

**Interfaces:**
- Produces, in `object_rule.hpp`:
  - `virtual void ObjectRule::finish(RuleContext& context)`: non-pure, default does nothing; documented as called once after the pass over the selection and before the stage's writers flush; a rule that writes a raster hands its tiles to `context.raster()` here.
  - `virtual bool ObjectRuleFactory::writtenRasterFormat(DataType& type, int32_t& planeCount) const`: non-pure, default returns false and leaves the outputs alone; true means every stage running this rule writes one raster of exactly that type and plane count.
  - `virtual RasterSink* RuleContext::raster() = 0`: the written raster's sink while the stage runs, null when the stage writes none (or outside the run).
  - `virtual Rect64 RuleContext::sceneRect() const = 0`: the scene's level-0 rectangle.
  - `virtual int64_t RuleContext::memoryCeilingBytes() const = 0`: the workspace configuration's ceiling.
  - `virtual bool StageDeclarationView::writesAnyRaster() const = 0`.
- Produces, in `rule_context.hpp`: `void StageRuleContext::bindRaster(RasterSink* sink) noexcept` (null takes it away); `RasterSink* raster() override`; `Rect64 sceneRect() const override` from `workspace_.scene()->getRect()` (a `std::tuple<int,int,int,int>` of x, y, width, height, as `src/run/workspace_summary.cpp:135` reads it); `int64_t memoryCeilingBytes() const override` from `workspace_.configuration().memoryCeilingBytes()`; `bool DefinitionView::writesAnyRaster() const override { return definition_.writesAnyRaster(); }`.
- Produces, in the catalog descriptor of a rule: member `writesRaster` after `correctnessReference`, `null` when the factory's `writtenRasterFormat` is false, else `{"type":"<dataTypeName(type)>","planes":<n>}`.
- Produces, in `test_rules.hpp`: `class RasterRule : public ObjectRule` and `class RasterRuleFactory : public ObjectRuleFactory` registered as `object.test.raster` by `inline const char* registerRasterTestRule()` (same once-only pattern as `registerTestRule()`). The factory's `writtenRasterFormat` gives `Float64`, 1. Parameters: `value` (real, default 7.0), `failInFinish` (boolean, default false). `apply` returns true and asserts nothing; `finish` throws `InvalidArgumentError("object.test.raster: failed in finish")` when `failInFinish`, else writes one 2 × 2 Float64 tile of `value` at level 0 with `slideRect {0, 0, 2, 2}` to `context.raster()` (which must not be null: throw `InternalError("object.test.raster: no raster sink")` if it is).

- [ ] **Step 1: Write the failing catalog tests** in `tests/pipeline/test_operation_catalog.cpp`, next to `DescribeOfARule` (~line 903):

```cpp
TEST(OperationCatalog, DescribeOfARuleWithoutARasterHasNullWritesRaster) {
    // describe("object.test.flag") parsed with rapidjson
    EXPECT_TRUE(doc["writesRaster"].IsNull());
    // member order: "correctnessReference" immediately before "writesRaster", "figuresFor" after
}

TEST(OperationCatalog, DescribeOfARuleWritingARasterNamesItsFormat) {
    registerRasterTestRule();
    // describe("object.test.raster")
    EXPECT_STREQ(doc["writesRaster"]["type"].GetString(), "Float64");
    EXPECT_EQ(doc["writesRaster"]["planes"].GetInt(), 1);
}
```

And in `tests/pipeline/test_object_rule.cpp`: `TEST(ObjectRule, FinishAndWrittenRasterFormatDefaultToNothing)`: a minimal rule subclass's `finish` runs without effect; `FlagRuleFactory("x").writtenRasterFormat(type, planes)` is false and leaves `type == DataType::Unknown`, `planes == 0`.

- [ ] **Step 2: Build and run** `./run-tests.sh -R 'OperationCatalog|ObjectRule'`. Expected: compile failure (no `writesRaster`, no `registerRasterTestRule`).

- [ ] **Step 3: Add the interface members** in `object_rule.hpp` with Doxygen, the defaults in the `.cpp` that holds the interface's destructors, the `StageRuleContext`/`DefinitionView` overrides, the descriptor member, and `RasterRule`/`RasterRuleFactory` in `test_rules.hpp`. Give every test class deriving `RuleContext` the three new overrides (`raster()` returns null, `sceneRect()` returns `{0, 0, 0, 0}`, `memoryCeilingBytes()` returns `int64_t(2) << 30`) and every `StageDeclarationView` test class `writesAnyRaster()` returning false.

- [ ] **Step 4: Build and run** `./run-tests.sh -R 'OperationCatalog|ObjectRule|ObjectNeighbours|ObjectRelate|ObjectScore|ObjectStage'`. Expected: all pass.

- [ ] **Step 5: Commit**

```bash
git add include/slideio/processor/pipeline/object_rule.hpp include/slideio/processor/pipeline/operation_catalog.hpp src/pipeline src/workspace/detail/rule_context.hpp src/workspace/detail/rule_context.cpp tests/pipeline/test_support/test_rules.hpp tests/pipeline/test_operation_catalog.cpp tests/pipeline/test_object_rule.cpp tests/workspace/test_object_neighbours.cpp tests/workspace/test_object_relate.cpp tests/workspace/test_object_score.cpp
git commit -m "feat: object rules may write a raster: finish hook, raster sink, scene rect and memory ceiling on the context, writesRaster in the descriptor"
```

---

### Task 2: An object stage that writes a raster: the registry, the gate and the run

**Files:**
- Modify: `src/workspace/stage_registry.cpp:289-310` (`validateObjectStage`: drop the `writesAnyRaster` refusal)
- Modify: `src/workspace/stage_runner.cpp` (`prepareObjects` ~361-384: the three raster checks; `runObjects` ~936-967: the raster writer, `bindRaster`, `finish`, the flush order; the call site ~1074 passes `rasterWriter`)
- Modify: `tests/workspace/test_stage_registry.cpp:1543,1590` (the two refusals of `writesRaster` on an object stage become acceptance)
- Test: `tests/workspace/test_object_stage.cpp`

**Interfaces:**
- Consumes: Task 1's `registerRasterTestRule()`, `StageRuleContext::bindRaster`, `ObjectRule::finish`, `ObjectRuleFactory::writtenRasterFormat`.
- Produces: `void runObjects(const Prepared& prepared, RasterWriterPtr& rasterWriter)`; a `RasterBindingScope` beside `EdgeBindingScope` (~145) that binds the writer's raw pointer and unbinds in its destructor.
- The gate (in `prepareObjects`, after `createRule` and before `validate`), in this order, each an `InvalidArgumentError` the existing catch turns into the `StageError`:
  1. the stage writes a raster and the factory does not: `writes raster "<r>", which <rule> does not write`;
  2. the factory writes one and the stage does not: `<rule> writes a raster, which the stage does not declare with writesRaster`;
  3. both, but the declaration differs: `raster "<r>" is <dataTypeName(planeType)> with <n> plane(s); <rule> writes <dataTypeName(type)> with <m> plane(s)` (singular `plane` for 1).
  The factory is `OperationCatalog::instance().ruleFactory(name)` or whatever accessor the catalog offers for a registered rule's factory; add a `const ObjectRuleFactory& OperationCatalog::ruleFactory(const char* name) const` (throws `InvalidArgumentError` naming an unknown rule) only if none exists.
- The run: when the definition writes a raster, `rasterWriter = store.rasters().writerForStage(stage, definition.writtenRaster())` after the discards (as `runTiles` does), `RasterBindingScope` around the pass, `rule.finish(context)` after the cursor loop and the last progress report, then `notes->flush()`, `edgeWriter->flush()`, `if (rasterWriter) rasterWriter->flush()`. The failure path is unchanged: `recordFailure` abandons the writer.

- [ ] **Step 1: Write the failing tests** in `tests/workspace/test_object_stage.cpp`, in its fixture (a workspace with an imported layer `cells` and a declared Float64 raster `r`; a second raster `i32` of `Int32`):

```cpp
TEST_F(ObjectStage, ARuleWritingARasterPopulatesIt)            // object.test.raster with writesRaster(r): Complete; rasters().isPopulated(r); the 2x2 tile reads 7.0 at (0,0); writtenAtLevel(r) == 0
TEST_F(ObjectStage, AStageWritingARasterItsRuleDoesNotIsRefused)  // object.test.flag with writesRaster(r): StageError "stage \"s\" cannot run: writes raster \"r\", which object.test.flag does not write"; status unchanged
TEST_F(ObjectStage, ARuleWritingARasterTheStageDoesNotDeclareIsRefused)  // "... object.test.raster writes a raster, which the stage does not declare with writesRaster"
TEST_F(ObjectStage, ARasterOfAnotherFormatIsRefused)           // writesRaster(i32): "... raster \"i32\" is Int32 with 1 plane; object.test.raster writes Float64 with 1 plane"
TEST_F(ObjectStage, ARerunReplacesTheRaster)                   // run with value 7, run again with value 9: reads 9.0
TEST_F(ObjectStage, AFailureInFinishLeavesNoRaster)            // run with value 7 (populated), then failInFinish=true: Failed, !isPopulated(r), sourceFor(r) reads 0

```

The refusal tests also assert the stage's status and the raster's population are unchanged. (A gate refusal of a re-run after a good run is the runner's existing order, the gate before the discard, and needs no new test.) Read the raster back as `tests/workspace/test_stage_runner.cpp:780-850` does (`rasters.sourceFor(r)->fillTile(view)`).

- [ ] **Step 2: Run** `./run-tests.sh -R 'ObjectStage'`. Expected: FAIL (the registry refuses `writesRaster`).

- [ ] **Step 3: Implement** the registry change, the gate and the run as in Interfaces. Update the two registry tests at `tests/workspace/test_stage_registry.cpp:1543,1590` so that `writesRaster` on an object stage is accepted (the other refusals stay).

- [ ] **Step 4: Run** `./run-tests.sh -R 'ObjectStage|StageRegistry|StageRunner|Staleness'`. Expected: all pass.

- [ ] **Step 5: Commit**

```bash
git add src/workspace/stage_registry.cpp src/workspace/stage_runner.cpp tests/workspace/test_stage_registry.cpp tests/workspace/test_object_stage.cpp
git commit -m "feat: an object stage may write a raster when its rule does; the gate checks the declaration against the rule"
```

(Add `include/slideio/processor/pipeline/operation_catalog.hpp src/pipeline/operation_catalog.cpp` to the first line if a factory accessor was added.)

---

### Task 3: The pyramid's float reducer skips NaN

**Files:**
- Modify: `src/storage/detail/pyramid_tiff_writer.cpp:338-368` (`reduceMean`)
- Modify: `docs/superpowers/specs/sds/03-storage.md:~1420-1426` (the S43 float sentence), `docs/superpowers/specs/sds/07-reporting.md:~532` (one clause)
- Test: `tests/storage/test_pyramid_tiff_writer.cpp` (next to `IntegersTakeTopLeftFloatsTakeTheMean`, ~298)

**Interfaces:**
- `reduceMean` sums only samples that are not NaN (`std::isnan` on the loaded double) and divides by their number; a block with none present that is not NaN stores NaN (`std::numeric_limits<double>::quiet_NaN()` through `Codec::store`). The edge-block rule (1 or 2 samples present) is unchanged.

- [ ] **Step 1: Write the failing test**

```cpp
TEST(PyramidTiffWriter, FloatsSkipNaNInTheMean) {
    // a Float32 page of 1024 x 1024 whose block at (0,0) holds {1, NaN, 3, NaN} -> 2.0f at page 1 (0,0)
    // block at (2,0) holds {NaN, NaN, NaN, NaN} -> isnan at page 1 (1,0)
    // block at (4,0) holds {5, 5, 5, 5} -> 5.0f (no change)
    // the same three blocks as Float64 -> 2.0, NaN, 5.0; as Float16 -> 2.0, NaN, 5.0
}
```

- [ ] **Step 2: Run** `./run-tests.sh -R 'PyramidTiffWriter'`. Expected: FAIL (NaN at the first block).

- [ ] **Step 3: Implement** in `reduceMean`; update the SDS 03 S43 sentence to "Float types take the mean of the samples present that are not NaN, NaN only when every sample present is NaN (NaN means no data)" and SDS 07's clause "floating types the mean" to "floating types the mean of the samples that are not NaN".

- [ ] **Step 4: Run** `./run-tests.sh -R 'PyramidTiffWriter|StorageRaster|RasterWriter|RasterLifecycle|Export'`. Expected: all pass.

- [ ] **Step 5: Commit**

```bash
git add src/storage/detail/pyramid_tiff_writer.cpp tests/storage/test_pyramid_tiff_writer.cpp docs/superpowers/specs/sds/03-storage.md docs/superpowers/specs/sds/07-reporting.md
git commit -m "feat: the pyramid's float reducer skips NaN, so NaN means no data in every float raster"
```

---

### Task 4: `object.density`: Count and Density, the grid, the refusals, the memory bound

**Files:**
- Create: `src/workspace/rules/density.cpp`
- Modify: `src/workspace/rules/builtin_rules.cpp:39-44` (`registerOne("object.density", &makeDensityFactory)`), `src/workspace/rules/builtin_rules.hpp` (the factory declaration, as the others), `src/workspace/CMakeLists.txt:12-17`
- Create: `tests/workspace/test_object_density.cpp`; register it in `tests/workspace/CMakeLists.txt` as the other rule tests are

**Interfaces:**
- Produces: `ObjectRuleFactoryPtr makeDensityFactory()`; the rule `object.density` with parameters `cellSizeUm` (real), `cellSizePx` (integer), `statistic` (enumeration `Count`, `Density`, `Sum`, `Mean`, default `Count`), `measurement` (text, default empty), `assertedBy` (text, default empty); the factory's `writtenRasterFormat` gives `Float64`, 1; `description` and `correctnessReference` ("Analytic: hand-laid objects on a grid") filled.
- `create` refusals (`checkValues`): both or neither cell size (`parameter 'cellSizePx' and cellSizeUm are both given; give one` / `parameter 'cellSizePx' or cellSizeUm is needed`); `cellSizeUm` not finite or ≤ 0 (`must be finite and above 0`); `cellSizePx` < 1 (`must be at least 1`); `Sum`/`Mean` with empty `measurement` (`parameter 'measurement' is needed by statistic Sum`); `measurement` or `assertedBy` with `Count`/`Density` (`parameter 'measurement' has no use with statistic Count`); `assertedBy` without `measurement` (`parameter 'assertedBy' needs the measurement it asserted, in measurement`).
- `validate` refusals: `cellSizeUm` or `Density` without a pixel size (`parameter 'cellSizeUm' needs the workspace's pixel size` / `parameter 'statistic' Density needs the workspace's pixel size`); the memory bound (`parameter '<cell key>' <value> gives a grid of <columns> x <rows> cells, <bytes> bytes, above the memory ceiling of <ceiling> bytes`); `assertedBy` naming an unknown stage or one not declared with `dependsOn` (`parameter 'assertedBy' names stage "x", which the workspace does not have` / `..., which the stage does not declare with dependsOn`; reuse the helper `neighbours.cpp` uses for `labelledBy` if it fits, else the two checks inline).
- `validate` computes and keeps `c`, the grid size and the scene origin; `prepare` allocates the grid (`std::vector<double>` of sums, and `std::vector<int64_t>` of counts only for `Sum`/`Mean`) and resolves `assertedBy` to a `StageId`; `apply` bins by `object.id().anchorPoint()` (returns false for an anchor outside the scene rectangle); `finish` writes the grid in tiles of at most 1024 × 1024 cells through `context.raster()` (`BlockView(width, height, Rect64{x0 + i0·c, y0 + j0·c, width·c, height·c}, 0, &plane, 1)` with a `BlockPlane` of `DataType::Float64`, row stride `width·8`, `sourceChannel` 0), computing each cell's value at write time (`Count`: count; `Density`: count / area; `Sum`: sum; `Mean`: sum / n or NaN when n is 0).
- Test fixture (`ObjectDensity`, modelled on `tests/workspace/test_object_neighbours.cpp:266-300`): `open(outlines, pixelSize, properties, side)` creating the workspace on a blob slide of `side × side` and importing `cells`; `declareRaster("density", DataType::Float64, 1)`; `run(parameters)` declares a stage `density` with `selectsObjects(ObjectQuery().layer(cells)).objectRule("object.density", parameters).writesRaster(raster)` and runs it; `grid(columns, rows, c)` reads the raster back through `sourceFor` with one `BlockView` of `columns × rows` at level 0 over `{0, 0, columns·c, rows·c}` and returns `std::vector<double>`; `at(grid, i, j)`.
- Hand scene: squares of side 10 with top-left corners at (5,5), (15,15), (100,100), (199,199), (250,120), (640,640); slide side 650; the test first asserts each imported object's `anchorPoint()` is its top-left corner (if the import's anchor convention differs, compute the expected cells from the anchors read back and say so in a comment).

- [ ] **Step 1: Write the failing tests**

```cpp
TEST_F(ObjectDensity, CountsByHand)              // cellSizePx 100, side 650, pixel size 0: grid 7x7; (0,0)=2, (1,1)=2, (2,1)=1, (6,6)=1, every other cell 0; counters: annotated 6, unannotated 0
TEST_F(ObjectDensity, TheLastPartialCellCounts)  // the (6,6) cell covers 600..699 while the scene ends at 649: the object at (640,640) is in it; rasters().writtenAtLevel == 0
TEST_F(ObjectDensity, AnAnchorAtACellsFirstAndLastPixelIsInThatCell)  // (100,100) and (199,199) both in (1,1)
TEST_F(ObjectDensity, CellSizeInMicrometres)     // pixel size 0.25, cellSizeUm 2.5 -> c 10: the object at (5,5) is in (0,0), (15,15) in (1,1), (250,120) in (25,12)
TEST_F(ObjectDensity, ATinyCellSizeIsOnePixel)   // pixel size 1, cellSizeUm 0.1 -> c 1: grid 650x650, (5,5)=1, (6,5)=0
TEST_F(ObjectDensity, DensityPerSquareMillimetre) // pixel size 1, cellSizePx 100, Density: (0,0)=200.0, (2,1)=100.0, (0,1)=0.0
TEST_F(ObjectDensity, DensityWithoutAPixelSizeIsRefused)   // StageError "... parameter 'statistic' Density needs the workspace's pixel size"
TEST_F(ObjectDensity, CellSizeUmWithoutAPixelSizeIsRefused)
TEST_F(ObjectDensity, AnAnchorOutsideTheSceneIsSkipped)   // a square at (700,700) on the 650 slide (import accepts it, or, if the import clips it, a square at (645,645) whose anchor is inside: then assert it counts and drop the outside case with a comment); unannotated 1 when outside
TEST_F(ObjectDensity, EveryParameterRefusal)      // each checkValues refusal text above, through OperationCatalog::createRule
TEST_F(ObjectDensity, AGridAboveTheMemoryCeilingIsRefused)  // Configuration built with memoryCeilingBytes(1000): cellSizePx 1 on 650x650 = 3380000 bytes: the message names 650 x 650, 3380000 and 1000
TEST_F(ObjectDensity, TheDescriptorNamesTheRaster)   // describe("object.density"): writesRaster {type Float64, planes 1}, parameters cellSizeUm, cellSizePx, statistic (enum of four), measurement, assertedBy
TEST_F(ObjectDensity, ARerunReplacesTheGrid)     // run at cellSizePx 100, then at 325: reads the 2x2 grid (0,0)=4 ... (the objects at (5,5),(15,15),(100,100),(199,199) are in (0,0); (250,120) in (0,0) too: x 250 < 325, y 120 < 325 -> (0,0)=5; (640,640) -> (1,1)=1)
```

- [ ] **Step 2: Run** `./run-tests.sh -R 'ObjectDensity'`. Expected: FAIL (unknown rule).

- [ ] **Step 3: Implement** `density.cpp` (rule, factory, `makeDensityFactory`), register it, add it to CMake.

- [ ] **Step 4: Run** `./run-tests.sh -R 'ObjectDensity|OperationCatalog'`. Expected: all pass.

- [ ] **Step 5: Commit**

```bash
git add src/workspace/rules/density.cpp src/workspace/rules/builtin_rules.cpp src/workspace/rules/builtin_rules.hpp src/workspace/CMakeLists.txt tests/workspace/test_object_density.cpp tests/workspace/CMakeLists.txt
git commit -m "feat: object.density bins selected objects into a coarse grid and writes it as a raster"
```

---

### Task 5: `Sum`, `Mean`, `assertedBy`, the read-back and the pipeline file

**Files:**
- Modify: `src/workspace/rules/density.cpp` (if Task 4 left `Sum`/`Mean`/`assertedBy` incomplete; else only tests)
- Test: `tests/workspace/test_object_density.cpp`, `tests/run/test_pipeline_file.cpp` (~line 205, the object-stage JSON), `tests/run/test_slide_run.cpp`

**Interfaces:**
- Consumes: Task 4's fixture; `object.score` as `tests/workspace/test_object_score.cpp:130-140` declares it (it asserts `<prefix>.<name>` measurements, which `assertedBy` reads); the raster-reading pipeline stage as `tests/workspace/test_stage_runner.cpp:770-850` builds one (`readsRaster` binding plus `pixel.from_auxiliary`).
- The measurement of an object: `object.measurement(name, out)` when `assertedBy` is empty, else `object.assertedMeasurement(name, stage, out)`; an object without it: not binned for `Sum`/`Mean`, `apply` returns false.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST_F(ObjectDensity, SumAndMeanOfAProducerMeasurement)   // properties "measurements.score": 0.5 and 1.5 for (5,5) and (15,15); 2.0 for (100,100); none for (199,199); 4.0 for (250,120); 1.0 for (640,640). cellSizePx 100. Sum: (0,0)=2.0, (1,1)=2.0, (2,1)=4.0, (6,6)=1.0, (0,1)=0.0. Mean: (0,0)=1.0, (1,1)=2.0, (2,1)=4.0, (6,6)=1.0, (0,1) isnan. Counters: annotated 5, unannotated 1
TEST_F(ObjectDensity, MeanOfObjectsWithoutTheMeasurementIsNaN)  // only the (199,199) object has no score and sits alone: move it to (300,300) -> cell (3,3): Mean isnan, Sum 0.0
TEST_F(ObjectDensity, AnAssertedMeasurementThroughAssertedBy)   // a stage `score` (object.score) asserts `s.score` (or whatever prefix.name it gives); density with measurement "s.<name>", assertedBy "score", the stage declared with dependsOn("score"): the same sums as the producer's values
TEST_F(ObjectDensity, AssertedByWithoutDependsOnIsRefused)     // "... parameter 'assertedBy' names stage \"score\", which the stage does not declare with dependsOn"
TEST_F(ObjectDensity, AssertedByNamingAnUnknownStageIsRefused)
TEST_F(ObjectDensity, ALaterStageReadsTheGridBack)   // pipeline stage: readsRaster("density", raster) + pixel.from_auxiliary writing raster `copy` (Float64) at level 0; read `copy` at level 0 over {0,0,650,650}: pixel (0,0) == 2.0, (99,99) == 2.0, (100,0) == 0.0, (640,640) == 1.0; then re-run density at cellSizePx 325: the reading stage is Stale
TEST_F(ObjectDensity, TheRasterGoesStaleWithTheObjects)  // re-import cells (or re-run the import stage): the density stage is Stale
```

And in `tests/run/test_pipeline_file.cpp`: an object stage with `"writesRaster":"density"` round-trips (`fromWorkspace` → text → `PipelineFile::parse` → the definition has `writesAnyRaster()` and the rule name); in `tests/run/test_slide_run.cpp`: a `SlideRun` from such a file completes the density stage and populates the raster (model on the existing object-stage run test there).

- [ ] **Step 2: Run** `./run-tests.sh -R 'ObjectDensity|PipelineFile|SlideRun'`. Expected: the new cases FAIL.

- [ ] **Step 3: Implement** what is missing in `density.cpp`; no product change is expected in `src/run`.

- [ ] **Step 4: Run** `./run-tests.sh -R 'ObjectDensity|PipelineFile|SlideRun|Staleness'`. Expected: all pass.

- [ ] **Step 5: Commit**

```bash
git add src/workspace/rules/density.cpp tests/workspace/test_object_density.cpp tests/run/test_pipeline_file.cpp tests/run/test_slide_run.cpp
git commit -m "test: object.density sums and means, asserted measurements, the read-back by a pixel stage, pipeline file and SlideRun"
```

---

### Task 6: Documentation and traceability

**Files:**
- Modify: `docs/requirements.md` (header: version 0.37, date 2027-01-01; a "Changes in 0.37" paragraph before the 0.36 one; `UR-SPA-3` after `UR-SPA-2` ~line 1535)
- Modify: `docs/superpowers/specs/sds/04-workspace.md` (§4.2 object-stage contract ~300-760 where `objectRule`/`selectsObjects` are described; §4.3 ~869+ the `declare` refusal list at ~513 and the object-stage refusals; §4.4 "Object stages (UR-STG-14)" ~1794-1852: the gate's three raster cases after case 4, the run's `finish` and raster flush)
- Modify: `docs/superpowers/specs/sds/05-pipeline.md` §5.3a (~895: `finish`, `raster()`, `sceneRect()`, `memoryCeilingBytes()`, `writtenRasterFormat`, `writesAnyRaster`, the descriptor member)
- Modify: `docs/superpowers/specs/sds/06-algorithm.md` §6.11 (a `### object.density` subsection after `object.relate`, ~line 4087+: parameters table, refusals, the grid, the statistics, the memory bound, the overview note)
- Modify: `docs/superpowers/specs/sds/08-class-diagrams.md` (~1341, 1613: `finish`, `writtenRasterFormat` where `ObjectRule`/`ObjectRuleFactory` are drawn)
- Create: `docs/algorithms/density.md` (modelled on `docs/algorithms/neighbours.md`)
- Modify: `docs/traceability.md` (~620: rows `UR-SPA-3` → `tests/workspace/test_object_density.cpp` and `tests/workspace/test_object_stage.cpp` and `tests/storage/test_pyramid_tiff_writer.cpp` naming the tests of Tasks 2-5)
- Modify: `docs/roadmap-mcp.md` (row 2.4 done; row 2.3's "bindings follow" → "bindings shipped")
- Modify: `docs/superpowers/specs/2027-01-01-density-rasters-design.md` (an "As built" section only where the build departed from the design)

**Interfaces:** UR-SPA-3 text (Must): "The library shall **bin the objects of a selection into a coarse grid and write it as a raster**: for each cell of a chosen size in micrometres or level-0 pixels, aligned to the scene origin, the number of selected objects whose anchor pixel it holds, that number per square millimetre, or the sum or mean of one measurement over them, as a Float64 raster one stage writes and any later stage reads back; a cell without objects holds 0, or NaN for a mean; a grid above the workspace's memory ceiling is refused before the run. *Acceptance:* hand-laid objects give the counts, densities, sums and means cell by cell, including the last partial cell and an anchor on a cell's first and last pixel; the statistics without a pixel size, an asserted measurement without `dependsOn` and a grid above the ceiling are refused before the run; a later pixel stage reads each cell's value over its footprint and goes stale when the grid is rewritten; a failed run leaves no raster; the raster's overviews skip NaN (`tests/workspace/test_object_density.cpp`, `tests/workspace/test_object_stage.cpp`, `tests/storage/test_pyramid_tiff_writer.cpp`)."

- [ ] **Step 1: Write** every document listed, with the test names as committed in Tasks 2-5 (`grep -n "^TEST" tests/workspace/test_object_density.cpp tests/workspace/test_object_stage.cpp tests/storage/test_pyramid_tiff_writer.cpp`).

- [ ] **Step 2: Check** that every test named in `docs/traceability.md` and in UR-SPA-3's acceptance exists: `for t in $(grep -o 'ObjectDensity\.[A-Za-z]*' docs/traceability.md); do grep -q "${t#*.}" tests/workspace/test_object_density.cpp || echo "missing $t"; done` prints nothing.

- [ ] **Step 3: Commit**

```bash
git add docs/requirements.md docs/superpowers/specs/sds/04-workspace.md docs/superpowers/specs/sds/05-pipeline.md docs/superpowers/specs/sds/06-algorithm.md docs/superpowers/specs/sds/08-class-diagrams.md docs/algorithms/density.md docs/traceability.md docs/roadmap-mcp.md docs/superpowers/specs/2027-01-01-density-rasters-design.md
git commit -m "docs: density rasters: UR-SPA-3, SDS 04/05/06/08, algorithm document, traceability, roadmap 2.4"
```
