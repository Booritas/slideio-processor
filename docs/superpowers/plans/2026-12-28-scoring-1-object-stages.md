# Scoring chain plan 1: object stages, rules and `object.threshold_classes` Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A stage can select the objects of one layer and run a catalogued `object.*` rule over them; the first rule, `object.threshold_classes`, bins a measurement into classes and asserts a label and a `class` index per object; the catalog describes rules beside operations.

**Architecture:** The rule interface (`ObjectRule`, `RuleContext`, `ObjectView`, `LabelResolver`, `ObjectRuleFactory`) is a `pipeline` header so `OperationCatalog` can hold rule factories in a second map. `StageDefinition` gains `selectsObjects`/`objectRule`, the stage record a version 3 with two keys, and `StageRunner::run()` a third path beside tiles and imports: gate, re-run discard, `prepare`, one cursor pass with `apply`, counters. The built-in rule lives in `src/workspace/rules/` (the engine library; it needs the store) and registers at static initialisation.

**Tech Stack:** C++17, CMake/Conan 2, gtest, rapidjson, SQLite (unchanged schema). Build `./build.sh --skip-slideio`, test `./run-tests.sh` (does not rebuild). One build or suite at a time on the host.

**Spec:** `docs/superpowers/specs/2026-12-28-scoring-chain-design.md` §6.1, §7, §8, §9 (plan 1); the cell-detection design `2026-12-11-cell-detection-design.md` §4.1, §4.2, §6 for the original rule text.

## Global Constraints

- Public API is added, never renamed or reordered; a new virtual on an exported class is appended last (ABI note in the requirements, as 0.27 did for `forEachParameter`).
- Gate rules (spec §3): validation before any change; a token already cancelled when the run starts refuses with `CancelledError` and changes nothing; a re-run discards the stage's prior annotations only after the gate; `validate()` of a rule is read-only, labels are registered in `prepare()`.
- A rule reads only the store, never pixels. Any value a built-in rule reads lies on a staleness edge: `threshold_classes` reads the producer's measurement, or the one asserted by `source`, which must be in `dependsOn` (spec §6.1, §11.4).
- Messages: `stage "<name>" cannot run: ...` for gate refusals (as `StageRunner` spells them today), `StageDefinition: ...`/`stage '<name>' ...` for definition refusals (as `stage_definition.cpp` spells them), `object.threshold_classes: ...` for the rule's parameter refusals. Paths may appear in messages.
- The catalog JSON of a rule carries `"kind": "objectRule"` and no tile fields (spec §6.1); operations gain `"kind": "operation"` so the agent can tell them apart; the phase 0 shape is otherwise unchanged (`figuresFor`, `parameters` schema).
- Requirements become 0.28 with UR-STG-14 (object stages) and UR-CLS-1 (threshold classes) and a UR-EXE-10 amendment (two more counter keys); `docs/traceability.md` rows list every test of each touched file; SDS 04, 05, 06, 08, 09 updated in the task that changes the code they describe.
- Commit after every task on branch `feat/scoring-object-stages` from `main` 023fe21; never push or merge without the user's say.

## Review Focus

1. A selection that names no layer, or a label the vocabulary lacks: `selectsObjects` refuses a query without `layer()`; the gate refuses a label filter the vocabulary cannot name when the record is read (Task 3 test `SelectionMustNameOneLayer`, Task 4 `UnknownLabelInSelectionIsRefusedAtTheGate`).
2. A stage declared with both a pipeline and a rule, or a rule and an import: refused at `declare()` naming the stage and both forms (Task 3 `PipelineAndRuleAreRefusedTogether`, `ImportAndRuleAreRefusedTogether`).
3. An object whose `measurement` is absent under `missing="skip"`: no label, no `class`, counted skipped; under a class name: that label and its bin index (Task 6 `MissingSkipsAndCounts`, `MissingAssignsTheNamedClass`).
4. A value exactly on a cut-off: `cutoffs[k-1] <= v < cutoffs[k]` puts it in bin k, so a value equal to the last cut-off lands in the last bin (Task 6 `ValueOnACutoffGoesUp`).
5. A cancellation mid-pass: the stage ends `Cancelled` with its annotations discarded, as a tile stage does (Task 4 `CancellationDuringThePassLeavesCancelled`).

---

### Task 1: `StringArray` parameters and descriptors

