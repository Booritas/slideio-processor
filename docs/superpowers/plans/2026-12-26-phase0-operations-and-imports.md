# Phase 0, plan 2: pixel arithmetic, import stages and `measure.intensity` — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Three per-pixel operations (raster into the chain, arithmetic, whole-slide rescale); GeoJSON and label-mask imports as a third stage form that pipeline files and whole-slide runs carry; an operation that measures another layer's objects in any plane chain.

**Architecture:** An `Operation::readsSceneInput()` flag lets the tile evaluator skip the scene decode. The pixel operations follow `pixel.convert_type` (per-pixel, halo zero) and `pixel.threshold_percentile` (whole-slide pass through `needsGlobalContext`). `segment.contours` names its current value-keyed tracing `Distinct` and gains `Foreground` and a `valueMeasurement`. `StageDefinition::importsFile()` makes an import stage; `StageRunner::run()` dispatches on it: GeoJSON through `GeoJsonImporter`, a label mask through a scene-backed `TileRasterSource` and the pipeline `[pixel.from_auxiliary, segment.contours]`. `PipelineFile` accepts stage record version 2 and `SlideRun::importPath()` overrides a path per run. `measure.intensity` reads a layer bound with `LayerRasterContent::ObjectAnchor`, owns an object by its anchor pixel, and asserts measurements through the stage's `AnnotationSink`.

**Tech Stack:** C++17, CMake, gtest, SlideIO, OpenCV (private to the engine), rapidjson; `./build.sh --warnings-as-errors` then `./run-tests.sh -R '<regex>'` (never two test runs at once). Branch `feat/phase0-operations` from `main` after plan 1 (`2026-12-26-phase0-store-and-descriptions.md`) has merged: it needs `BuiltinDescription`, the oracle and the stored counters.

**Spec:** `docs/superpowers/specs/2026-12-26-phase0-mcp-foundations-design.md`, sections 1 (the two decisions), 3, 6.4, 6.5, 6.6, 8, 12.

## Global Constraints

