# Phase 0, plan 1: store v3, operation descriptions and the workspace summary — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A cancelled stage is recorded as Cancelled with an outcome and its counters; every operation describes its parameters as JSON Schema from explicit declarations checked against its parser; one call describes a workspace as JSON.

**Architecture:** Store format v3 adds two text columns to `stages` (`outcome`, `counters`) and a `Cancelled` status; the runner writes them with the final status. `ParameterDescriptor` is a new pimpl value class in the pipeline module; `OperationFactory` gains `description()`, `parameterCount()`, `parameterAt()`; `BuiltinFactory` takes the declarations; `OperationCatalog::describe()`/`describeAll()` emit JSON. A recording seam in `detail::BagReader` is the test oracle that every key a parser reads is declared with the same default. `describeWorkspace()` in the run module composes the registries into one JSON object.

**Tech Stack:** C++17, CMake, gtest, rapidjson, SQLite; `./build.sh --warnings-as-errors` then `./run-tests.sh -R '<regex>'` (never two test runs at once). Branch `feat/phase0-descriptions` from `main`.

**Spec:** `docs/superpowers/specs/2026-12-26-phase0-mcp-foundations-design.md`, sections 3, 6.1, 6.2, 6.3, 8, 9, 12 (the calls on counters, measurement names and the visibility-aware count).

## Global Constraints

- No STL in `include/` (the `public_headers_abi` test); public classes are pimpl, `SLIDEIO_PROCESSOR_DATA_EXPORTS` in the data library, `SLIDEIO_PROCESSOR_ENGINE_EXPORTS` in the engine. `const char*` in, owned strings out, `int32_t` counts and indices.
- JSON out follows `OperationParameters::toJson(char* buffer, int32_t capacity)`: returns the length needed, fills when it fits (read its doc before writing a sibling).
- Every source file starts with a `// Requirements: ...` line. New ids: UR-EXE-10 (cancel outcome and counters), UR-ALG-9 (operation descriptions), UR-API-8 (workspace description). Add them to `docs/requirements.md` in Task 11.
- Warnings are errors on MSVC, GCC and Clang. Test seams only under `SLIDEIO_PROCESSOR_TEST_SEAMS`; exported seam symbols contain `Testing`.
- Store format: additive, versioned, migrated, golden-tested like v2 (`tests/storage/test_store_format_v2.cpp`).
- Stage records: unchanged in this plan.
- Commit after every task; never push or merge without the user's say.
- Two spec details are realised differently, on the grounding of the code: `SlideRun::run()` throws `CancelledError` naming the stage on cancellation, so `SlideRunResult` gains nothing (spec 6.3's "reports which stage was cancelled" is the store's status plus the error); and the layer count in the summary uses `ObjectStore::count(ObjectQuery)` with a layer filter, which already applies the completed-only visibility, so no new store method is needed (spec §12).

## Review Focus