**Files:**
- Modify: `include/slideio/processor/pipeline/operation_parameters.hpp` (after `setDoubleArray` :165 and `getDoubleArray` :235), `src/pipeline/operation_parameters.cpp` (`Value` variant :30, setters :127-136, getter :178, `toJson`/`fromJson`, `equals`), `include/slideio/processor/pipeline/parameter_descriptor.hpp` (`ParameterType` :21-28, a `stringArray(name)` factory beside `doubleArray` :245 of the .cpp), `src/pipeline/parameter_descriptor.cpp` (`schemaType` :130-140, `toJson` items :436), `src/pipeline/pipeline_spec.cpp` (`fromJson` arrays of strings become `StringArray`), `src/algorithm/detail/bag.hpp`/`bag.cpp` (`getStringArray` beside `getDoubleArray` :108).
- Test: `tests/pipeline/test_operation_parameters.cpp`, `tests/pipeline/test_parameter_descriptor.cpp`, `tests/pipeline/test_pipeline_spec.cpp`.

**Interfaces:**
- Produces:
  ```cpp
  OperationParameters& setStringArray(const char* key, const char* const* values, int32_t count); // null elements refused, "" allowed
  int32_t getStringArray(const char* key, const char** buffer, int32_t capacity) const; // count; pointers valid until the bag changes; -1 when absent or another type
  static ParameterDescriptor ParameterDescriptor::stringArray(const char* name);  // ParameterType::StringArray, schema {"type":"array","items":{"type":"string"}}
  bool detail::BagReader::getStringArray(const char* key, std::vector<std::string>& out);
  ```
  JSON: a string array value round-trips through `OperationParameters::toJson`/`fromJson` and `PipelineSpec::fromJson` as `["a","b"]`; an array mixing strings and numbers is refused with the key named.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(OperationParameters, StringArrayRoundTripsAndRefusesNull) {
    const char* names[] = {"negative", "positive", ""};
    OperationParameters p; p.setStringArray("classes", names, 3);
    const char* out[3]; EXPECT_EQ(p.getStringArray("classes", out, 3), 3); EXPECT_STREQ(out[1], "positive"); EXPECT_STREQ(out[2], "");
    EXPECT_EQ(p.getStringArray("missing", out, 3), -1);
    const char* bad[] = {"a", nullptr};
    EXPECT_THROW(p.setStringArray("classes", bad, 2), InvalidArgumentError);
    EXPECT_TRUE(OperationParameters::fromJson(toJsonString(p).c_str()).equals(p));   // helper as the file has one
}
TEST(ParameterDescriptor, StringArrayToJson) {
    EXPECT_EQ(toJsonString(ParameterDescriptor::stringArray("classes").required()),
              R"({"type":"array","items":{"type":"string"}})");
}
TEST(PipelineSpec, StringArrayParameterRoundTrips)   // a spec with {"classes":["a","b"]} parses, the bag holds a StringArray, toJson gives it back
TEST(PipelineSpec, MixedArrayIsRefusedNamingTheKey)  // {"classes":["a",1]} -> InvalidArgumentError whose text holds "classes"
```

- [ ] **Step 2: Run them to verify they fail**

Run: `./build.sh --skip-slideio && ./run-tests.sh` (or the pipeline test binary with `--gtest_filter='*StringArray*:*MixedArray*'`)
Expected: compile errors on `setStringArray`/`stringArray`.

- [ ] **Step 3: Implement**: the variant gains `std::vector<std::string>`; `setStringArray` copies and refuses a null element with `OperationParameters::setStringArray: '<key>' has a null element`; `getStringArray` fills pointers to the stored strings; `toJson` writes a string array, `fromJson` reads an all-string array as `StringArray` and an all-number array as `DoubleArray`, else refuses; `schemaType(StringArray)` is `"array"` with `items.type` `"string"`; `BagReader::getStringArray` mirrors `getDoubleArray` (type mismatch is a parameter error naming the key).

- [ ] **Step 4: Run the suite** — Expected: all pass (the declarations oracle sees no new operation yet).

- [ ] **Step 5: Commit** — `git commit -m "feat(pipeline): OperationParameters and ParameterDescriptor carry string arrays"`

### Task 2: The rule interface and the catalog of rules

**Files:**
- Create: `include/slideio/processor/pipeline/object_rule.hpp`, `src/pipeline/object_rule.cpp` (destructors, `ObjectView`).
- Modify: `include/slideio/processor/pipeline/operation_catalog.hpp` (after `forEachParameter` :585 and `describeAll` :637), `src/pipeline/operation_catalog.cpp` (second map `rules_`; `writeDescription` :109 gains `kind`; a `writeRuleDescription`; `describeAll` :448 appends the rules after the operations), `include/slideio/processor/pipeline/pipeline.hpp`/`pipeline_spec.hpp` wherever `validate()` resolves names (`src/pipeline/pipeline.cpp`, the name lookup that throws for an unknown operation).
- Test: `tests/pipeline/test_operation_catalog.cpp`, `tests/algorithm/test_registry.cpp` (:216 `document.Size()` becomes `count() + ruleCount()`), `tests/pipeline/test_pipeline_validate.cpp`.

**Interfaces:**
- Produces (spec §6.1, verbatim names):
  ```cpp
  // pipeline/object_rule.hpp, all SLIDEIO_PROCESSOR_ENGINE_EXPORTS
  class LabelResolver { virtual LabelId find(const char*) const = 0; virtual LabelId add(const char*) = 0; virtual const char* nameOf(LabelId) const = 0; };
  class StageDeclarationView {  // read-only, built by the runner from the StageDefinition and the registries
      virtual const char* stageName() const = 0;
      virtual bool readsLayerNamed(const char* layer) const = 0;     // readsLayer or annotatesLayer
      virtual bool dependsOnStage(const char* stage) const = 0;      // explicit dependsOn
      virtual LayerId selectionLayer() const = 0; };
  class ObjectView { public: ObjectView(const ObjectRecord& record, const AnnotationStore& annotations); const ObjectRecord& record() const noexcept; ObjectId id() const noexcept;
      bool measurement(const char* name, double& out) const;                         // the producer's value (record().measurements()) only
      bool assertedMeasurement(const char* name, StageId stage, double& out) const; };  // AnnotationStore::assertedMeasurement(id, name, stage, Measurement&)
  class RuleContext { virtual ObjectSource& objects() const = 0; virtual ObjectView view(const ObjectRecord&) const = 0; virtual LabelResolver& labels() = 0;
      virtual StageId stageNamed(const char*) const = 0; virtual LayerId layerNamed(const char*) const = 0;
      virtual bool stageRule(StageId stage, const char*& name, OperationParameters& parameters) const = 0;  // name valid for the context's life
      virtual bool pixelSizeMicrometres(double& out) const = 0;  // false when unknown
      virtual const CancellationToken& cancellation() const = 0; };
  class ObjectRule { virtual const char* name() const noexcept = 0;
      virtual void validate(const RuleContext&, const StageDeclarationView&) = 0;
      virtual void prepare(RuleContext&, const ObjectQuery& selection) = 0;
      virtual bool apply(const ObjectView&, AnnotationSink&) = 0; };
  using ObjectRulePtr = std::unique_ptr<ObjectRule>;
  class ObjectRuleFactory { virtual const char* name() const = 0; virtual ObjectRulePtr create(const OperationParameters&) const = 0;
      virtual const char* description() const = 0; virtual void forEachParameter(void (*visit)(const ParameterDescriptor&, void*), void*) const = 0;
      virtual const char* correctnessReference() const = 0; };
  using ObjectRuleFactoryPtr = std::shared_ptr<const ObjectRuleFactory>;
  // OperationCatalog additions
  void registerRuleFactory(ObjectRuleFactoryPtr factory);   // name must start with "object.", be new in both maps, reference non-empty
  bool isRule(const char* name) const noexcept;
  ObjectRulePtr createRule(const char* name, const OperationParameters& parameters) const;  // InvalidArgumentError: unknown, or an operation name ("'<name>' is an operation, not an object rule")
  int32_t ruleCount() const noexcept; const char* ruleNameAt(int32_t index) const;  // ascending bytewise
  ```
  `describe(name)` works for a rule: `{"name","kind":"objectRule","description","correctnessReference","figuresFor":"defaults","parameters":{...}}`; an operation's description gains `"kind":"operation"` right after `"name"`. `forEachParameter(name, ...)` dispatches to either map. `describeAll` lists operations then rules. The pipeline module links `slideio-processor-data`, so `ObjectView` holds a `const AnnotationStore&` directly.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(OperationCatalog, RuleFactoryRegistersDescribesAndCreates) {   // a test factory "object.test.flag" with one required string parameter
    EXPECT_TRUE(catalog.isRule(name)); EXPECT_FALSE(catalog.isRegistered(name));
    EXPECT_EQ(describe(name), R"({"name":"object.test.flag","kind":"objectRule","description":"Flags.","correctnessReference":"Analytic","figuresFor":"defaults","parameters":{...one required string...}})");
    EXPECT_NE(catalog.createRule(name, OperationParameters().setString("label", "x")), nullptr);
}
TEST(OperationCatalog, OperationDescriptionsCarryTheKind)     // the DescribeWritesTheDocumentedShape golden (:705-713) gains "kind":"operation" after "name"
TEST(OperationCatalog, CreateRuleRefusesAnOperationAndViceVersa) // createRule("pixel.gaussian_blur") and create("object.test.flag") both InvalidArgumentError naming the kind expected
TEST(OperationCatalog, RuleNamesMustStartWithObject)           // registerRuleFactory with "segment.x" refused
TEST(OperationCatalog, DescribeAllListsOperationsThenRules)    // last entries are the rules, count() + ruleCount() total
TEST(PipelineValidate, AnObjectRuleNameInAPipelineIsRefusedByName) // PipelineSpec().operation("object.test.flag", ...) -> validate() InvalidArgumentError "is an object rule, not an operation"
```

