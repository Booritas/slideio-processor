# Object stages and `object.threshold_classes` Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A second kind of stage that runs a rule over the stored objects an `ObjectQuery` selects, attaching a label and a measurement to each, with `object.threshold_classes` as the first rule, so IHC cells are scored by caller-supplied cut-offs and re-scored without re-detection.

**Architecture:** `StageDefinition` gains a selection and a rule as the alternative to a pipeline; the stage record spells them as two optional keys at version 1, as the `query` key precedent did. Rules implement `ObjectRule` (`pipeline/object_rule.hpp`) and register in an `ObjectRuleCatalog` beside the operation catalog. `StageRunner` dispatches on the definition: the object path validates the rule at the gate, runs `prepare` over the selection, then one cursor pass calling `apply` with the stage's `AnnotationWriter`, and reports two new counters through `SlideRunResult`.

**Tech Stack:** C++17, CMake, gtest, SQLite store, rapidjson; `./build.sh --warnings-as-errors`, `./run-tests.sh -R '<regex>'` (one test run at a time). Branch `feat/object-stages` from `main`; independent of the `feat/expand-cells` plan (no shared files except docs).

**Spec:** `docs/superpowers/specs/2026-12-11-cell-detection-design.md`, sections 4.1, 4.2, 6, 8 (object stages), 9, 12.

## Global Constraints

- No STL in `include/`; pimpl and `SLIDEIO_PROCESSOR_ENGINE_EXPORTS` for public engine classes; `SLIDEIO_PROCESSOR_ENGINE_TEST_EXPORTS` for detail functions tests call.
- `// Requirements:` line in every source file; new requirements UR-STG-11 (object stages) and UR-CLS-1 (threshold scoring).
- The stage record keeps `stageRecordVersion` 1 and stays byte-identical for every existing stage (SDS 04 4.2, the `query` precedent); the two new keys appear only on object stages.
- Error texts: `InvalidArgumentError` for caller faults, `StageError` from the runner wrapping them as today (`rethrowForStage`); every message names the stage.
- An object stage's result never depends on the order objects are visited (spec A1); a missing measurement never silently classifies (A3); no cut-off the caller did not set (A2).
- Measurement `class` is asserted Dimensionless with the bin index as a double; class labels are workspace-local (`VocabularyRegistry::addLocal`).
- Commit after every task; never push or merge without the user's say.

## Review Focus