1. A v2 store opened read-only by this library is not migrated and has no `outcome` or `counters` column: `StageStateReader::outcome()` and `counters()` must answer empty, not fail (Task 1 `OutcomeAndCountersReadEmptyOnAnUnmigratedStore`, following `stale_since_ms`'s read-only rule in `stage_state_reader.cpp:131`).
2. Cancellation that arrives after the pipeline finished but before the status is written: the stage must end Cancelled, not Complete with counters (Task 2 `CancellationAfterThePipelineStillRecordsCancelled`).
3. A parser that reads a key only under one enum value (`markers` of `segment.watershed`): the oracle must exercise every enum value or it misses undeclared keys (Task 5 `OracleUnionsKeysOverEnumValues`).
4. `describeAll()` with a Python or third-party factory that declares nothing: an empty `properties` object and `additionalProperties: false`, never a crash or a half-written array (Task 4 `DescribeOfAFactoryWithoutDeclarations`).
5. `describeWorkspace()` on a workspace whose slide file is gone (the scene cannot open): the summary still describes the store and names the slide path with `"sceneOpen": false` (Task 9 `DescribesAStoreWhoseSlideIsMissing`).

---

### Task 1: Store format v3: `Cancelled`, `outcome`, `counters`

**Files:**
- Modify: `include/slideio/processor/storage/types.hpp` (`StageStatus`), `include/slideio/processor/storage/stage_state_writer.hpp`, `include/slideio/processor/storage/stage_state_reader.hpp`, `include/slideio/processor/storage/store_format.hpp` (doc)
- Modify: `src/storage/detail/schema.cpp` (DDL text after `stale_since_ms`, migration constants), `src/storage/detail/store_impl.hpp/.cpp` (`migrateFromVersion2`, version 3), `src/storage/store_format.cpp` (returns 3), `src/storage/stage_state_writer.cpp`, `src/storage/stage_state_reader.cpp`
- Create: `tests/storage/test_store_format_v3.cpp`; the golden v2 fixture under `tests/storage/data/` generated as `test_store_format_v2.cpp`'s `DISABLED_GenerateFixtures` does, **before** the version bump (step 1)
- Modify: `tests/storage/test_stage_state.cpp`, `tests/storage/store_format_golden.hpp/.cpp` (a `GoldenContent::V2` expectation, every outcome and counters empty), `tests/storage/CMakeLists.txt`
- Test: the two files above

**Interfaces:**
- Produces: `enum class StageStatus : int32_t { Pending, Running, Complete, Failed, Cancelled }` (appended; the stored integer is the enumerator value).
- Produces: `void StageStateWriter::setStatus(StageId stage, StageStatus status, const char* outcome);` (the two-argument overload stays and stores an empty outcome) and `void StageStateWriter::setCounters(StageId stage, const char* countersJson);` (null or empty clears). Both journal `StageStateChanged` as `setStatus` does today.
- Produces: `const char* StageStateReader::outcome(StageId stage) const;` and `const char* StageStateReader::counters(StageId stage) const;` — owned, valid until the next call on the reader, empty on a read-only v2 store.
- Produces: `storeFormatVersion()` returns 3; `kAddOutcomeColumn = "ALTER TABLE stages ADD COLUMN outcome TEXT NOT NULL DEFAULT ''"`, `kAddCountersColumn = "ALTER TABLE stages ADD COLUMN counters TEXT NOT NULL DEFAULT ''"`; `StoreImpl::migrateFromVersion2()` runs both in one transaction and sets the version, modelled on `migrateFromVersion1` (`store_impl.cpp:203`). A v1 store migrates through v2 to v3 in one open.

- [ ] **Step 1: Generate the v2 golden fixture with the current code**

Run `test_store_format_v2.cpp`'s `DISABLED_GenerateFixtures` the way its comment says (`./run-tests.sh -R 'StoreFormatV2.DISABLED_GenerateFixtures'` with gtest's `--gtest_also_run_disabled_tests`, or whatever the file documents), producing a v2 golden store under `tests/storage/data/` named like the v1 one with `v2`. Commit it alone: `git add tests/storage/data && git commit -m "test(storage): golden v2 store for the v3 migration"`.

- [ ] **Step 2: Write the failing tests**

In `tests/storage/test_store_format_v3.cpp`, copying the structure of `test_store_format_v2.cpp` (snapshot file names with `v3`):

```cpp
TEST(StoreFormatV3, SchemaMatchesTheFrozenSnapshot)            // fresh store, version 3, DDL has outcome and counters
TEST(StoreFormatV3, MigratedV2SchemaMatchesTheV3Snapshot)       // copy of the v2 golden, open ReadWrite -> 3, GoldenContent::V2
TEST(StoreFormatV3, MigratedV1StoreReachesVersionThree)         // copy of the v1 golden, open ReadWrite -> 3
TEST(StoreFormatV3, FailedMigrationLeavesVersionTwo)            // a pre-added 'outcome' column makes it fail; version stays 2, IoError, lock released
TEST(StoreFormatV3, ReadOnlyV2HandleOutlivesAMigration)
TEST(StoreFormatV3, GoldenStoreStillOpens)
TEST(StoreFormatV3, DISABLED_GenerateFixtures)
```

In `tests/storage/test_stage_state.cpp`:

```cpp
TEST_F(StageState, StatusWithOutcomeAndCountersRoundTrip) {
    // setStatus(s, Cancelled, "cancelled"); setCounters(s, "{\"objectsWritten\":3}")
    // EXPECT_EQ(reader.status(s), StageStatus::Cancelled); EXPECT_STREQ(reader.outcome(s), "cancelled");
    // EXPECT_STREQ(reader.counters(s), "{\"objectsWritten\":3}"); two-arg setStatus(s, Complete) -> outcome ""
}
TEST_F(StageState, OutcomeAndCountersReadEmptyOnAnUnmigratedStore) {
    // open the v2 golden ReadOnly: outcome(s) and counters(s) are "" for every stage, no throw
}
```

- [ ] **Step 3: Run them to verify they fail**

Run: `./build.sh --warnings-as-errors && ./run-tests.sh -R 'StoreFormatV3|StageState'`
Expected: compile failure on `Cancelled` / `outcome`.

- [ ] **Step 4: Implement**