- [ ] **Step 2: Run them to verify they fail** — Expected: compile errors on `isRule`/`createRule`.

- [ ] **Step 3: Implement** the header and the catalog additions; the pipeline's name resolution checks `isRule` before reporting an unknown operation.

- [ ] **Step 4: Run the suite** — Expected: all pass, `Registry.DescribeAllDescribes` updated.

- [ ] **Step 5: Docs** — SDS `05-pipeline.md`: new "5.3a Object rules — `pipeline/object_rule.hpp`" after 5.3 with the interfaces and the `kind` key; `08-class-diagrams.md` D.5 gains the five classes.

- [ ] **Step 6: Commit** — `git commit -m "feat(pipeline): object rules: the ObjectRule interface and a catalog of rule factories described beside operations"`

### Task 3: `StageDefinition::selectsObjects`/`objectRule` and the record version 3

**Files:**
- Modify: `include/slideio/processor/workspace/stage_definition.hpp` (after `labelValue` :279 and the import accessors :527-580), `src/workspace/stage_definition.cpp` (`Impl` :43, `pipeline()` :148, `importsFile()` :219), `src/workspace/detail/stage_record.hpp` (comment :27), `src/workspace/detail/stage_record.cpp` (writer :571-630, reader :689-760, `sameDeclaration` :774), `src/workspace/stage_registry.cpp` (`validate` block :262-278 and `validateImport` :281; a `validateObjectStage`).
- Test: `tests/workspace/test_stage_definition.cpp`, `tests/workspace/test_stage_registry.cpp`.