1. Re-declaring the scoring stage with different cut-offs must mark it stale and, on re-run, replace its annotations without touching the cells (Task 4 `RerunWithNewCutoffsReplacesAnnotations`).
2. A rule reading a measurement another stage asserted (not the producer's) must see it; two stages asserting the same name resolve to the later stage (Task 4 `RuleReadsAssertedMeasurements`).
3. A selection with a `stage` filter creates no staleness edge today; the plan records this limitation rather than fixing it (Task 4 doc note; Task 6 SDS 4.5).
4. Cancellation during a long cursor pass must leave the stage Failed with its annotations discarded (Task 4 `CancellationLeavesNoAnnotations`).
5. A pipeline file holding an object stage must load, declare and run through `SlideRun` on a fresh workspace, where the class labels do not exist yet (Task 5 `ObjectStageRunsFromAPipelineFile`).

---

### Task 1: The definition and its record

**Files:**
- Modify: `include/slideio/processor/workspace/stage_definition.hpp` (after `restrictToLayer`, line ~229, and the accessors from line ~240), `src/workspace/stage_definition.cpp` (Impl fields and setters)
- Modify: `src/workspace/detail/stage_record.cpp` (`stageRecordJson` 466-577, `stageFromRecord` 579-663, `sameDeclaration` 665-680, `declarationOf` 379-402)
- Test: `tests/workspace/test_stage_definition.cpp`

**Interfaces:**
- Produces, on `StageDefinition`:
```cpp
/// Makes this an object stage: the rule runs over the objects `selection` yields.
/// The query must name a layer; a limit or IncludeInFlight is refused as in
/// readsLayerAsRaster(). Implies annotatesLayer(that layer). Replaces an earlier selection.
StageDefinition& selectsObjects(const ObjectQuery& selection);
/// The rule by catalog name with its parameters; one per stage, replaced on repeat.
StageDefinition& objectRule(const char* name, const OperationParameters& parameters);
bool hasObjectRule() const noexcept;              // true once objectRule() was called
bool hasSelection() const noexcept;               // true once selectsObjects() was called
const ObjectQuery& selection() const;             // InvalidArgumentError when !hasSelection()
const char* objectRuleName() const;               // likewise for !hasObjectRule()
const OperationParameters& objectRuleParameters() const;
```
  Error texts: `StageDefinition: selectsObjects: <why>` with the three `readsLayerAsRaster` reasons; `StageDefinition: objectRule: name is null or empty`; `StageDefinition: selection(): no selection was declared`; `StageDefinition: objectRuleName(): no object rule was declared`.
- Record keys, written after `dependsOn` and before `pipeline`, only when `hasSelection()` or `hasObjectRule()`: `"selectsObjects": {"layer": "<name>", "query": {...}}` (the `query` member through `writeQuery`, absent when the canonical text is empty) and `"objectRule": {"name": "<n>", "parameters": {...}}` (through `detail::parametersToJson`). `pipeline` stays the spec's JSON (an empty spec for an object stage). Reader: both keys optional; read `query` through `readQuery(entry, layer, store)`, parameters through `parametersFromJson(value, "stage record: objectRule")`.
- `sameDeclaration`: also compares `hasSelection`, `canonicalQueryText(selection)` plus the selection's layer, `hasObjectRule`, rule name and `parametersEqual`.

- [ ] **Step 1: Write the failing tests** (in the style of `RoundTripsEveryField` and `SameDeclarationComparesEveryField`)

```cpp
TEST(StageDefinition, ObjectStageAccessors)            // selectsObjects(ObjectQuery().layer(f.cells).measurementAtLeast("area", 2.0)); objectRule("object.threshold_classes", params): hasSelection, hasObjectRule, annotatedLayerAt(0) == cells, readLayerAt holds cells, selection().layerValue() == cells, objectRuleName() string-equal, parametersEqual
TEST(StageDefinition, SelectionRefusesLimitInFlightAndNoLayer) // the three texts
TEST(StageDefinition, AccessorsWithoutObjectRuleThrow)   // selection() and objectRuleName() on a plain definition: InvalidArgumentError
TEST(StageRecord, ObjectStageRoundTrips)                 // json -> back -> sameDeclaration true and json byte-equal; json contains "\"selectsObjects\"" and "\"objectRule\""
TEST(StageRecord, PlainStageRecordHasNoObjectKeys)       // fullDefinition(f)'s json unchanged from today: no "selectsObjects" / "objectRule" substring (keeps RecordWithoutQueryIsByteIdenticalToBefore's promise)
TEST(StageRecord, SameDeclarationSeesTheRuleAndSelection) // changing a cut-off (parameters), the rule name, or the selection's atLeast bound makes sameDeclaration false; the same values true
```

- [ ] **Step 2: Run them to verify they fail**

Run: `./run-tests.sh -R 'workspace.Stage(Definition|Record)'`
Expected: compile failure on `selectsObjects`.

- [ ] **Step 3: Implement**

Impl gains `bool hasSelection = false; ObjectQuery selection; bool hasRule = false; std::string ruleName; OperationParameters ruleParameters;`. `selectsObjects` validates as `readsLayerAsRaster` does (factor the three checks into one helper), stores, and calls `annotatesLayer(query.layerValue())`. Record and equality as the Interfaces block says; `declarationOf` gains the rule fields.

- [ ] **Step 4: Run the tests to verify they pass**

Run: `./build.sh --warnings-as-errors && ./run-tests.sh -R 'workspace\.'`
Expected: PASS, every existing record test included.

- [ ] **Step 5: Commit**

```bash
git add include/slideio/processor/workspace/stage_definition.hpp src/workspace tests/workspace/test_stage_definition.cpp
git commit -m "feat(workspace): a stage definition may select objects and name an object rule; the record spells both at version 1"
```

### Task 2: Object rules and their catalog

**Files:**
- Create: `include/slideio/processor/pipeline/object_rule.hpp`, `src/pipeline/object_rule.cpp` (ObjectView, ObjectRuleContext, ObjectSelection, ObjectRule, ObjectRuleFactory, ObjectRuleCatalog); add the source to `src/pipeline/CMakeLists.txt`
- Modify: `src/pipeline/detail/run_plan.cpp:312-314` (refuse an object rule's name in a pipeline)
- Modify: `include/slideio/processor/pipeline/pipeline.hpp` only if an include is needed for the umbrella header; `include/slideio/processor/pipeline/pipeline_api.hpp` or whatever umbrella lists the pipeline headers (check `include/slideio/processor/pipeline/` for one)
- Test: `tests/pipeline/test_object_rule.cpp` (new line in `tests/pipeline/CMakeLists.txt`)

**Interfaces:**
- Produces, in `object_rule.hpp` (all `SLIDEIO_PROCESSOR_ENGINE_EXPORTS`, pimpl where they hold STL):
```cpp
/// One stored object as a rule sees it.
class ObjectView {
public:
    ObjectView(const ObjectRecord& record, const AnnotationStore* annotations) noexcept;
    const ObjectRecord& record() const noexcept;
    ObjectId id() const noexcept;
    /// The producer's measurement of that name, else the one asserted by the
    /// highest-numbered stage that asserted it; false when none.
    bool measurement(const char* name, double& out) const;
};
/// Opens cursors over the stage's selection; prepare() may open any number.
class ObjectSelection {
public:
    virtual ~ObjectSelection();
    virtual CursorPtr open() const = 0;
    virtual int64_t count() const = 0;
};
/// What a rule may touch besides the selection: the vocabulary, to resolve or add labels.
class ObjectRuleContext {
public:
    virtual ~ObjectRuleContext();
    virtual VocabularyRegistry& vocabulary() = 0;
    virtual const AnnotationStore& annotations() const = 0;
};
class ObjectRule {
public:
    virtual ~ObjectRule();
    virtual const char* name() const = 0;
    virtual const OperationParameters& parameters() const = 0;   // round-trips through the catalog
    /// Runs once before apply(), over the whole selection; resolves labels. Throws
    /// InvalidArgumentError for a fault in the parameters against this workspace.
    virtual void prepare(const ObjectSelection& selection, ObjectRuleContext& context) = 0;
    /// Annotates one object; true when it did, false when it skipped it.
    virtual bool apply(const ObjectView& object, AnnotationSink& sink) = 0;
};
using ObjectRulePtr = std::shared_ptr<ObjectRule>;
class ObjectRuleFactory {
public:
    virtual ~ObjectRuleFactory();
    virtual ObjectRulePtr create(const OperationParameters& parameters) const = 0;  // parameter refusals here
    virtual const char* name() const = 0;
};
using ObjectRuleFactoryPtr = std::shared_ptr<ObjectRuleFactory>;
class ObjectRuleCatalog {
public:
    static ObjectRuleCatalog& instance() noexcept;
    void registerFactory(ObjectRuleFactoryPtr factory);   // refuses null, empty name, duplicate: "ObjectRuleCatalog::registerFactory: ..."
    bool isRegistered(const char* name) const noexcept;
    ObjectRulePtr create(const char* name, const OperationParameters& parameters) const; // "ObjectRuleCatalog::create: no object rule named '<n>' is registered"
    int32_t count() const noexcept;
    const char* nameAt(int32_t index) const;
};
```
- `buildRunPlan` (run_plan.cpp:312): before "the operation is not registered", `if (ObjectRuleCatalog::instance().isRegistered(name)) invalid(name, "the operation is an object rule; it runs in an object stage, not a pipeline");`.
- Also in this task, for the bindings plan: `static OperationParameters OperationParameters::fromJson(const char* json);` in `include/slideio/processor/pipeline/operation_parameters.hpp` (the inverse of `toJson`, line 275), implemented over `detail::parametersFromJson(doc, "OperationParameters::fromJson")`; `InvalidArgumentError("OperationParameters::fromJson: the text is not a JSON object")` for null, unparsable or non-object text. Test `TEST(OperationParameters, JsonRoundTrip)` in the existing `tests/pipeline/test_operation_parameters.cpp` (or wherever `toJson` is tested): int, double, bool, string and double-array keys survive `fromJson(toJson())` under `parametersEqual`; `fromJson("[1]")` and `fromJson(nullptr)` throw.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(ObjectRuleCatalog, RegistersAndCreates)          // a test factory "test.rule" (define it in the test file): isRegistered, create returns a rule whose name() matches, nameAt lists it
TEST(ObjectRuleCatalog, RefusesDuplicateAndUnknown)   // second registerFactory of "test.rule" throws naming it; create("nope") throws "no object rule named 'nope'"
TEST(ObjectView, MeasurementPrefersTheProducerThenTheLatestStage) // record with "area"=5; a store (tests/storage pattern, or a Workspace from the workspace test support if simpler) where stage 2 and stage 3 asserted "class" 1 and 2: measurement("area") == 5, measurement("class") == 2, measurement("none") false
TEST(Pipeline, ObjectRuleNameIsRefusedInAPipeline)    // PipelineSpec naming "test.rule": validate() fails with the text above
```

- [ ] **Step 2: Run them to verify they fail**

Run: `./run-tests.sh -R 'pipeline.(ObjectRule|ObjectView|Pipeline.ObjectRule)'`
Expected: compile failure, header missing.

- [ ] **Step 3: Implement** (catalog modelled on `OperationCatalog`'s Impl: `std::map<std::string, ObjectRuleFactoryPtr, std::less<>>` under a `std::shared_mutex`)

- [ ] **Step 4: Run the tests to verify they pass**

Run: `./build.sh --warnings-as-errors && ./run-tests.sh -R 'pipeline\.'`
Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add include/slideio/processor/pipeline/object_rule.hpp src/pipeline tests/pipeline
git commit -m "feat(pipeline): object rules, their view of a stored object, and a catalog beside the operations"
```

### Task 3: The rule `object.threshold_classes`

**Files:**
- Create: `src/algorithm/object/threshold_classes.cpp` (add to `src/algorithm/CMakeLists.txt`), `include/slideio/processor/algorithm/object/object.hpp` (public doc and `makeThresholdClasses`), `src/algorithm/detail/builtin_rules.hpp` (`ObjectRuleFactoryPtr makeThresholdClassesFactory();`)
- Modify: `src/algorithm/registry.cpp` (`registerObjectRules()` called from `registerBuiltinOperations()`; `include/slideio/processor/algorithm/registry.hpp` declares it)
- Test: `tests/algorithm/test_threshold_classes.cpp` (new line in `tests/algorithm/CMakeLists.txt`), `tests/algorithm/test_registry.cpp` (`RegisteredAtLoad` gains the rule through the rule catalog)

**Interfaces:**
- Consumes: Task 2's interfaces; `BagReader` (`src/algorithm/detail/bag.hpp`: `getString`, `getDoubleArray(key, std::vector<double>&)`, `finish`, `throwBadValue`).
- Produces: rule name `object.threshold_classes`; parameters, spec 6 with one spelling change because the bag has no string arrays:

| Key | Type | Default | Meaning |
|---|---|---|---|
| `measurement` | string | required, not empty | the measurement read from each object |
| `cutoffs` | double array | required, at least one, strictly ascending, finite | bin boundaries |
| `classes` | string | required | `cutoffs + 1` label names separated by commas, no spaces, none empty, no duplicates (the `measurements` spelling) |
| `missing` | string | `"skip"` | `"skip"`, or one of the class names |

  Refusals in the factory, prefixed `object.threshold_classes: `: `parameter 'measurement' must not be empty`, `parameter 'cutoffs' must hold at least one value`, `parameter 'cutoffs' must be strictly ascending and finite`, `parameter 'classes' must name cutoffs.size() + 1 classes separated by commas`, `parameter 'classes' must not repeat a name`, `parameter 'missing' must be "skip" or a class name`; `bag.finish()` refuses unknown keys. `parameters()` writes the bag back in the same spellings.
  `prepare`: `labels_[k] = context.vocabulary().addLocal(classes[k])`. `apply`: `view.measurement(measurement_, v)`; absent and `missing == skip` returns false; else bin `k` = number of cut-offs `<= v` (so `v < cutoffs[0]` is 0, `v >= last` is the last); `sink.assertLabel(id, labels_[k]); sink.assertMeasurement(id, "class", double(k), MeasurementUnit::Dimensionless)`; returns true. Public `makeThresholdClasses(const OperationParameters&)` in `object.hpp` for typed callers and tests.

- [ ] **Step 1: Write the failing tests** (a `RecordingSink : AnnotationSink` and a fake `ObjectRuleContext` over a `Store` opened in a temp dir, as `test_stage_definition.cpp`'s fixture opens one)

```cpp
TEST(ThresholdClasses, ParametersRoundTrip)           // create via catalog, parameters() equals input (parametersEqual), name()
TEST(ThresholdClasses, ValidationRefusals)            // each text above; unknown key
TEST(ThresholdClasses, BinsByCutoffs)                 // cutoffs [1, 2], classes "a,b,c": values 0.5 -> a/0, 1 -> b/1, 1.5 -> b/1, 2 -> c/2, 9 -> c/2; labels exist in the vocabulary after prepare with those names
TEST(ThresholdClasses, MissingSkipsOrAssigns)         // record without the measurement: skip -> false and no assert; missing="a" -> label a, class 0
TEST(ThresholdClasses, PrepareIsIdempotentOnLabels)   // prepare twice: vocabulary count unchanged, same ids
```

- [ ] **Step 2: Run them to verify they fail**

Run: `./run-tests.sh -R 'algorithm.ThresholdClasses'`
Expected: compile failure.

- [ ] **Step 3: Implement**

- [ ] **Step 4: Run the tests to verify they pass**

Run: `./build.sh --warnings-as-errors && ./run-tests.sh -R 'algorithm\.(ThresholdClasses|Registry)'`
Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add include/slideio/processor/algorithm src/algorithm tests/algorithm
git commit -m "feat(object): object.threshold_classes bins a measurement by cut-offs into workspace-local labels and a class measurement"
```

### Task 4: Declaring and running an object stage

**Files:**
- Modify: `src/workspace/stage_registry.cpp:247-277` (`Impl::validate`)
- Modify: `src/workspace/stage_runner.cpp` (`prepare` 168-221, `execute` 430-495, `recordFailure` 289-312, Impl fields 497-513), `include/slideio/processor/workspace/stage_runner.hpp` (two counters)
- Test: `tests/workspace/test_object_stage.cpp` (new; add to `tests/workspace/CMakeLists.txt`), `tests/workspace/test_stage_registry.cpp`

**Interfaces:**
- Consumes: Tasks 1 to 3; `ObjectStore::query`, `AnnotationStore::writerForStage`, `discardAnnotationsOfStage`, `VocabularyRegistry`, `CancellationToken` as `Pipeline` uses it, `ProgressObserver` as `pipeline.cpp` calls it.
- Produces: registry refusals (InvalidArgumentError, at `declare`): `stage "<n>" declares both a pipeline with operations and an object rule`, `stage "<n>" declares an object rule without selectsObjects`, `stage "<n>" selects objects without an object rule`, `stage "<n>" is an object stage and must not write a layer or a raster`, `stage "<n>" names the object rule "<r>", which is not registered` (and, when `OperationCatalog::isRegistered(r)`, `... which is a pixel operation, not an object rule`).
- `StageRunner`: `int64_t objectsAnnotated() const noexcept;` and `int64_t objectsSkipped() const noexcept;` (0 before `run()`, after a failed run, and for a pipeline stage), documented in the counter pattern with `UR-STG-3, UR-STG-11`. `run()` on an object stage: `gate()` as today; `prepareObjects()` creates the rule through the catalog (parameter faults become `StageError("stage \"<n>\" cannot run: preparing its rule failed")` with the cause), builds an `ObjectSelection` over `store->objects()` with the definition's selection, and an `ObjectRuleContext` over the store; `executeObjects()` mirrors `execute`: `markAffectedStale` on rerun, `Running`, `discardPriorOutput` on rerun, `rule.prepare(selection, context)`, then one cursor pass: every object `ObjectView(cursor->current(), &store->annotations())` into `rule.apply(view, *notes)`, counting; cancellation checked every 256 objects, progress reported as `position / count`; `notes->flush()`; `Complete`; `clearStale`. Failure: `recordFailure` (which already discards annotations) and `rethrowForStage("\" failed")`. Cursors and writer batches already coexist on one store (layer raster sources query objects while the object writer commits during a refine stage); keep the default batch size.

- [ ] **Step 1: Write the failing tests**

Fixture from `test_stage_runner.cpp` (copy the struct; the blob slide's nine discs carry `area`, `centroid.x`, `centroid.y` from the standard measurements; discs are on a 200 px grid, so `centroid.x` is near 100, 300, 500).

```cpp
TEST(StageRegistry, ObjectStageDeclarationRules)      // each refusal text above; a valid object stage declares and status is Pending
TEST(ObjectStage, ScoresEveryObjectBySelection)       // nuclei blobStage, then stage "score": selectsObjects(ObjectQuery().layer(nuclei)).objectRule("object.threshold_classes", measurement "centroid.x", cutoffs [200, 400], classes "left,middle,right"): run -> Complete, objectsAnnotated() == 9, objectsSkipped() == 0, edgesAsserted() == 0, objectsWritten() == 0; count(ObjectQuery().layer(nuclei).label(vocab.find("left"))) == 3 (and middle, right); annotations().assertedMeasurement(id, "class", stage, m) gives 0/1/2 per column
TEST(ObjectStage, SelectionFilterLimitsTheObjects)   // selection .measurementAtLeast("centroid.x", 250): objectsAnnotated() == 6; the left column has no label
TEST(ObjectStage, MissingMeasurementSkipsAndCounts)  // measurement "nothing", missing skip: objectsAnnotated() == 0, objectsSkipped() == 9, labelAnnotationCount() == 0
TEST(ObjectStage, RerunWithNewCutoffsReplacesAnnotations) // redeclare with cutoffs [400, 500]: isStale(score) true; run: 6 "left", 3 "middle", 0 "right"; objectsOf(nuclei) still 9; labelAnnotationCount() == 9
TEST(ObjectStage, ProducerRerunMarksTheScoreStale)   // markStale(nuclei) then runner on nuclei: score stale afterwards (staleness through the implied read)
TEST(ObjectStage, RuleReadsAssertedMeasurements)     // stage "score" asserts "class"; stage "score2" selects the same layer and bins measurement "class" with cutoffs [1]: 3 objects in its first class, 6 in its second
TEST(ObjectStage, CancellationLeavesNoAnnotations)   // a CancellationToken cancelled before run: CancelledError, status Failed, labelAnnotationCount() == 0, objectsAnnotated() == 0
TEST(ObjectStage, RuleParameterFaultFailsAtTheGate)  // cutoffs descending: StageError "cannot run: preparing its rule failed", status unchanged (Pending), nothing written
```

- [ ] **Step 2: Run them to verify they fail**

Run: `./run-tests.sh -R 'workspace.(ObjectStage|StageRegistry.ObjectStage)'`
Expected: the registry test fails on missing refusals; the runner tests fail at `Pipeline::validate` ("the spec has no operation").

- [ ] **Step 3: Implement the registry rules and the runner's object path**

- [ ] **Step 4: Run the tests to verify they pass**

Run: `./build.sh --warnings-as-errors && ./run-tests.sh -R 'workspace\.'`
Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add include/slideio/processor/workspace src/workspace tests/workspace
git commit -m "feat(workspace): object stages run a rule over a selection through the stage runner, with annotated and skipped counts"
```

### Task 5: Pipeline files and slide runs

**Files:**
- Modify: `src/run/pipeline_file.cpp:244-337` (`addStage`: accept `selectsObjects` and `objectRule`; the selection's layer must be declared; an object stage's `pipeline` is still an object), `include/slideio/processor/run/pipeline_file.hpp` (docs at lines ~32 and ~312)
- Modify: `include/slideio/processor/run/slide_run_result.hpp` (`stageObjectsAnnotated(int32_t)`, `stageObjectsSkipped(int32_t)`, `addStage` gains two trailing parameters), `src/run/slide_run_result.cpp` (Impl::Stage fields), `src/run/slide_run.cpp:219-279` (two more vectors)
- Test: `tests/run/test_pipeline_file.cpp`, `tests/run/test_slide_run.cpp`

**Interfaces:**
- Produces: `SlideRunResult::stageObjectsAnnotated(index)`, `stageObjectsSkipped(index)` (InvalidArgumentError out of range, as the others); `addStage(name, ran, objectsWritten, truncatedObjects, droppedPixels, removedObjects, keptWholeObjects, oversizeObjects, objectsAnnotated, objectsSkipped)`.
- A pipeline-file stage record for an object stage is exactly the workspace record of Task 1 (`record()` helper in `test_slide_run.cpp` gains an overload that inserts the two keys).

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(PipelineFile, ObjectStageRecordLoads)            // a file with layers [nuclei], stages [blob nuclei stage, object stage selecting nuclei]: stageCount 2, stageRecord(1) contains "objectRule"
TEST(PipelineFile, ObjectStageSelectionLayerMustBeDeclared) // selectsObjects.layer "ghost": InvalidArgumentError naming the stage and the layer
TEST(SlideRun, ObjectStageRunsFromAPipelineFile)      // fresh workspace; both stages run; result.stageObjectsAnnotated(1) == 9, stageObjectsSkipped(1) == 0, stageObjectsAnnotated(0) == 0; the workspace's vocabulary holds the three class names; a second run on the same workspace reruns nothing (stageRan false for both)
TEST(SlideRun, ReportsAnnotatedCountsPerStage)        // extend ReportsDroppedPixelsPerStage's zero checks and out-of-range throws to the two new accessors
```

- [ ] **Step 2: Run them to verify they fail**

Run: `./run-tests.sh -R 'run\.'`
Expected: the file test fails on the undeclared-layer check or the record passes through; the slide-run tests fail to compile on the accessors.

- [ ] **Step 3: Implement**

- [ ] **Step 4: Run the full suite**

Run: `./build.sh --warnings-as-errors && ./run-tests.sh`
Expected: 100% tests passed (rerun once on the known Windows discovery flake).

- [ ] **Step 5: Commit**

```bash
git add include/slideio/processor/run src/run tests/run
git commit -m "feat(run): pipeline files carry object stages; SlideRunResult reports annotated and skipped objects per stage"
```

### Task 6: Documentation and traceability

**Files:**
- Modify: `docs/requirements.md` (UR-STG-11 after UR-STG-10 at line ~1130: "A stage shall be able to run a rule over the stored objects a query selects, attaching labels and measurements, instead of a tile pipeline"; UR-CLS-1 in a new "Classification" group: "A rule shall bin one measurement by caller-supplied cut-offs into named classes, skipping or assigning objects without the measurement as the caller says"; change note at the top)
- Modify: `docs/superpowers/specs/sds/04-workspace.md` (4.2: the two setters and accessors in the code block, the record example gains an object-stage example and the two optional keys, the equality rule; 4.3: the declaration rules; 4.4: an "Object stages" subsection with the run sequence and the two counters; 4.5: the implied read edge and the `stage`-filter limitation), `05-pipeline.md` (new "## 5.13 Object rules — `pipeline/object_rule.hpp`" with the interfaces of Task 2 and the pipeline refusal), `06-algorithm.md` (new "## 6.11 Object rules" with `object.threshold_classes` and its parameter table), `08-class-diagrams.md`, `09-run.md` (9.2 the two record keys; 9.4 the two accessors)
- Modify: `docs/traceability.md` (rows for UR-STG-11 and UR-CLS-1 from the `TEST` names of Tasks 1 to 5's files; the UR-STG-3 rows of `test_stage_runner.cpp` unchanged)

- [ ] **Step 1: Write the documents**

- [ ] **Step 2: Check the operation.hpp claim about a null annotation sink**

`include/slideio/processor/pipeline/operation.hpp:288-291` says the sink is null when the stage declared no `annotatesLayer`; the runner binds it always. Leave the behaviour, correct the sentence to what the runner does, and note it in SDS 05.

- [ ] **Step 3: Commit**

```bash
git add docs include/slideio/processor/pipeline/operation.hpp
git commit -m "docs: object stages, object rules and object.threshold_classes in the SDS, requirements and traceability"
```