`types.hpp`: the enumerator, documented as "stopped by cancellation; blocks dependents and reruns like Failed". `schema.cpp`: the two columns appended to the DDL text in the form the ALTERs leave (see the `stale_since_ms` comment at line 41) and the two constants. `store_impl`: `migrateFromVersion2()`; the open path runs v1→2 then 2→3. `stage_state_writer.cpp`: the three-argument `setStatus` writes `status` and `outcome` in one UPDATE; `setCounters` one UPDATE. `stage_state_reader.cpp`: the two getters, with the read-only-unmigrated rule (`formatVersion() < 3` → ""). Golden: `GoldenContent::V2`. Every message names the stage id, never a path.

- [ ] **Step 5: Run the tests to verify they pass**

Run: `./build.sh --warnings-as-errors && ./run-tests.sh -R 'storage\.'`
Expected: all storage tests pass, v1 and v2 format tests included.

- [ ] **Step 6: Commit**

```bash
git add include/slideio/processor/storage src/storage tests/storage
git commit -m "feat(storage): store format v3 with a Cancelled status, a stage outcome and stored counters"
```

### Task 2: The runner and the registry record the outcome

**Files:**
- Modify: `src/workspace/stage_runner.cpp` (`recordFailure` ~322, the success path ~510-523, `rethrowForStage` ~400), `include/slideio/processor/workspace/stage_runner.hpp` (doc of `run()`)
- Modify: `src/workspace/stage_registry.cpp` and `src/workspace/detail/staleness_edges.cpp` or wherever `StageStatus::Failed` is consulted (grep `StageStatus::Failed` under `src/workspace` and `src/run`): `Cancelled` joins every such branch
- Test: `tests/workspace/test_stage_runner.cpp` (beside `CancellationFailsStageAndRethrowsCancelled`, line 1072, which changes its expectation to Cancelled), `tests/run/test_slide_run.cpp` (beside `CancelledRunLeavesNoPartialFiles`, 387)

**Interfaces:**
- Consumes: Task 1's `setStatus(stage, status, outcome)`, `setCounters`.
- Produces: counters JSON written on Complete, one object with exactly these keys in this order: `objectsWritten, edgesAsserted, derivedEdges, truncatedObjects, droppedPixels, removedObjects, keptWholeObjects, oversizeObjects` (the `StageRunner` accessor names, integer values). On Failed or Cancelled the counters column is `{}`.
- Produces: outcome text `cancelled` on `CancelledError`; otherwise the error's message (`ErrorContext::cause` text when the error wraps one, else `what()`), truncated to 4096 bytes.
- Produces: `StageRegistry::isRunnable()`, `runBlocker()` and the dependency gate treat Cancelled exactly as Failed.

- [ ] **Step 1: Write the failing tests**

In `tests/workspace/test_stage_runner.cpp`:

```cpp
TEST(StageRunner, CancellationRecordsCancelledWithOutcome) {
    // the fixture of CancellationFailsStageAndRethrowsCancelled; after the throw:
    // status == Cancelled, reader.outcome(stage) == "cancelled", counters == "{}"
}
TEST(StageRunner, FailureRecordsTheErrorTextAsOutcome) {
    // the fixture of TileFaultFailsStageAndLeavesPriorStateIntact; outcome contains the fault's message
}
TEST(StageRunner, CompletionStoresTheCounters) {
    // a run that emits N objects; counters JSON parses, "objectsWritten" == N and all eight keys present in order
}
TEST(StageRunner, CancellationAfterThePipelineStillRecordsCancelled) {
    // cancel from a ProgressObserver on the last progress report (fraction 1.0) before the flushes;
    // if the token is not consulted after the pipeline, cancel inside the sink's flush via a wrapping sink; status Cancelled
}
TEST(StageRunner, ADependentOfACancelledStageIsBlocked) {
    // runBlocker names the cancelled dependency as it names a failed one
}
```

In `tests/run/test_slide_run.cpp`: `TEST(SlideRun, CancelledRunLeavesTheStageCancelled)` — after `CancelledError`, the running stage's status is Cancelled and later stages Pending.

- [ ] **Step 2: Run them to verify they fail**

Run: `./build.sh --warnings-as-errors && ./run-tests.sh -R 'StageRunner\.(Cancellation|Failure|Completion|ADependent)|SlideRun\.Cancelled'`
Expected: FAIL on status Failed where Cancelled is expected; missing outcome.

- [ ] **Step 3: Implement**