**Interfaces:**
- Produces:
  ```cpp
  StageDefinition& selectsObjects(const ObjectQuery& selection);   // refuses a query without layer(): "selectsObjects: stage '<n>': the selection must name a layer"; implies annotatesLayer(layer)
  StageDefinition& objectRule(const char* name, const OperationParameters& parameters);  // name non-empty; one per stage (a second call replaces)
  bool hasObjectRule() const noexcept;
  const ObjectQuery& selection() const;             // InvalidArgumentError when !hasObjectRule()
  const char* objectRuleName() const;                // likewise
  const OperationParameters& objectRuleParameters() const;
  ```
  Record: `stageRecordVersion` 3 when `hasObjectRule()` (1 and 2 unchanged byte for byte); `"pipeline": null`, `"selectsObjects": {<the query object writeQuery() spells, layer by name>}`, `"objectRule": {"name": ..., "parameters": <OperationParameters::toJson>}`. The reader accepts 1, 2, 3. `sameDeclaration` compares the canonical selection text, the rule name and `parameters.equals`. `StageRegistry::declare` refuses: a rule with a non-empty pipeline (`stage "<n>" runs an object rule and has a pipeline; an object stage has none`), with an import, with a written layer or raster, with a restriction, with raster bindings; the selection's layer must exist and be semantic; `annotatesLayer` holds exactly that layer.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(StageDefinition, SelectsObjectsImpliesAnnotatesAndRequiresALayer)   // selection(), objectRuleName(), annotatedLayerAt(0) == layer; ObjectQuery() without layer refused