- No STL in `include/`; pimpl and the export macros; `const char*` in, owned strings out.
- Every source file starts with a `// Requirements: ...` line. New ids: UR-PIX-10 (`pixel.math`), UR-PIX-11 (`pixel.rescale`), UR-PIX-12 (`pixel.from_auxiliary` and `readsSceneInput`), UR-SEG-13 (`valueMode`, `valueMeasurement`), UR-SEG-14 (`measure.intensity`), UR-RES-20 (import stages), UR-RES-21 (label-mask import), UR-STG-13 (import stages in files, `importPath`). Added to `docs/requirements.md` in Task 12.
- Every new operation: a `BuiltinDescription` with every key declared (plan 1's oracle fails otherwise), `correctnessReference` and `complexityNote` texts, working-set figures measured by `tests/algorithm/support/working_set_check.hpp`, `-ffp-contract=off` already set.
- Exactness: tiled and untiled results equal to the last bit for integral output and within one ulp for floating output (spec §8); objects identical at two tile sizes.
- Error texts: `InvalidArgumentError` for caller faults prefixed with the operation name (`pixel.math: `); binding refusals on the first tile as `segment.refine_objects` does; `StageError` naming the stage for runner refusals; paths may appear in messages.
- A stage record without an import is still written at `stageRecordVersion` 1, so existing stages redeclare equal; version 2 is written only when the record carries `import`.
- Commit after every task; never push or merge without the user's say.
- Three spec details are realised differently, on the grounding of the code: the identity raster of spec 6.6 is the existing `LayerRasterContent::ObjectAnchor` (one packed anchor per pixel, identity by construction), so no identity policy or bounding-box table is added; an object "fits inside the halo rect" when none of its pixels lies on a halo side strictly inside the level, the rule `LabelImageOperation` applies (`label_image.cpp:149-184`), so no bounding box is needed; and the label mapping of a label-mask import is asserted by the runner after the pipeline through the stage's `AnnotationWriter`, keyed on the `maskValue` measurement, instead of inside `segment.contours`.

## Review Focus

1. `pixel.math` with `operand: Auxiliary` whose raster has fewer planes than `auxiliaryPlane` names: refused on the first tile naming the binding and the plane, not an out-of-bounds read (Task 3 `AuxiliaryPlaneOutOfRangeIsNamed`).
2. `pixel.rescale` on a plane that is constant over the whole slide: every pixel maps to `outputLow`, no division by zero, no NaN (Task 4 `ConstantPlaneMapsToOutputLow`).
3. A label mask with a region that spans three tiles in a row at a tile size smaller than the region: one object, traced identically at the two tile sizes, with one `maskValue` (Task 9 `RegionSpanningThreeTilesIsOneObject`).
4. A pipeline file with an import stage replayed on a second slide with `importPath` pointing at a missing file: `StageError` naming the stage and the path, the stage Failed with that outcome, nothing written (Task 10 `MissingOverriddenFileFailsTheStage`).
5. `measure.intensity` over a layer whose objects overlap (two stored objects share pixels): each pixel counts for the object `ObjectAnchor` chose (the smaller id, per `LayerRasterSource.AnchorContentSmallestIdWins`), so the two objects' pixel counts never double-count (Task 11 `OverlappingObjectsSplitPixelsBySmallestId`).

---

### Task 1: `Operation::readsSceneInput()` and the evaluator skip

**Files:**
- Modify: `include/slideio/processor/pipeline/operation.hpp` (beside `needsGlobalContext()`), `src/pipeline/operation.cpp` (default)
- Modify: `src/pipeline/detail/run_plan.hpp/.cpp` (a `bool readsSceneInput` on the plan: the chain's first operation's answer), `src/pipeline/detail/tile_evaluator.cpp` (the scene read, ~252: when the plan says false, allocate and zero-fill the input block instead of reading)
- Modify: `tests/pipeline/test_support/test_operations.hpp/.cpp` (a `test.no_scene` operation returning false that writes a constant)
- Test: `tests/pipeline/test_tile_evaluator.cpp` or `test_scene_reader.cpp` (where scene reads are counted; read both first)

**Interfaces:**
- Produces: `virtual bool readsSceneInput() const;` default true; doc: "false for an operation that ignores `input()`; consulted for the chain's first operation only; the run then allocates a zero-filled input block and decodes nothing. `sourceInput()` is that block."
- Produces: `RunPlan::readsSceneInput` (true unless the first operation says false).

- [ ] **Step 1: Write the failing test** — `TEST(TileEvaluator, FirstOperationThatReadsNoSceneInputSkipsTheDecode)`: a counting `SceneReader` (or the scene stub the tests use) sees zero reads over a 4-tile run with `test.no_scene` first; the output is the constant; with the operation second the reads are 4.
- [ ] **Step 2: Run it to verify it fails** — `./run-tests.sh -R 'TileEvaluator.FirstOperation'`; expected: compile failure.
- [ ] **Step 3: Implement**
- [ ] **Step 4: Run** `./run-tests.sh -R 'pipeline\.'`; expected pass.
- [ ] **Step 5: Commit** — `git commit -m "feat(pipeline): an operation may declare it reads no scene input; the evaluator skips the decode"`

### Task 2: `pixel.from_auxiliary`

**Files:**
- Create: `src/algorithm/pixel/from_auxiliary.cpp`; add to `src/algorithm/CMakeLists.txt`, `src/algorithm/detail/builtin_operations.hpp` (`makeFromAuxiliaryFactory`), `registry.cpp` (`registerPixelOperations`)
- Create: `include/slideio/processor/algorithm/pixel/from_auxiliary.hpp` if the other pixel operations have typed-parameter headers under `include/slideio/processor/algorithm/pixel/` (read `convert_type`'s; mirror it) — otherwise by-name only
- Test: `tests/algorithm/test_from_auxiliary.cpp`

**Interfaces:**
- Consumes: Task 1.
- Produces: operation `pixel.from_auxiliary`; parameters `auxiliaryName` (rasterBinding, required), `plane` (integer, default -1, minimum -1), `planeCount` (integer, minimum 1; required when `plane` is -1, refused when `plane` ≥ 0), `outputType` (enum of `dataTypeName()` spellings, required). `arity()` Joint; `supportedTypes()` all; `halo()` none; `readsSceneInput()` false; `outputPlaneCount(n)` = `planeCount` or 1; `outputType(_)` = `outputType`; `apply` copies the bound raster's planes (all, or `plane`) into the output; first-tile refusals: binding unbound ("binding 'x' is not bound"), plane type differs ("binding 'x' has type A, the operation declares B"), plane count differs, `plane` out of range. Working set 0.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(FromAuxiliary, CopiesAllPlanesOfAStoredRaster)       // runWithRasters harness; output == raster at two tile sizes
TEST(FromAuxiliary, CopiesOnePlane)
TEST(FromAuxiliary, CopiesARasterisedLayer)                 // readsLayerAsRaster-style binding (runWithAnchors harness), Label content
TEST(FromAuxiliary, RefusalsNameTheBinding)                // unbound, wrong type, wrong count, plane out of range
TEST(FromAuxiliary, ParametersAreValidatedAtCreation)      // planeCount with plane>=0; missing outputType
TEST(FromAuxiliary, WorkingSetIsZero)
```

- [ ] **Step 2: Run to verify they fail** — compile failure.
- [ ] **Step 3: Implement**, description "Replaces the chain's planes with an auxiliary raster's", correctness reference "Identity: output equals the bound raster", complexity "O(n) in the samples copied".
- [ ] **Step 4: Run** `./run-tests.sh -R 'FromAuxiliary|DeclarationsOracle|Registry'`; expected pass.
- [ ] **Step 5: Commit** — `git commit -m "feat(algorithm): pixel.from_auxiliary brings a bound raster into the plane chain"`

### Task 3: `pixel.math`

**Files:**
- Create: `src/algorithm/pixel/math.cpp` (+ CMake, `builtin_operations.hpp`, `registry.cpp`)
- Test: `tests/algorithm/test_math.cpp`

**Interfaces:**
- Produces: operation `pixel.math` with the parameter table of spec 6.4 exactly (`operation` enum spellings `Add, Subtract, Multiply, Divide, Minimum, Maximum, Invert, Log, Exp, Abs, Clip, Scale`; `operand` enum `Constant, Plane, Auxiliary` default `Constant`; `constant`, `constant2` real default 0; `plane`, `auxiliaryPlane` integer default 0 minimum 0; `auxiliaryName` rasterBinding default `""`; `outputType` enum `Same, Float32, Float64` default `Same`). `arity()` Joint; `supportedTypes()` all; `halo()` none; `outputPlaneCount(n)` = n; `outputType(t)` = t, Float32 or Float64. Semantics fixed by spec 6.4: double arithmetic; integral output rounds half away from zero and saturates; `Divide` by zero → 0; `Invert` = `typeMax - x` integral, `1 - x` floating; `Log` = `log(max(x, DBL_MIN))`; `Exp`/`Log` with `Same` on an integral input refused at creation ("pixel.math: operation 'Log' needs a floating outputType for an integral input" — at creation the input type is unknown, so refuse on the first tile instead, naming the plane type); a `Plane` operand equal to the plane itself allowed. Binary operations broadcast the operand to every plane. First-tile refusals for `Auxiliary`: unbound binding; `auxiliaryPlane` ≥ the raster's plane count ("binding 'x' has 1 plane, auxiliaryPlane 2 is out of range").

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(Math, EveryOperationMatchesADoubleReferenceOnEveryType)   // applyDirect vs a per-pixel double evaluation; integral rounding/saturation
TEST(Math, PlaneAndAuxiliaryOperands)                           // runWithRasters; broadcast across planes
TEST(Math, DivideByZeroYieldsZeroAndInvertPerTypeFamily)
TEST(Math, LogOnZeroAndExpOverflowSaturate)
TEST(Math, AuxiliaryPlaneOutOfRangeIsNamed)
TEST(Math, TiledEqualsUntiled)                                  // two tile sizes, last-bit equal
TEST(Math, WorkingSetIsDeclared)
```

- [ ] **Step 2: Run to verify they fail**
- [ ] **Step 3: Implement**; one templated per-pixel kernel over `(inputType, outputType)` with a `std::function`-free functor per operation; reference "Analytic: per-pixel double arithmetic"; complexity "O(n) in the samples".
- [ ] **Step 4: Run** `./run-tests.sh -R 'Math|DeclarationsOracle'`; expected pass.
- [ ] **Step 5: Commit** — `git commit -m "feat(algorithm): pixel.math combines planes with a constant, a plane or a bound raster"`

### Task 4: `MinMax` reduction and `pixel.rescale`

**Files:**
- Modify: `include/slideio/processor/pipeline/reduction.hpp`, `src/pipeline/reduction.cpp` (class `MinMax`)
- Modify: `src/algorithm/detail/histogram_threshold.hpp/.cpp` — extract `BinShape binShapeFor(DataType type, const HistogramRange& range, const char* operationName)` as a free function the base and `pixel.rescale` both call (the range struct is whatever `shapeFor` reads: lines 22-40 and 442-465)
- Create: `src/algorithm/pixel/rescale.cpp` (+ CMake, `builtin_operations.hpp`, `registry.cpp`)
- Test: `tests/pipeline/test_reduction.cpp` (MinMax), `tests/algorithm/test_rescale.cpp`

**Interfaces:**
- Produces: `class SLIDEIO_PROCESSOR_ENGINE_EXPORTS MinMax : public Reduction { MinMax(); void accumulate(const BlockView&, int64_t) override; void combine(const Reduction&) override; bool isOrderIndependent() const override /* true */; bool isEmpty() const noexcept; double minimum() const; double maximum() const; }` — over plane 0 of the block, every sample type, NaN skipped; `minimum()`/`maximum()` throw `InvalidArgumentError` when empty.
- Produces: operation `pixel.rescale`: `mode` enum `MinMax, Percentile, Fixed` default `MinMax`; `lowPercentile` 1, `highPercentile` 99 (real, 0..100, low < high checked at creation); `inputLow`, `inputHigh` (real, required together when `Fixed`); `outputLow` 0, `outputHigh` 1 (real); `outputType` enum `Same, Float32, Float64` default `Float32`; `clip` boolean default true; plus `histogramMinimum`, `histogramMaximum`, `binCount` with the rule and defaults of the thresholds (declared with `appendHistogramRange`). `arity()` PerChannel; `needsGlobalContext()` true for `MinMax` and `Percentile`; `accumulate` feeds one `MinMax` or one `Histogram64` per plane (the histogram built from `binShapeFor`); `combine`, `finalizeAccumulation` fix per-plane `low`/`high` (a percentile is its bin's lower edge); `apply` maps `(x - low) / (high - low)` onto `[outputLow, outputHigh]`, clipped when `clip`; `high == low` maps every pixel to `outputLow`. `accumulatedStateBytes` declared as the thresholds declare theirs.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(Reduction, MinMaxOverTypesSkipsNaNAndCombines)
TEST(Rescale, MinMaxMapsAPlaneOntoTheOutputRange)            // per plane ranges differ; two tile sizes equal
TEST(Rescale, PercentileUsesTheBinLowerEdge)                 // Byte input; reference computed from a 256-bin histogram
TEST(Rescale, FloatInputNeedsTheHistogramRangeForPercentile) // refused at creation naming histogramMinimum
TEST(Rescale, FixedNeedsNoPass)                              // needsGlobalContext false
TEST(Rescale, ConstantPlaneMapsToOutputLow)
TEST(Rescale, ClipOffLetsValuesExceedTheRange)
TEST(Rescale, AccumulatedStateIsDeclared)
```

- [ ] **Step 2: Run to verify they fail**
- [ ] **Step 3: Implement**; reference "Analytic: an affine map of the whole-slide range, the range from an exact min/max or a histogram bin edge"; complexity "O(n) twice in the samples, once for the pass".
- [ ] **Step 4: Run** `./run-tests.sh -R 'Reduction|Rescale|Threshold|DeclarationsOracle'`; expected pass (the thresholds unchanged by the extraction).
- [ ] **Step 5: Commit** — `git commit -m "feat(algorithm): pixel.rescale maps a whole-slide range, with a MinMax reduction"`

### Task 5: `segment.contours`: `valueMode` and `valueMeasurement`

**Files:**
- Modify: `src/algorithm/segment/contours.cpp` (`trace`, ~203-240; the parser; the declarations), `include/slideio/processor/algorithm/segment/segment.hpp` (`ContoursParameters` setters `valueMode(ValueMode)`, `valueMeasurement(const char*)`; `enum class ValueMode : int32_t { Distinct, Foreground }`)
- Test: `tests/algorithm/test_contours.cpp`

**Interfaces:**
- Produces: `valueMode` enum spellings `Distinct` (default; today's tracing) and `Foreground` (the adjacency predicate is "both non-zero", the join key `joinKeyOf(1)` for every region); `valueMeasurement` text default `""`: when set, every emitted object carries measurement `<valueMeasurement>` = the region's value as a double, `MeasurementUnit::Dimensionless` (read how `emitRegions` attaches measurements — `MeasurementPlan`/`region_emit.hpp` — and add the value there). A stored record without `valueMode` replays as `Distinct`.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(Contours, DistinctIsTheDefaultAndKeepsTouchingValuesApart)   // the existing behaviour pinned by name
TEST(Contours, ForegroundMergesTouchingValues)                     // two touching values -> one object; across a seam too
TEST(Contours, ValueMeasurementCarriesTheRegionValue)              // "maskValue" == 7.0, Dimensionless; absent when unset
TEST(Contours, RecordWithoutValueModeReplaysAsDistinct)            // parameters bag without the key
```

- [ ] **Step 2: Run to verify they fail**
- [ ] **Step 3: Implement**
- [ ] **Step 4: Run** `./run-tests.sh -R 'Contours|Seg3|DeclarationsOracle'`; expected pass.
- [ ] **Step 5: Commit** — `git commit -m "feat(algorithm): segment.contours names its value-keyed tracing Distinct, adds Foreground and valueMeasurement"`

### Task 6: A scene-backed `TileRasterSource`

**Files:**
- Create: `include/slideio/processor/masks/scene_raster_source.hpp`, `src/masks/scene_raster_source.cpp`; `include/slideio/processor/masks/masks.hpp` (include); `src/masks/CMakeLists.txt`
- Test: `tests/masks/test_scene_raster_source.cpp`

**Interfaces:**
- Produces: `SLIDEIO_PROCESSOR_ENGINE_EXPORTS TileRasterSourcePtr makeSceneRasterSource(std::shared_ptr<slideio::Scene> scene, int32_t channel);` — `planeCount()` 1, `planeType()` the channel's SlideIO type mapped by `core/data_type.hpp`; `fillTile(out)` reads the view's rect at the view's level/scale through the scene's block read, as `src/storage/raster_source.cpp` fills from a stored TIFF (mirror its view checks, ruling S50); a scene whose level does not match the view's scale is refused with `InvalidArgumentError`.

- [ ] **Step 1: Write the failing tests** — `TEST(SceneRasterSource, FillsATileFromAChannel)`, `TEST(SceneRasterSource, RefusesAViewOfAnotherTypeOrPlaneCount)`, `TEST(SceneRasterSource, FillsAtALowerLevel)`; use `tests/workspace/support/test_slide.hpp` writers for the scene.
- [ ] **Step 2: Run to verify they fail**
- [ ] **Step 3: Implement**
- [ ] **Step 4: Run** `./run-tests.sh -R 'SceneRasterSource|masks\.'`; expected pass.
- [ ] **Step 5: Commit** — `git commit -m "feat(masks): a TileRasterSource over a SlideIO scene channel"`

### Task 7: The import form of `StageDefinition` and its record

**Files:**
- Modify: `include/slideio/processor/workspace/stage_definition.hpp`, `src/workspace/stage_definition.cpp`
- Modify: `src/workspace/detail/stage_record.cpp` (writer ~480-560, reader ~590-660), `include/slideio/processor/storage/types.hpp` (`enum class ImportKind : int32_t { GeoJson, LabelMask };` next to `ImportPolicy`)
- Modify: `src/workspace/stage_registry.cpp` (`declare` validation)
- Test: `tests/workspace/test_stage_definition.cpp`, `tests/workspace/test_stage_registry.cpp`

**Interfaces:**
- Produces on `StageDefinition`: `importsFile(ImportKind kind, const char* path)`, `importPolicy(ImportPolicy)` (default Strict), `labelValue(int64_t value, const char* label)` (repeatable; the same value twice keeps the last), `bool hasImport() const noexcept`, `ImportKind importKind() const` (throws when none), `const char* importPath() const`, `ImportPolicy importPolicyValue() const noexcept`, `int32_t labelValueCount() const noexcept`, `int64_t labelValueAt(int32_t) const`, `const char* labelNameAt(int32_t) const`.
- Produces: record member `"import":{"kind":"GeoJson"|"LabelMask","path":"...","policy":"Strict"|"Permissive","labelValues":{"<value>":"<label>",...}}` written with `"stageRecordVersion":2` and `"pipeline":null`; a record without import stays version 1 byte-for-byte as today. The reader accepts 1 and 2; "stageRecordVersion is not 1 or 2".
- Produces: `StageRegistry::declare` refuses (InvalidArgumentError naming the stage) an import stage with a pipeline, with no written layer or more than one, with reads, raster bindings or a restriction, with an empty path, or a `labelValue` on a GeoJson import. The path is part of the canonical text.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(StageDefinition, ImportAccessorsAndDefaults)
TEST(StageDefinition, ImportIsExclusiveWithPipelineAtDeclare)          // in test_stage_registry.cpp
TEST(StageRegistry, ImportRecordRoundTripsAtVersionTwo)                // exact JSON of the record; a non-import record is still version 1
TEST(StageRegistry, RedeclaringWithAnotherPathIsAChangedStage)         // goes stale / is unequal
TEST(StageRegistry, ImportDeclareRefusals)                             // the six refusals
```

- [ ] **Step 2: Run to verify they fail**
- [ ] **Step 3: Implement**
- [ ] **Step 4: Run** `./run-tests.sh -R 'StageDefinition|StageRegistry|StalenessGraph'`; expected pass.
- [ ] **Step 5: Commit** — `git commit -m "feat(workspace): an import stage: StageDefinition::importsFile and stage record version 2"`

### Task 8: The runner imports GeoJSON

**Files:**
- Modify: `src/workspace/stage_runner.cpp` (`run()` dispatch after the gate; a `runImport()`), `include/slideio/processor/workspace/stage_runner.hpp` (counters `objectsImported()`, `labelsRegistered()`, `featuresSkipped()`)
- Modify: the counters JSON of plan 1 (Task 2 of that plan) gains the three keys, written for every stage (0 for tile stages)
- Test: `tests/workspace/test_import_stage.cpp` (new; `tests/workspace/CMakeLists.txt`), a GeoJSON fixture written by the test (QuPath-shaped, as `tests/storage/test_geojson_import.cpp` writes its)

**Interfaces:**
- Consumes: Task 7; `GeoJsonImporter(store, layer, stage).import(path, observer, token)` (`storage/geojson_import.hpp:184`).
- Produces: for `ImportKind::GeoJson`, after the gate and the re-run preparation: Running, discard prior objects, the vocabulary's import policy set from the definition for the call (restore after), import with the runner's progress observer and token, record provenance as the importer's `ImportResult` carries it, counters, Complete. `CancelledError` → Cancelled, nothing written (the importer commits in batches: the discard on the failure path removes what landed). Errors name the stage and the path.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(ImportStage, GeoJsonLandsInTheLayerAsAStage)          // objects queryable, status Complete, counters JSON has objectsImported
TEST(ImportStage, RerunReplacesTheObjects)
TEST(ImportStage, StrictUnknownLabelFailsTheStageNamingIt)
TEST(ImportStage, CancelLeavesNothingAndCancelled)
TEST(ImportStage, ADependentTileStageMayReadTheImportedLayer)   // readsLayerAsRaster of the imported layer in a second stage
```

- [ ] **Step 2: Run to verify they fail**
- [ ] **Step 3: Implement**
- [ ] **Step 4: Run** `./run-tests.sh -R 'ImportStage|StageRunner'`; expected pass.
- [ ] **Step 5: Commit** — `git commit -m "feat(workspace): a GeoJSON import runs as a stage"`

### Task 9: The runner imports a label mask

**Files:**
- Modify: `src/workspace/stage_runner.cpp` (`runImport()` LabelMask branch)
- Test: `tests/workspace/test_import_stage.cpp`; a mask written with `writeTestSlide`-style helpers (single Int32 or UInt16 plane TIFF SlideIO opens)

**Interfaces:**
- Consumes: Tasks 2, 5, 6, 7; `slideio::openSlide` as `workspace.cpp:55` wraps it; `PipelineSpec::analysisLevel(int32_t)`.
- Produces: open the file (scene 0); refuse (StageError naming the stage, the file's width and height and the slide's level sizes) more than one channel, a non-integral type, or a size matching no level of the workspace's scene (exact equality against each level's size); choose that level; build `PipelineSpec` with `analysisLevel(level)` and operations `pixel.from_auxiliary{auxiliaryName:"mask", plane:0, outputType:<mask type>}` then `segment.contours{valueMode:"Distinct", valueMeasurement:"maskValue", targetLayer:<written layer name>, measurements:"Area,Perimeter,Centroid,BoundingBox"}`; a `Pipeline` as `prepare()` builds one, with `auxiliaryRaster("mask", makeSceneRasterSource(maskScene, 0).get())`; run it into the stage's object writer as the tile path does; then for each `labelValue` pair, assert the label on every object of the layer with `maskValue == value` (an `ObjectQuery` with `measurementAtLeast` and `measurementAtMost` both at the value, `StageVisibility::IncludeInFlight`), through the stage's `AnnotationWriter`, resolving the label through the vocabulary under the definition's policy; counters: `objectsImported` = objects emitted, `labelsRegistered`, `featuresSkipped` = the pipeline's truncated count (0 by construction, recorded anyway).

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(ImportStage, LabelMaskRegionsBecomeObjectsWithMaskValue)
TEST(ImportStage, RegionSpanningThreeTilesIsOneObject)        // tile size 32, region 100 wide; same polygon at tile size 256
TEST(ImportStage, LabelValuesBecomeLabelsAndUnmappedStayUnlabelled)
TEST(ImportStage, MaskOfNoLevelSizeIsRefusedNamingTheLevels)
TEST(ImportStage, MaskAtLevelOneRunsAtLevelOne)               // objects in level-0 coordinates scaled by 2
TEST(ImportStage, LabelMaskRunDecodesNoSlidePixels)           // the aux probe / a counting scene shows zero slide reads
```

- [ ] **Step 2: Run to verify they fail**
- [ ] **Step 3: Implement**
- [ ] **Step 4: Run** `./run-tests.sh -R 'ImportStage|workspace\.'`; expected pass.
- [ ] **Step 5: Commit** — `git commit -m "feat(workspace): a label-mask import runs as a stage over the tiled contour tracer"`

### Task 10: Import stages in pipeline files and `SlideRun::importPath`

**Files:**
- Modify: `src/run/pipeline_file.cpp` (`addStage` ~243: versions 1 and 2), `include/slideio/processor/run/pipeline_file.hpp` (doc)
- Modify: `include/slideio/processor/run/slide_run.hpp`, `src/run/slide_run.cpp` (`importPath`; applied where stages are declared, ~209), `include/slideio/processor/run/slide_run_result.hpp`, `src/run/slide_run_result.cpp` (`stageObjectsImported(int32_t)`)
- Test: `tests/run/test_pipeline_file.cpp`, `tests/run/test_slide_run.cpp`

**Interfaces:**
- Produces: `SlideRun& importPath(const char* stage, const char* path);` — stored; at declaration the matching import stage's definition gets the override before `declare`; an override naming a stage the file lacks or a non-import stage is a `StageError` naming the stage at `run()` before anything is declared. A missing file at run time is the runner's error (Task 8/9), leaving the stage Failed with that outcome.
- Produces: `PipelineFile` round-trips an import stage record (version 2) and keeps unknown keys as today.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(PipelineFile, RoundTripsAnImportStageRecord)
TEST(PipelineFile, RefusesRecordVersionThree)
TEST(SlideRun, ImportStageRunsFromAFile)
TEST(SlideRun, ImportPathOverridesTheFilesPath)                // two workspaces, one file, two masks
TEST(SlideRun, ImportPathForANonImportStageIsRefusedBeforeDeclaring)
TEST(SlideRun, MissingOverriddenFileFailsTheStage)             // StageError names stage and path; status Failed; outcome has the path
```

- [ ] **Step 2: Run to verify they fail**
- [ ] **Step 3: Implement**
- [ ] **Step 4: Run** `./run-tests.sh -R 'run\.'`; expected pass.
- [ ] **Step 5: Commit** — `git commit -m "feat(run): pipeline files carry import stages; SlideRun::importPath overrides a path per run"`

### Task 11: `measure.intensity`

**Files:**
- Create: `src/algorithm/measure/measure_intensity.cpp` (+ `src/algorithm/CMakeLists.txt`, `builtin_operations.hpp` `makeMeasureIntensityFactory`, `registry.cpp` — a `registerMeasureOperations()` if none exists)
- Create: `include/slideio/processor/algorithm/measure/measure_intensity.hpp` (typed `MeasureIntensityParameters` mirroring the segment operations' parameter classes, and `makeMeasureIntensity(const MeasureIntensityParameters&)`)
- Test: `tests/algorithm/test_measure_intensity.cpp`, `tests/workspace/test_measure_stage.cpp` (the stage: `readsLayerAsRaster("objects", L, LayerRasterContent::ObjectAnchor)` + `annotatesLayer(L)`)

**Interfaces:**
- Consumes: `OperationContext::auxiliary(name)`, `auxiliaryLayer(name)`, `annotationSink()`, `countTruncatedObjects()`, `haloRectAtLevel()`, `tileRectAtLevel()`, the level rect the label-image operation reads (`label_image.cpp:149`); `ObjectId::fromAnchor(LayerId, Point64)`; `ObjectId::anchorPacked()`'s inverse (`ids.hpp:321-324`).
- Produces: operation `measure.intensity`: `objects` (layerBinding, required), `measurements` (measurementSelection, default `IntensityMean,IntensityStdDev,IntensityMin,IntensityMax`; `PlaneMean` allowed; any geometric kind refused at creation naming it), `maximumObjectSizePx` (integer, default 256, minimum 1), `prefix` (text, default `""`). `arity()` Joint; `supportedTypes()` all numeric; `halo()` = `maximumObjectSizePx` each side; `outputType(t)` = t and `apply` copies input to output (pass-through); `producesObjects()` false; `provenanceBinding()` null. One tile: the bound plane is the anchor plane (`-1` = none); for each distinct anchor value in the halo rect whose unpacked anchor lies in the tile rect: if any of its pixels lies on a halo side strictly inside the level, count it truncated and skip; else accumulate per plane count, sum, sum of squares, min, max over its pixels (NaN skipped; a plane with no sample yields nothing) and assert `<prefix.>intensity.<p>.mean|stddev|min|max` (`MeasurementUnit::Intensity`) and `<prefix.>plane.<p>.mean` for `PlaneMean`, on `ObjectId::fromAnchor(auxiliaryLayer("objects"), anchor)`. First-tile refusals: binding unbound, bound without a layer, plane type not the anchor plane's type. Working set: one map of in-tile anchors to accumulators, declared per halo pixel as `expand_cells` declares its.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(MeasureIntensity, MatchesAPerObjectDoubleReference)        // runWithRasters-style run with an ObjectAnchor raster of stored discs; sink records assertions
TEST(MeasureIntensity, InvariantAtTwoTileSizes)
TEST(MeasureIntensity, ObjectLargerThanTheHaloIsSkippedAndCounted)
TEST(MeasureIntensity, PrefixAndPlaneMeanNames)
TEST(MeasureIntensity, OverlappingObjectsSplitPixelsBySmallestId)
TEST(MeasureIntensity, GeometricKindsAreRefusedAtCreation)
TEST(MeasureIntensity, BindingRefusalsOnTheFirstTile)
TEST(MeasureIntensity, WorkingSetIsDeclared)
TEST(MeasureStage, ImportedObjectsMeasuredInADeconvolvedPlane)  // workspace: label-mask import stage, then [stain_deconvolution, measure.intensity]; asserted measurements readable via AnnotationStore
```

- [ ] **Step 2: Run to verify they fail**
- [ ] **Step 3: Implement**; reference "Analytic: per-object double sums over the pixels the anchor raster assigns"; complexity "O(n) in the halo pixels plus O(k) in the objects owned".
- [ ] **Step 4: Run** `./run-tests.sh -R 'MeasureIntensity|MeasureStage|DeclarationsOracle|Registry'`; expected pass.
- [ ] **Step 5: Commit** — `git commit -m "feat(algorithm): measure.intensity measures another layer's objects over the plane chain"`

### Task 12: Whole-suite verification, documentation, traceability

- [ ] **Step 1: Full suite** — `./build.sh --warnings-as-errors && ./run-tests.sh`; expected all pass.
- [ ] **Step 2: No-seam and data-only builds** — as plan 1 Task 10.
- [ ] **Step 3: Documentation** — `docs/requirements.md`: UR-PIX-10/11/12 under §7, UR-SEG-13/14 under §8, UR-RES-20/21 under §9 (and the §15 line that label-mask import is how external inference enters), UR-STG-13 under §10; regenerate `docs/traceability.md`; README catalog sentence (line ~118) lists the four new operations and the two contours parameters; `docs/roadmap-mcp.md` marks 0.4, 0.5, 0.6 done; the stage-record SDS chapter (under `docs/superpowers/specs/sds/`) documents version 2's `import` member.
- [ ] **Step 4: Commit** — `git commit -m "docs: requirements, traceability and README for pixel arithmetic, import stages and measure.intensity"`