`recordFailure(store, rasterWriter, StageStatus status, const std::string& outcome)`: the catch in `run()` decides the status by catching `CancelledError` first; counters `{}`. Success path: build the counters JSON with rapidjson's `Writer` (the workspace library already links rapidjson for `stage_record.cpp`), `setCounters` then `setStatus(stage, Complete)`. The spec's review focus 2: check `cancel.throwIfCancelled()` once more after `pipeline.runInto` and before the flushes, so a late cancel is Cancelled. Grep every `StageStatus::Failed` comparison and extend it.

- [ ] **Step 4: Run the tests to verify they pass**

Run: `./build.sh --warnings-as-errors && ./run-tests.sh -R 'workspace\.|run\.'`
Expected: pass.

- [ ] **Step 5: Commit**

```bash
git add src/workspace include/slideio/processor/workspace tests/workspace tests/run
git commit -m "feat(workspace): a cancelled stage is Cancelled with its outcome; completed stages store their counters"
```

### Task 3: `ParameterDescriptor`

**Files:**
- Create: `include/slideio/processor/pipeline/parameter_descriptor.hpp`, `src/pipeline/parameter_descriptor.cpp`
- Modify: `include/slideio/processor/pipeline/pipeline_all.hpp` (include it), `src/pipeline/CMakeLists.txt`, `tests/pipeline/CMakeLists.txt`
- Test: `tests/pipeline/test_parameter_descriptor.cpp`

**Interfaces:**
- Produces (all `SLIDEIO_PROCESSOR_ENGINE_EXPORTS`, pimpl, copyable, movable):

```cpp
enum class ParameterType : int32_t { Int, Double, Bool, String, Enum, DoubleArray,
                                     MeasurementSelection, LayerBinding, RasterBinding };
class ParameterDescriptor {
public:
    static ParameterDescriptor integer(const char* name);
    static ParameterDescriptor real(const char* name);
    static ParameterDescriptor boolean(const char* name);
    static ParameterDescriptor text(const char* name);
    static ParameterDescriptor enumeration(const char* name, const char* const* spellings, int32_t count);
    static ParameterDescriptor realArray(const char* name);
    static ParameterDescriptor measurementSelection(const char* name);
    static ParameterDescriptor layerBinding(const char* name);
    static ParameterDescriptor rasterBinding(const char* name);
    ParameterDescriptor& description(const char* text);
    ParameterDescriptor& unit(const char* unit);
    ParameterDescriptor& required();
    ParameterDescriptor& defaultInt(int64_t v);  ParameterDescriptor& defaultReal(double v);
    ParameterDescriptor& defaultBool(bool v);    ParameterDescriptor& defaultText(const char* v);
    ParameterDescriptor& defaultRealArray(const double* values, int32_t count);
    ParameterDescriptor& minimum(double v, bool exclusive = false);
    ParameterDescriptor& maximum(double v, bool exclusive = false);
    // getters exactly as spec 6.1 lists them, plus:
    int32_t toJson(char* buffer, int32_t capacity) const;
};
```