TEST(StageDefinition, AccessorsWithoutARuleAreRefused)
TEST(StageRecord, ObjectStageRoundTripsAsVersionThree)   // write, read back: hasObjectRule, same canonical selection, same parameters; "stageRecordVersion":3 and "pipeline":null in the text
TEST(StageRecord, ImportAndPipelineRecordsStayByteIdentical)   // the existing golden texts of a v1 and a v2 record are unchanged
TEST(StageRegistry, PipelineAndRuleAreRefusedTogether)
TEST(StageRegistry, ImportAndRuleAreRefusedTogether)
TEST(StageRegistry, ObjectStageWithAWrittenLayerIsRefused)
TEST(StageRegistry, SelectionMustNameOneLayer)             // a primitive layer refused; an unknown layer id refused
TEST(StageRegistry, RedeclaringWithNewCutoffsIsStaleEqualIsNot)   // same rule parameters: no staleness; changed cutoffs: stale
```

- [ ] **Step 2: Run them to verify they fail** — Expected: compile errors.

- [ ] **Step 3: Implement** definition, record and registry checks.

- [ ] **Step 4: Run the suite** — Expected: all pass.

- [ ] **Step 5: Docs** — SDS `04-workspace.md` 4.2 (the two methods, exclusivity) and 4.3 (record version 3, keys); requirements: add UR-STG-14 after UR-STG-13 (:1394) — "A stage shall be able to **select the objects of one layer and run a rule over them** in place of a pipeline: the selection as an object query naming the layer, the rule by catalog name with its parameters. Such a stage annotates that layer only, writes nothing, reads no raster and has no restriction; the declaration is part of its record, so other parameters are a changed stage and mark it and its dependents stale; a rule's parameters that name a layer or a stage must be declared as reads or dependencies, else the run is refused naming both. *Acceptance:* the record round-trips (`tests/workspace/test_stage_definition.cpp`); mixed declarations are refused (`test_stage_registry.cpp`); redeclaring with other parameters marks the stage stale; the run annotates exactly the selected objects and goes stale with the layer's producer (`test_object_stage.cpp`)." Version header 0.28 (draft), date, a "Changes in 0.28" paragraph naming UR-STG-14, UR-CLS-1 and the UR-EXE-10 amendment with the two counter keys `objectsAnnotated`, `objectsSkipped` (0 for a pipeline or import stage).

- [ ] **Step 6: Commit** — `git commit -m "feat(workspace): a StageDefinition may select objects and name an object rule; stage record version 3"`

### Task 4: The runner's object path

**Files:**
- Create: `src/workspace/detail/rule_context.hpp`/`.cpp` (the runner's `RuleContext`, `LabelResolver`, `StageDeclarationView`, `AnnotationStoreView` implementations over `Store`, `LayerRegistry`, `StageRegistry`, `VocabularyRegistry`).
- Modify: `src/workspace/stage_runner.cpp` (`prepare()` :240 gains the object branch before the pipeline build: resolve the rule through `OperationCatalog::createRule`, build the context, check the selection's layer and labels, `rule.validate(context, view)`, hold the rule in `Prepared`; `execute()` :943 dispatches `runObjects(prepared)` beside `runImport`; `countersJson()` :687 adds `objectsAnnotated`, `objectsSkipped`; `resetCounters`; failure/cancelled texts unchanged), `include/slideio/processor/workspace/stage_runner.hpp` (accessors after `featuresSkipped()` :352: `int64_t objectsAnnotated() const noexcept; int64_t objectsSkipped() const noexcept;`; class comment), `include/slideio/processor/run/slide_run_result.hpp` (`stageObjectsAnnotated(int32_t)`, `stageObjectsSkipped(int32_t)` after `stageFeaturesSkipped` :238; `addStage` :275 gains two trailing `int64_t`), `src/run/slide_run.cpp` (:313-319).
- Test: `tests/workspace/test_object_stage.cpp` (new, added to `tests/workspace/CMakeLists.txt` after `test_import_stage.cpp` :24), `tests/run/test_slide_run.cpp`.

**Interfaces:**
- Consumes: Task 2's interfaces; Task 3's definition accessors.
- Produces: `runObjects`: `prepare(context, selection)`; `cursor = store.objects().query(selection with visibility CompletedOnly)`; per record `apply(context.view(record), *notes)`, `++annotated` or `++skipped`; `cancel.throwIfCancelled()` every `notes->batchSizeAnnotations()` objects and at the end; progress `onProgress(name, visited/total, visited, total)` at the same cadence (`total` from `count(selection)` before the pass); `notes->flush()`. Counters JSON keys `objectsAnnotated`, `objectsSkipped`. The runner's `LabelResolver::add` registers a workspace-local label through `detail::registerImportedLabel` and increments the runner's `registered` counter (`labelsRegistered`), so a rule's new classes are counted as an import's are; `labels().find` returns `LabelId{}` (invalid) when absent. A test rule `object.test.flag` (label parameter; `apply` asserts the label on every object with `centroid.x` above a `threshold` parameter, else skips) registered by the test binary through `registerRuleFactory`, used until Task 6 brings the real rule.

Fixture: as `tests/workspace/test_import_stage.cpp:92-120`: a 600x600 blob slide, a `cells` layer, nine squares imported from GeoJSON with `"measurements.score"` properties `[0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8, 0.9]` through an import stage named `import`; the object stage `flag` selects `ObjectQuery().layer(cells)`.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(ObjectStage, RunsTheRuleOverTheSelectionAndCounts)          // threshold 0.45 by score: 5 labelled, 4 skipped; objectsAnnotated()==5, objectsSkipped()==4; status Complete; counters JSON holds both keys
TEST(ObjectStage, RerunDiscardsTheEarlierAnnotationsAndKeepsTheObjects)  // redeclare threshold 0.85: labels on 1 object only; 9 objects still there
TEST(ObjectStage, GoesStaleWhenTheLayersProducerReruns)           // re-run `import`: flag is stale; dependsOn(import) implied through the selection's layer
TEST(ObjectStage, ACancelledTokenBeforeTheRunChangesNothing)      // CancelledError, status Pending, no assertion, no label registered
TEST(ObjectStage, CancellationDuringThePassLeavesCancelled)       // a progress observer cancelling at the first report: status Cancelled, annotations discarded, outcome "cancelled"
TEST(ObjectStage, ARuleNamingAnUndeclaredStageIsRefusedAtTheGate) // the test rule's optional "source" parameter naming a stage not in dependsOn: `stage "flag" cannot run: parameter 'source' names stage "x", which the stage does not declare with dependsOn`
TEST(ObjectStage, UnknownLabelInSelectionIsRefusedAtTheGate)      // selection .label(LabelId{999}): refused naming the label id
TEST(ObjectStage, ProgressReportsVisitedOverTotal)                // last report (name, 1.0, 9, 9)
TEST(SlideRun, ObjectStageCountersAppearOnTheResult)              // a pipeline file with import + object stage: stageObjectsAnnotated(1)==5, stageObjectsSkipped(1)==4, both 0 for the import stage; index out of range throws
```