- Produces: `toJson` writes the JSON Schema property: `"type"` is `integer`/`number`/`boolean`/`string`/`array` (DoubleArray: `{"type":"array","items":{"type":"number"}}`); Enum adds `"enum":[...]`; MeasurementSelection, LayerBinding and RasterBinding are strings with `"x-kind":"measurementSelection"|"layerBinding"|"rasterBinding"`; `"default"`, `"minimum"`/`"exclusiveMinimum"`, `"maximum"`/`"exclusiveMaximum"`, `"description"`, `"x-unit"` when set. `defaultJson()` is the `"default"` value's text (`1.5`, `true`, `"Otsu"`, `[1,2]`).
- Produces: builder refusals (`InvalidArgumentError` naming the parameter): a default outside the range, an enum default not among the spellings, a default of the wrong type, `required()` together with a default, a null or empty name, a null spelling.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(ParameterDescriptor, RealWithRangeDefaultAndUnitToJson)   // integer("kernelSize")... exact JSON string compared
TEST(ParameterDescriptor, EnumToJsonListsSpellingsAndDefault)
TEST(ParameterDescriptor, BindingKindsAreStringsWithXKind)
TEST(ParameterDescriptor, RequiredHasNoDefaultAndDefaultJsonIsEmpty)
TEST(ParameterDescriptor, BuilderRefusalsNameTheParameter)      // the six refusals above
TEST(ParameterDescriptor, CopyMoveAndFillCallerBufferConvention) // toJson returns length needed; undersized buffer untouched
```

- [ ] **Step 2: Run them to verify they fail**

Run: `./build.sh --warnings-as-errors && ./run-tests.sh -R 'ParameterDescriptor'`
Expected: compile failure, header missing.

- [ ] **Step 3: Implement the class in the two files; rapidjson `Writer` for `toJson`, numbers written with `Writer::Double` (shortest round-trip, as `OperationParameters::toJson` does — match its number formatting so defaults compare equal in Task 5)**

- [ ] **Step 4: Run the tests to verify they pass, and the `public_headers_abi` / header-check tests**

Run: `./build.sh --warnings-as-errors && ./run-tests.sh -R 'pipeline\.'`
Expected: pass.

- [ ] **Step 5: Commit**

```bash
git add include/slideio/processor/pipeline/parameter_descriptor.hpp src/pipeline tests/pipeline
git commit -m "feat(pipeline): ParameterDescriptor, the declaration of one operation parameter with its JSON Schema form"
```

### Task 4: Factories declare, the catalog describes

**Files:**
- Modify: `include/slideio/processor/pipeline/operation_catalog.hpp` (`OperationFactory`, `OperationCatalog`), `src/pipeline/operation_catalog.cpp`
- Modify: `src/algorithm/detail/builtin_factory.hpp/.cpp`
- Test: `tests/pipeline/test_operation_catalog.cpp`

**Interfaces:**
- Consumes: Task 3.
- Produces on `OperationFactory`: `virtual const char* description() const;` (default `""`), `virtual int32_t parameterCount() const;` (default 0), `virtual const ParameterDescriptor& parameterAt(int32_t index) const;` (default throws `InvalidArgumentError` "OperationFactory::parameterAt: index out of range").
- Produces on `OperationCatalog`: `int32_t describe(const char* name, char* buffer, int32_t capacity) const;` and `int32_t describeAll(char* buffer, int32_t capacity) const;` plus pass-throughs `const char* description(const char* name) const`, `int32_t parameterCount(const char* name) const`, `const ParameterDescriptor& parameterAt(const char* name, int32_t index) const`. `describe` writes the object of spec 6.1 with members in this order: `name, description, arity, supportedTypes, requiresUniformTypes, halo, producesObjects, isDeterministic, origin, correctnessReference, complexityNote, outputPlaneCount, figuresFor, parameters`. `arity` is `PerChannel`|`Joint`; `supportedTypes` the `dataTypeName()` spellings; `halo` `{"x":..,"y":..}`; `outputPlaneCount` is the string `perInputPlane` when `outputPlaneCount(1)==1 && outputPlaneCount(3)==3`, else the integer `outputPlaneCount(1)`; `figuresFor` is `defaults`; `parameters` is `{"$schema":"https://json-schema.org/draft/2020-12/schema","type":"object","properties":{...},"required":[...],"additionalProperties":false}` with properties in `parameterAt` order and `required` listing the `isRequired()` names. `describeAll` is the array in `nameAt` order.
- Produces on `BuiltinFactory`: `struct BuiltinDescription { const char* description; std::vector<ParameterDescriptor> parameters; };` and two new constructors with `BuiltinDescription` as the first argument (one per existing constructor). The existing constructors stay until Task 8 removes them.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(OperationCatalog, DescribeWritesTheDocumentedShape)        // a test factory with two parameters; exact JSON compare
TEST(OperationCatalog, DescribeOfAFactoryWithoutDeclarations)   // "parameters":{"...","properties":{},"required":[],...}
TEST(OperationCatalog, DescribeAllIsAnArrayInNameOrder)         // parses with rapidjson; names ascend bytewise
TEST(OperationCatalog, DescribeUnknownNameIsNamed)
TEST(OperationCatalog, PerInputPlaneVersusFixedOutputPlaneCount)
TEST(OperationCatalog, EveryDescribedParametersMemberIsAWellFormedSchema)  // for every registered name: $schema, type object, properties object, required array of declared names, additionalProperties false
```

- [ ] **Step 2: Run them to verify they fail**

Run: `./build.sh --warnings-as-errors && ./run-tests.sh -R 'OperationCatalog'`
Expected: compile failure on `describe`.

- [ ] **Step 3: Implement; `describe` holds the catalog's shared lock while reading the factory, as the other queries do**

- [ ] **Step 4: Run the tests to verify they pass**

Run: `./build.sh --warnings-as-errors && ./run-tests.sh -R 'pipeline\.|algorithm\.Registry'`
Expected: pass.

- [ ] **Step 5: Commit**

```bash
git add include/slideio/processor/pipeline/operation_catalog.hpp src/pipeline/operation_catalog.cpp src/algorithm/detail/builtin_factory.* tests/pipeline
git commit -m "feat(pipeline): factories declare their parameters and the catalog describes an operation as JSON Schema"
```

### Task 5: The recording seam and the oracle test

**Files:**
- Modify: `src/algorithm/detail/bag.hpp/.cpp` (under `SLIDEIO_PROCESSOR_TEST_SEAMS`)
- Create: `src/algorithm/detail/bag_recorder_testing.hpp` (the seam's declaration, exported under the seam macro)
- Create: `tests/algorithm/test_declarations_oracle.cpp`; `tests/algorithm/CMakeLists.txt`
- Test: that file

**Interfaces:**
- Consumes: Task 4.
- Produces (seam): `struct BagRead { std::string key; std::string fallbackJson; };` and `SLIDEIO_PROCESSOR_ENGINE_EXPORTS void setBagRecorderForTesting(std::vector<BagRead>* sink) noexcept;` — while a sink is set, every `BagReader` getter appends the key and the fallback as JSON text (`getString(k, nullptr)` records fallback `null`; `getEnum` records the fallback spelling as a JSON string; `getDoubleArray` records `null`). `contains()` records nothing. Thread-confined: the oracle runs single-threaded.
- Produces: the oracle, one `TEST(DeclarationsOracle, EveryBuiltinDeclaresWhatItReads)` plus `TEST(DeclarationsOracle, RequiredKeysAreRefusedWhenAbsent)` and `TEST(DeclarationsOracle, OracleUnionsKeysOverEnumValues)`. For each registered built-in: build the "all defaults" bag from the declarations (required keys given a placeholder: `"x"` for bindings and text, the first spelling for enums); create with recording on; then, for each Enum parameter, once per spelling; union the recorded keys. Assert the union equals the declared names (`targetLayer` included where declared); for each declared non-required parameter, the recorded fallback equals `defaultJson()` (compared as parsed JSON); for each declared required parameter, creating without it throws `InvalidArgumentError` whose message contains the key. Every built-in has a non-empty `description()`.

- [ ] **Step 1: Write the oracle test as above**

- [ ] **Step 2: Run it to verify it fails**

Run: `./build.sh --warnings-as-errors && ./run-tests.sh -R 'DeclarationsOracle'`
Expected: FAIL listing every built-in with declared 0 but read N keys (and the seam unresolved before step 3).

- [ ] **Step 3: Implement the seam, and make the oracle's failure message list, per operation, the keys read but undeclared and declared but unread, so Tasks 6 to 8 work from it**

- [ ] **Step 4: Run the oracle: still failing, now with the list; run the no-seam check**

Run: `./run-tests.sh -R 'DeclarationsOracle'`; then `./build.sh --no-test-seams && scripts/check-no-test-seams.sh build-noseams`
Expected: the oracle fails with the list; the seam check prints `no test seams exported`.

- [ ] **Step 5: Commit**

```bash
git add src/algorithm/detail tests/algorithm
git commit -m "test(algorithm): a recording seam on BagReader and the oracle that every built-in declares what it reads"
```

### Task 6: Declarations: thresholds, conversions, colour (9 operations)

**Files:**
- Create: `src/algorithm/detail/common_parameters.hpp/.cpp` — `ParameterDescriptor targetLayerParameter();` (layerBinding, required, description "The layer the objects are written to"), `ParameterDescriptor measurementsParameter(const char* defaultSelection);` (measurementSelection, default the given text), `ParameterDescriptor histogramRangeParameters()` is three descriptors: a function `void appendHistogramRange(std::vector<ParameterDescriptor>&)` for `histogramMinimum`, `histogramMaximum`, `binCount` (read their rule in `histogram_threshold.hpp:22-40`)
- Modify: `threshold_fixed.cpp`, `threshold_otsu.cpp`, `threshold_percentile.cpp`, `threshold_multi_otsu.cpp`, `threshold_adaptive.cpp`, `colour_convert.cpp`, `convert_type.cpp`, `stain_deconvolution.cpp`, `stain_vectors.cpp` (if it registers one) under `src/algorithm/pixel/`
- Test: the oracle (Task 5)

**Interfaces:**
- Consumes: Tasks 3 to 5.
- Produces: each factory built with `BuiltinDescription{"<one sentence>", {...}}`, one descriptor per key its parser reads, defaults copied from the parser's fallbacks, ranges from its `throwBadValue` checks, enums from its spelling tables, units `px` for pixel lengths and `um` for calibrated ones.

- [ ] **Step 1: Run the oracle for the group to see the undeclared keys**

Run: `./run-tests.sh -R 'DeclarationsOracle'` and read the lines for `pixel.threshold_*`, `pixel.colour_convert`, `pixel.convert_type`, `pixel.stain_deconvolution`.

- [ ] **Step 2: Add the declarations beside each parser**

- [ ] **Step 3: Run the oracle and the group's own tests**

Run: `./build.sh --warnings-as-errors && ./run-tests.sh -R 'DeclarationsOracle|Threshold|ColourConvert|ConvertType|StainDeconvolution'`
Expected: the oracle no longer lists these nine; the rest unchanged.

- [ ] **Step 4: Commit**

```bash
git add src/algorithm
git commit -m "feat(algorithm): threshold, conversion and colour operations declare their parameters"
```

### Task 7: Declarations: filters, derivatives, morphology, distance (13 operations)

**Files:**
- Modify: `gaussian_blur.cpp`, `median_blur.cpp`, `bilateral_filter.cpp`, `derivatives.cpp` (Sobel, Scharr, Laplacian), `canny.cpp`, `morphology.cpp` (erode, dilate, open, close), `structuring_element.cpp` if it reads keys, `distance_transform.cpp`, `distance_weight.cpp`, `fill_holes.cpp`, `remove_large_objects.cpp` under `src/algorithm/pixel/`
- Test: the oracle

- [ ] **Step 1: Read the oracle's lines for the group**
- [ ] **Step 2: Add the declarations**
- [ ] **Step 3: Run the oracle and the group's tests**

Run: `./build.sh --warnings-as-errors && ./run-tests.sh -R 'DeclarationsOracle|Blur|Bilateral|Derivatives|Canny|Morphology|Distance|FillHoles|RemoveLarge'`
Expected: the oracle no longer lists these thirteen.

- [ ] **Step 4: Commit**

```bash
git add src/algorithm
git commit -m "feat(algorithm): filter, morphology and distance operations declare their parameters"
```

### Task 8: Declarations: segmentation (8 operations), and the old constructors go

**Files:**
- Modify: `connected_components.cpp`, `contours.cpp`, `watershed.cpp`, `multiresolution.cpp`, `refine_objects.cpp`, `expand_cells.cpp`, `tissue_detect.cpp` under `src/algorithm/segment/`; `label_image.cpp` if it registers a built-in (it is an abstract base: check `builtin_operations.hpp`; the list there has 30 entries)
- Modify: `src/algorithm/detail/builtin_factory.hpp/.cpp` — delete the two constructors without `BuiltinDescription`
- Modify: `tests/pipeline/test_operation_catalog.cpp` and any test constructing `BuiltinFactory` directly (grep)
- Test: the oracle, `Registry.EveryBuiltinIsConformant`

- [ ] **Step 1: Read the oracle's lines for the group**
- [ ] **Step 2: Add the declarations; `refine_objects`' `actions` is `text` with description naming its JSON form; `measurements` through `measurementsParameter`; `nuclei`, `limit`, `auxiliaryName` are layer or raster bindings as their docs say**
- [ ] **Step 3: Delete the undescribed constructors and fix the build**
- [ ] **Step 4: Run the oracle and the whole algorithm suite**

Run: `./build.sh --warnings-as-errors && ./run-tests.sh -R 'algorithm\.|pipeline\.'`
Expected: `DeclarationsOracle.*` pass; everything else unchanged.

- [ ] **Step 5: Commit**

```bash
git add src/algorithm tests
git commit -m "feat(algorithm): segmentation operations declare their parameters; every built-in is described"
```

### Task 9: `describeWorkspace()`

**Files:**
- Create: `include/slideio/processor/run/workspace_summary.hpp`, `src/run/workspace_summary.cpp`
- Modify: `include/slideio/processor/run/run.hpp` (include), `src/run/CMakeLists.txt`, `tests/run/CMakeLists.txt`
- Test: `tests/run/test_workspace_summary.cpp`

**Interfaces:**
- Consumes: Task 1's `outcome()`/`counters()`; `StageRegistry` (`status`, `isStale`, `dependencyAt`, `isExplicitDependency`, `isRunnable`, `runBlocker`, `configuration`), `LayerRegistry`, `RasterRegistry`, `VocabularyRegistry`, `ObjectStore::count(ObjectQuery)`, `measurementNameAt`, `AnnotationStore::assertedMeasurementColumnAt`, `Provenance` (read as `WorkspaceExport` reads it), `Workspace::pixelSizeMicrons/pixelSizeOverridden/scene/isReadOnly`, `StageStateReader::staleSince` (whatever the reader names it).
- Produces: `SLIDEIO_PROCESSOR_ENGINE_EXPORTS int32_t describeWorkspace(Workspace& workspace, char* buffer, int32_t capacity);` writing one object, members in this order: `summaryVersion` (1), `workspacePath`, `isReadOnly`, `slide` {`path`, `sceneIndex`, `sceneOpen`, and when open `width`, `height`, `channels`, `levels`}, `pixelSize` {`um`, `overridden`}, `provenance` {`slideId`, `libraryVersion`, `created`}, `layers` [{`name`, `kind` (`Semantic`|`Primitive`|`Pixel` for the pixel layer), `parent` (name or null), `isDropped`, `objectCount` (completed-only), `droppedObjectCount`, `writerStages` [names], `analysisLevel` (int or null), `declaredMeasurementKinds` [spellings from the writer stages' `measurements` parameters, union, catalog order], `assertedMeasurementNames` [names asserted on the layer by its annotating stages]}], `rasters` [{`name`, `type`, `planes`, `compression`, `isPopulated`, `writerStage` (name or null)}], `stages` [{`name`, `status` (`Pending|Running|Complete|Failed|Cancelled`), `isStale`, `staleSinceUnixMs`, `dependencies` [{`stage`, `explicit`}], `isRunnable`, `runBlocker` (the `RunBlocker` enumerator name and the named stage, or null), `outcome`, `counters` (the stored object, embedded, or null), `record` (the stored configuration, embedded)}], `vocabulary` [{`name`, `origin`}], `measurementNames` [store-wide]. Fill-caller-buffer convention. A scene that cannot be read gives `sceneOpen: false` and no size fields; the summary never throws for that.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(WorkspaceSummary, DescribesLayersStagesRastersAndVocabulary)   // two layers, one raster, three stages (Complete, Failed, Pending), one imported label; every member checked with rapidjson
TEST(WorkspaceSummary, CountsOnlyCompletedStagesObjects)
TEST(WorkspaceSummary, ReadOnlyObserverDescribesWhileAWriterRuns)      // openReadOnly on a workspace another handle writes; no throw
TEST(WorkspaceSummary, DescribesAStoreWhoseSlideIsMissing)           // sceneOpen false, store members present
TEST(WorkspaceSummary, StatusSpellingsIncludeCancelled)
TEST(WorkspaceSummary, FillCallerBufferConvention)
```

Build the fixture with `tests/workspace/support/test_slide.hpp`'s `writeTestSlide` and the patterns of `tests/run/test_slide_run.cpp`.

- [ ] **Step 2: Run them to verify they fail**

Run: `./build.sh --warnings-as-errors && ./run-tests.sh -R 'WorkspaceSummary'`
Expected: compile failure.

- [ ] **Step 3: Implement with rapidjson `Writer`; embed `record`, `counters` with `Writer::RawValue` after validating they parse (an unparsable stored text becomes a JSON string instead); status and kind spellings as tables in the file**

- [ ] **Step 4: Run the tests to verify they pass**

Run: `./build.sh --warnings-as-errors && ./run-tests.sh -R 'run\.'`
Expected: pass.

- [ ] **Step 5: Commit**

```bash
git add include/slideio/processor/run src/run tests/run
git commit -m "feat(run): describeWorkspace writes a workspace as one JSON object"
```

### Task 10: Whole-suite verification and the no-seam build

- [ ] **Step 1: Full suite**

Run: `./build.sh --warnings-as-errors && ./run-tests.sh`
Expected: all pass.

- [ ] **Step 2: Data-only and no-seam builds**

Run: `./build.sh --data-only && ./run-tests.sh --data-only`; then `./build.sh --no-test-seams && scripts/check-no-test-seams.sh build-noseams`
Expected: pass; `no test seams exported`.

### Task 11: Documentation and traceability

**Files:**
- Modify: `docs/requirements.md` (§6 UR-ALG-9: every registered operation describes itself, acceptance the oracle; §11 UR-EXE-10: cancelled stages are Cancelled with an outcome and counters; §13 UR-API-8: a workspace describes itself as JSON, readable by an observer), `docs/traceability.md` (regenerate with the script that produces it, `scripts/`; read its header), `README.md` (a sentence under "Libraries" on `describe`/`describeWorkspace`), `docs/superpowers/specs/sds/` chapter for storage (the v3 columns) if the SDS lists columns, `docs/roadmap-mcp.md` (0.1, 0.2, 0.3 done).
- Test: `// Requirements:` lines on every new file name the new ids; new tests reference them.

- [ ] **Step 1: Write the requirement entries and regenerate traceability**
- [ ] **Step 2: Run the traceability check if the repository has one (grep `traceability` under `scripts/` and `tests/`)**
- [ ] **Step 3: Commit**

```bash
git add docs README.md
git commit -m "docs: requirements, traceability and README for store v3, operation descriptions and the workspace summary"
```