- [ ] **Step 2: Run them to verify they fail** — Expected: compile errors on the counters, then `prepare()` refusing the stage as having an empty pipeline.

- [ ] **Step 3: Implement** the context, the gate branch, `runObjects`, the counters and the run-result fields.

- [ ] **Step 4: Run the suite** — Expected: all pass (the pipeline-file reader in `src/run/pipeline_file.cpp` must accept an object stage's record: check `test_pipeline_file.cpp` and extend the reader if it refuses `"pipeline": null` without an import).

- [ ] **Step 5: Docs** — SDS `04-workspace.md` 4.4 (new subsection "Object stages (UR-STG-14)": the gate, the pass, the counters, the context), 4.5 (staleness of an object stage), `09-run.md` 9.4 (the two fields), `03-storage.md` 3.7 (note the asserting stage kind); UR-EXE-10 amended (keys list gains `objectsAnnotated`, `objectsSkipped`; the sentence on zeros becomes: `objectsImported` and `featuresSkipped` are 0 for a stage with a pipeline or an object rule, `labelsRegistered` is 0 for a stage with a pipeline, `objectsAnnotated` and `objectsSkipped` are 0 for a stage with a pipeline or an import); `docs/traceability.md` rows for `tests/workspace/test_object_stage.cpp` (UR-STG-14, UR-EXE-10) and the extended `test_slide_run.cpp` row.

- [ ] **Step 6: Commit** — `git commit -m "feat(workspace): StageRunner runs an object stage: gate, prepare, one pass of the rule, counters on the runner and SlideRunResult"`

### Task 5: Pipeline file carries an object stage

**Files:**
- Modify: `src/run/pipeline_file.cpp` and `include/slideio/processor/run/pipeline_file.hpp` (the per-stage JSON: `"selectsObjects"` and `"objectRule"` beside `"import"`, the reader building `selectsObjects`/`objectRule` from them), `docs/superpowers/specs/sds/09-run.md` 9.2.
- Test: `tests/run/test_pipeline_file.cpp`.

Skip this task if Task 4 Step 4 showed the pipeline file already round-trips an object stage through the stage record; then fold its test into Task 4 and say so in the ledger.

- [ ] **Step 1: Write the failing tests** — `TEST(PipelineFile, ObjectStageRoundTrips)` (a file with an object stage parses to a definition with `hasObjectRule()`, the selection's layer by name, the parameters equal); `TEST(PipelineFile, ObjectStageWithAPipelineIsRefused)` naming the stage.
- [ ] **Step 2: Run to verify they fail.**
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run the suite** — Expected: all pass.
- [ ] **Step 5: Commit** — `git commit -m "feat(run): a pipeline file declares an object stage by selection and rule"`

### Task 6: `object.threshold_classes`

**Files:**
- Create: `src/workspace/rules/threshold_classes.cpp`, `src/workspace/rules/builtin_rules.hpp`/`.cpp` (`registerBuiltinRules()`, called from a static initialiser as `algorithm/detail/builtin_factory.cpp` does for operations, and idempotent), added to `src/workspace/CMakeLists.txt`.
- Modify: `tests/workspace/test_object_stage.cpp` (the real rule replaces the test rule in the fixture; keep the test rule for the gate tests), `tests/algorithm/test_declarations_oracle.cpp` (the oracle iterates `ruleCount()/ruleNameAt()` too and drives `createRule` with the recorder bag, so a key the rule reads but does not declare fails the test).
- Test: `tests/workspace/test_object_stage.cpp`, `tests/algorithm/test_declarations_oracle.cpp`.

**Interfaces:**
- Produces: rule `object.threshold_classes` with descriptors `measurement` (string, required), `cutoffs` (doubleArray, required), `classes` (stringArray, required), `missing` (string, default `"skip"`), `source` (string, default `""`); description "Bins a measurement by ascending cut-offs and asserts the bin's class label and the bin index as `class`."; correctness reference "Analytic: bin k holds cutoffs[k-1] <= v < cutoffs[k]".
  `validate`: cut-offs ascending, finite, at least one; `classes.size() == cutoffs.size() + 1`; no duplicate class; `missing` is `"skip"` or one of the classes; `source` empty or `dependsOnStage(source)` and `stageNamed(source)` valid; each class name non-empty. Refusals `object.threshold_classes: ...` naming the key.
  `prepare`: for each class `labels().find` else `labels().add` (counted in the stage's `labelsRegistered` through the context, so UR-EXE-10's key keeps its meaning); resolve `source` to a `StageId`.
  `apply`: value = `source` empty ? `view.measurement(measurement, v)` : `view.assertedMeasurement(measurement, sourceStage, v)`; absent → `missing == "skip"` ? return false : bin = index of `missing`'s class; else bin by `std::upper_bound(cutoffs, v)`; `assertLabel(id, classLabel[bin])`, `assertMeasurement(id, "class", bin, Dimensionless)`; return true.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(ThresholdClasses, BinsAndAssertsLabelAndClass)   // cutoffs {0.35, 0.65}, classes {"low","mid","high"} on the nine scores: low 3, mid 3, high 3; each object's asserted "class" is its bin; labels registered as workspace-local
TEST(ThresholdClasses, ValueOnACutoffGoesUp)          // score 0.4 with cutoffs {0.4}: bin 1
TEST(ThresholdClasses, MissingSkipsAndCounts)         // an object without `score`: no label, no class, objectsSkipped()==1
TEST(ThresholdClasses, MissingAssignsTheNamedClass)   // missing "low": labelled low, class 0
TEST(ThresholdClasses, SourceReadsTheNamedStagesAssertion)  // a measure stage (or a second object stage) asserts `score2`; source names it and dependsOn holds it: bins by the asserted value; without dependsOn: gate refusal naming 'source'
TEST(ThresholdClasses, ProducerValueIsNotReadThroughSource)  // source set, the producer has `score` but the source stage asserted none: counted missing
TEST(ThresholdClasses, ValidateRefusals)              // unsorted cutoffs; classes count mismatch; duplicate class; missing naming no class; NaN cut-off; empty class name: each InvalidArgumentError with "object.threshold_classes" and the key
TEST(ThresholdClasses, RefusedRunRegistersNoLabel)    // validate failure at the gate: vocabulary count unchanged
TEST(ThresholdClasses, DescribedInTheCatalog)         // describe("object.threshold_classes") holds "kind":"objectRule" and the five parameter names, classes as {"type":"array","items":{"type":"string"}}
TEST(DeclarationsOracle, EveryBuiltinRuleDeclaresWhatItReads)
```

- [ ] **Step 2: Run them to verify they fail** — Expected: `createRule` unknown name.

- [ ] **Step 3: Implement** the rule and its factory; register at load.

- [ ] **Step 4: Run the suite** — Expected: all pass.

- [ ] **Step 5: Docs** — requirements: UR-CLS-1 in a new "## 9b. Classification and scoring" section after 9a (:1247): "The library shall **classify the objects of a layer by a measurement**: ascending cut-offs and one class per bin, asserting the class as a label and the bin index as a measurement, reading the producer's value or the value a named stage asserted, with a declared handling of objects that lack it. *Acceptance:* nine objects of known values land in the bins the cut-offs say, a value on a cut-off in the upper bin; a missing value is skipped and counted or takes the named class; an undeclared source is refused before the run; a refused run registers no label (`tests/workspace/test_object_stage.cpp`)." SDS `06-algorithm.md`: new "6.11 Object rules" with the rule's table (spec §6.1 and cell-detection §6) and the oracle; `06-algorithm.md` 6.10 notes the catalog of rules is separate from the thirty-four operations; `docs/traceability.md` rows (UR-CLS-1, UR-ALG-9 for the oracle).

- [ ] **Step 6: Commit** — `git commit -m "feat(rules): object.threshold_classes bins a measurement into classes; the declarations oracle covers rules"`

### Task 7: Docs closure and the roadmap

**Files:**
- Modify: `docs/requirements.md` ("Changes in 0.28" complete; §17 resolved table gets a row "Object rules in the catalog" recording that rules share the catalog and its `describe()` but not `count()`), `docs/roadmap-mcp.md` (1.6 marked *Done (library, threshold rule)*; 1.8 notes the score rule follows in plan 3), `docs/superpowers/specs/sds/README.md` or 00-conventions if they index sections, `README.md` of the library (the features list, one line on object stages).
- Test: none (docs); run the suite once more after a rebase on `main` if `main` moved.

- [ ] **Step 1: Make the edits.**
- [ ] **Step 2: `git diff --stat` shows docs only; `grep -n "UR-STG-14\|UR-CLS-1" docs/traceability.md` finds every new test file's row.**
- [ ] **Step 3: Commit** — `git commit -m "docs: requirements 0.28 (UR-STG-14, UR-CLS-1, UR-EXE-10), SDS and roadmap for object stages"`

## Self-review notes

- Spec coverage (§6.1): interface ✓ T2; catalog ✓ T2; `StringArray` ✓ T1; definition and record ✓ T3; runner path, counters, progress, cancellation ✓ T4; staleness through `readsLayer`/`dependsOn` and the gate's declaration check ✓ T4 (test `ARuleNamingAnUndeclaredStageIsRefusedAtTheGate`), T6 (`source`); `threshold_classes` with `source` and run-time registration ✓ T6; `stageRule` on the context ✓ T2/T4 (used by plan 3); requirements and SDS ✓ T3, T4, T6, T7.
- Not in this plan, by the spec's order of work: `AnchorInside`, aggregates, integrated intensity (plan 2), `object.score` (plan 3), bindings (plan 4).
- Type consistency: `ObjectRulePtr` is `std::unique_ptr<ObjectRule>`; `RuleContext::objects()` returns a non-const `ObjectSource&`; `validate(const RuleContext&, const StageDeclarationView&)`; counters `objectsAnnotated`/`objectsSkipped` spelled the same in the runner, the JSON, `SlideRunResult` and UR-EXE-10.
