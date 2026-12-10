# Object Refinement Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A catalog operation `segment.refine_objects` that revisits the objects of an earlier stage, chosen by `ObjectQuery`, and replaces each selected object by what a caller-written chain of catalog operations segments inside it (removed, replaced or split), with derived-from edges to the raw objects and identical results at every tile size.

**Architecture:** Three framework extensions carry it: a layer read as a raster through a query (core filtered source, stage definition, stage record, runner), provenance tags on emitted objects (context, seam merger, finishing sink, per-run edge buffer, runner layer-kind gate), and `BlockChain`, which evaluates a chain of catalog operations on an in-memory block as its own level. Two small additions make the driving example expressible: the opt-in `PlaneMean` measurement kind and `pixel.distance_weight`. The operation itself reads the raw layer's anchor raster, decides per raw object from the selection rasters, runs the action's chain on a block holding only that object, consumes the segmenter's label plane as pieces, applies absorption and the neck test, and emits pieces through the shared tracer with tile-invariant join keys.

**Tech Stack:** C++17, CMake, gtest (`./build.sh`, `./run-tests.sh -R '<regex>'`, one suite at a time), RapidJSON for records and parameters, SQLite store.

**Spec:** `docs/superpowers/specs/2026-12-10-object-refinement-design.md` (sections cited as §n).

## Global Constraints

- Branch `feat/object-refinement` from `main` (b0fa110). Every task ends in a commit on it; nothing is pushed by this plan.
- Every source file starts with a `// Requirements: ...` line; new files cite `UR-SEG-11`, and existing files gain it where they change for this feature.
- Public headers are Doxygen-documented in the style of `segment.hpp` (`@brief`, `@param`, `@return`, `@throws`, `@par Thread-safety`, `@par Requirements`).
- Error messages name the operation, the parameter or binding, and the value, as the catalog does (`"segment.watershed: parameter 'auxiliaryName' names no bound raster"`).
- Tile invariance is the contract (UR-SEG-3): every tile-dependent decision is refused at validation or proven in §6.5; the three tile sizes 64, 100, 257 against a single tile are the evidence, as in `tests/algorithm/test_watershed.cpp:352`.
- Builds must stay warning-free on MSVC, GCC and Clang (CI runs `-Werror`).
- No existing stored record, measurement output or catalog figure changes unless a task says it does (`PlaneMean` is opt-in; records without a query are byte-identical).
- Run one test suite at a time; never two `./run-tests.sh` at once.

## Review Focus

1. A query-bound raster whose `atLeast` names a measurement no stage ever recorded: the stage must run and select nothing, not fail. Test in Task 14 (`WorkspaceRefine.UnknownMeasurementSelectsNothing`).
2. A selected raw object whose chain labels nothing (an empty label plane, a threshold too strict): the object is removed with no edge, and the run counts it. Test in Task 11 (`RefineObjects.ChainLabellingNothingRemoves`).
3. Two selections naming the same object: the first action wins, exactly once, in every tile holding the object. Test in Task 11 (`RefineObjects.FirstMatchingActionWins`) and Task 13's invariance fixture carries an object in both selections.
4. An oversize object under `"Keep"` that spans a seam: it must leave as one object at every tile size, keyed by its anchor. Test in Task 13 (`RefineObjects.OversizeKeptLeavesAsOneObject`).
5. A refined layer larger than one `EdgeWriter` batch: every edge must commit, none rolled back by a pending endpoint. Test in Task 9 (`StageRunner.TaggedRunEdgesBeyondOneBatchCommit`).

---

### Task 1: `makeFilteredObjectSource` in core

**Files:**
- Create: `src/core/filtered_object_source.cpp`
- Modify: `include/slideio/processor/core/flow.hpp` (after `makeLayerRasterSource`, :406), `src/core/CMakeLists.txt` (add the source), `src/reporting/label_mask.cpp:57-117` (`QueryObjects` delegates), `include/slideio/processor/core/object_query.hpp` (the comment at the setters naming `QueryObjects::merge()` now names `makeFilteredObjectSource`)
- Test: `tests/core/test_filtered_object_source.cpp` (add to `tests/core/CMakeLists.txt:3-23`, alphabetical)

**Interfaces:**
- Consumes: `ObjectSource` (`flow.hpp:237`), `ObjectQuery` getters, `FakeObjectSource` (`tests/core/fake_object_source.hpp`: `FakeObjectSource(std::vector<ObjectRecord>)`, `lastQuery()`, `rec(layer, x, y, s, label)`).
- Produces: `SLIDEIO_PROCESSOR_DATA_EXPORTS std::shared_ptr<ObjectSource> makeFilteredObjectSource(ObjectSource& inner, const ObjectQuery& filter);` Throws `InvalidArgumentError` when `!filter.hasLayer()` or `filter.hasLimit()`. The returned source's `query(tile)` and `count(tile)` forward to `inner` the merge of `filter` and `tile` exactly as `QueryObjects::merge` at `label_mask.cpp:84-113` does today (filter's layer, stage, polygon, label, label filter, attachment, bounds and visibility; the tile's rectangle intersected with the filter's; an empty intersection yields an empty cursor / 0). `get(id, out)` forwards to `inner.get`. `inner` is borrowed and must outlive the source.

- [ ] **Step 1: Write the failing tests**

```cpp
// tests/core/test_filtered_object_source.cpp
TEST(FilteredObjectSource, CopiesEveryFilterAndIntersectsTheRectangle) {
  FakeObjectSource inner({rec(3, 0, 0, 4), rec(3, 100, 100, 4)});
  ObjectQuery filter; filter.layer(LayerId(3)).measurementAtLeast("area", 10.0)
      .measurementAtMost("compactness", 0.7).labelFilter(LabelFilter::LabelledOnly)
      .attachment(AttachmentFilter::UnattachedOnly).intersecting(Rect64{0, 0, 50, 50});
  auto source = makeFilteredObjectSource(inner, filter);
  ObjectQuery tile; tile.layer(LayerId(9)).intersecting(Rect64{40, 40, 100, 100}).visibility(StageVisibility::IncludeInFlight);
  source->query(tile);
  const ObjectQuery& seen = inner.lastQuery();
  EXPECT_EQ(seen.layerValue(), LayerId(3));
  EXPECT_EQ(seen.intersectingValue(), (Rect64{40, 40, 10, 10}));
  EXPECT_EQ(seen.measurementBoundCount(), 2);
  EXPECT_EQ(seen.labelFilterValue(), LabelFilter::LabelledOnly);
  EXPECT_EQ(seen.attachmentValue(), AttachmentFilter::UnattachedOnly);
  EXPECT_EQ(seen.visibilityValue(), StageVisibility::CompletedOnly);
}
TEST(FilteredObjectSource, DisjointRectanglesYieldNothing)  // count(tile) == 0 and query(tile) yields no record; inner.lastQuery() untouched
TEST(FilteredObjectSource, TileWithoutRectangleKeepsTheFilterRectangle)
TEST(FilteredObjectSource, RefusesLimitAndMissingLayer)     // both InvalidArgumentError, message contains "limit" / "layer"
TEST(FilteredObjectSource, GetForwardsToInner)
```

- [ ] **Step 2: Run them to verify they fail**

Run: `./build.sh && ./run-tests.sh -R 'FilteredObjectSource\.'`
Expected: build error, `makeFilteredObjectSource` undeclared.

- [ ] **Step 3: Declare and implement `makeFilteredObjectSource`**

In `flow.hpp` after `makeLayerRasterSource`, documented. In `src/core/filtered_object_source.cpp`: an anonymous-namespace `FilteredObjectSource final : public ObjectSource` with `ObjectSource* inner_`, `ObjectQuery filter_`, a `bool merge(const ObjectQuery& tile, ObjectQuery& out) const` moved verbatim from `label_mask.cpp:84-113`, and an `EmptyCursor` (moved from `label_mask.cpp:18-24`).

- [ ] **Step 4: Make reporting's `QueryObjects` delegate**

`QueryObjects` keeps `ValueCursor` and its constructor; it holds `std::shared_ptr<ObjectSource> filtered_ = makeFilteredObjectSource(store.objects(), query)` and its `query(tile)` returns `ValueCursor(filtered_->query(tile), ...)`, `count(tile)` returns `filtered_->count(tile)`. Delete its `merge` and the local `EmptyCursor`.

- [ ] **Step 5: Run core and reporting suites**

Run: `./run-tests.sh -R 'FilteredObjectSource\.'` then `./run-tests.sh -R 'LabelMask'`
Expected: PASS, every existing label-mask test unchanged.

- [ ] **Step 6: Commit**

```bash
git add include/slideio/processor/core/flow.hpp include/slideio/processor/core/object_query.hpp src/core/filtered_object_source.cpp src/core/CMakeLists.txt src/reporting/label_mask.cpp tests/core/test_filtered_object_source.cpp tests/core/CMakeLists.txt
git commit -m "feat(core): makeFilteredObjectSource merges a query into every tile query; reporting's label mask delegates to it"
```

---

### Task 2: `StageDefinition::readsLayerAsRaster` with a query

**Files:**
- Modify: `include/slideio/processor/workspace/stage_definition.hpp:191` (overload), `:358-391` (accessor), `src/workspace/stage_definition.cpp:42-89` (`Impl::LayerRaster`), `:151-157`, `:222-237`
- Modify: `src/workspace/detail/stage_record.hpp` (declare `canonicalQueryText`), `src/workspace/detail/stage_record.cpp` (define it; `declarationOf` :128-157 and `sameDeclaration` :356-371 use it)
- Test: `tests/workspace/test_stage_definition.cpp`

**Interfaces:**
- Produces:
  - `StageDefinition& readsLayerAsRaster(const char* bindingName, const ObjectQuery& query, LayerRasterContent content);` Throws `InvalidArgumentError` naming the binding when `!query.hasLayer()`, when `query.hasLimit()`, or when `query.visibilityValue() == StageVisibility::IncludeInFlight`. The existing three-argument overload becomes `readsLayerAsRaster(name, ObjectQuery().layer(layer), content)`.
  - `const ObjectQuery& rasterQueryAt(int32_t index) const;` beside `rasterLayerAt` (which returns `rasterQueryAt(i).layerValue()`).
  - `SLIDEIO_PROCESSOR_ENGINE_TEST_EXPORTS std::string detail::canonicalQueryText(const ObjectQuery& query);` in `stage_record.hpp`: a deterministic text of every filter (stage id, label id, label filter, attachment, rectangle, polygon vertices and predicate, bounds sorted by (name, isLowerBound, value)); the layer is excluded. `Impl::LayerRaster::operator==` compares binding, content and this text; `declarationOf` stores it in the tuple in place of the layer id plus the layer id.

- [ ] **Step 1: Write the failing tests** (in `test_stage_definition.cpp`, using `Fixture f` and `fullDefinition(f)` at :60)

```cpp
TEST(StageDefinition, LayerRasterQueryIsKeptAndReadBack) {
  Fixture f; StageDefinition def("s");
  ObjectQuery q; q.layer(f.nuclei).measurementAtMost("compactness", 0.7).measurementAtLeast("area", 40.0);
  def.readsLayerAsRaster("clumps", q, LayerRasterContent::ObjectAnchor);
  ASSERT_EQ(def.rasterLayerCount(), 1);
  EXPECT_EQ(def.rasterLayerAt(0), f.nuclei);
  EXPECT_EQ(def.rasterQueryAt(0).measurementBoundCount(), 2);
  EXPECT_EQ(def.readLayerCount(), 1);   // the implied read, as today
}
TEST(StageDefinition, LayerRasterQueryRefusesLimitInFlightAndNoLayer)   // three InvalidArgumentError, each message contains "clumps"
TEST(StageDefinition, PlainLayerRasterIsTheUnfilteredQuery)            // rasterQueryAt(0).isUnfiltered() is false only by layer: hasLayer() true, measurementBoundCount() 0
TEST(StageRecord, SameDeclarationSeesTheQuery) {
  // two definitions equal but for one bound's value → !sameDeclaration; bounds in different order → sameDeclaration
}
```

- [ ] **Step 2: Run to verify failure**

Run: `./build.sh && ./run-tests.sh -R 'workspace\.StageDefinition\.LayerRasterQuery|workspace\.StageRecord\.SameDeclarationSeesTheQuery'`
Expected: build error on the overload.

- [ ] **Step 3: Implement the overload, the accessor, `canonicalQueryText`, and the equality**

`Impl::LayerRaster` gains `ObjectQuery query;` (the `layer` field is dropped; `layer()` reads `query.layerValue()`). `addBinding`'s "exact repeat is a no-op" rule compares with the new `operator==`.

- [ ] **Step 4: Run the workspace suite**

Run: `./run-tests.sh -R 'workspace\.StageDefinition|workspace\.StageRecord|workspace\.StageRegistry|workspace\.CoarseToFine'`
Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add include/slideio/processor/workspace/stage_definition.hpp src/workspace/stage_definition.cpp src/workspace/detail/stage_record.hpp src/workspace/detail/stage_record.cpp tests/workspace/test_stage_definition.cpp
git commit -m "feat(workspace): readsLayerAsRaster takes an ObjectQuery; sameDeclaration compares it"
```

---

### Task 3: The stage record's `query` key

**Files:**
- Modify: `src/workspace/detail/stage_record.hpp:41` area (signatures), `src/workspace/detail/stage_record.cpp:161-272` (writer), `:274-354` (parser), `src/workspace/stage_registry.cpp:420,579` (callers), `tests/workspace/test_stage_definition.cpp` (existing calls `detail::stageRecordJson(def, f.store->layers(), f.store->rasters())` become `detail::stageRecordJson(def, *f.store)`)
- Test: `tests/workspace/test_stage_definition.cpp`

**Interfaces:**
- Produces: `std::string stageRecordJson(const StageDefinition&, const Store&);` and `StageDefinition stageFromRecord(const char* json, const Store&);` replacing the `(LayerRegistry&, RasterRegistry&)` forms. Names resolve through `store.layers()`, `store.rasters()`, `store.vocabulary()` (`VocabularyRegistry::find/name`, `vocabulary_registry.hpp:88,98`) and `store.stageStates()` (`StageStateReader::find/name`, `stage_state_reader.hpp:65,76`).
- Record spelling, per `readsLayersAsRaster` entry, written only when the query has any filter beyond the layer (§5.1):

```json
"query": { "stage": "nuclei_raw" | absent, "label": "tumour" | absent,
           "labelFilter": "Any"|"LabelledOnly"|"UnlabelledOnly" (absent when Any),
           "attachment": "Any"|"AttachedOnly"|"UnattachedOnly" (absent when Any),
           "intersecting": [x, y, w, h] | absent,
           "within": { "predicate": "Intersects"|"ContainedBy", "rings": [ {"hole": false, "points": [[x,y],...]}, ... ] } | absent,
           "atLeast": { "area": 40.0 } (absent when empty), "atMost": { "compactness": 0.7 } (absent when empty) }
```

`stageRecordVersion` stays 1. A `query` whose stage or label name the store does not hold is an `InvalidArgumentError` on load, as an unknown layer is (`stage_record.cpp:103-109`).

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(StageRecord, QueryRoundTripsEveryFilter)   // stage (a declared stage of the fixture), label (declared in vocabulary), both filters, rectangle, a two-ring polygon with ContainedBy, two bounds; stageFromRecord gives sameDeclaration true and rasterQueryAt(0) getters equal
TEST(StageRecord, RecordWithoutQueryIsByteIdenticalToBefore)   // fullDefinition(f)'s record contains no "query" substring; equals the literal the existing RoundTripsEveryField test expects
TEST(StageRecord, UnknownStageNameInQueryIsInvalidArgument)
```

- [ ] **Step 2: Run to verify failure**

Run: `./build.sh && ./run-tests.sh -R 'workspace\.StageRecord\.'`
Expected: build errors on the new signatures, then the three tests fail.

- [ ] **Step 3: Implement writer and parser**

Writer: after `"content"` at `:197-209`, `writeQuery(writer, query, store)`. Parser: at `:307-319`, `readQuery(value, layer, store)` builds the `ObjectQuery` and calls the new overload. Share the polygon spelling with `PipelineSpec` (`src/pipeline/pipeline_spec.cpp:220` reads `"polygon"` rings the same way; copy its ring reader rather than call it, the modules are separate).

- [ ] **Step 4: Run the workspace suite**

Run: `./run-tests.sh -R 'workspace\.'`
Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add src/workspace/detail/stage_record.hpp src/workspace/detail/stage_record.cpp src/workspace/stage_registry.cpp tests/workspace/test_stage_definition.cpp
git commit -m "feat(workspace): the stage record carries a layer raster's query by name"
```

---

### Task 4: `StageRunner` builds query-bound rasters

**Files:**
- Modify: `src/workspace/stage_runner.cpp:147-153` (`Prepared` gains `std::vector<std::shared_ptr<ObjectSource>> filtered;` declared before `sources`), `:176-179`
- Test: `tests/workspace/test_stage_runner.cpp` (helpers `Fixture`, `blobStage`, `probeChain`, `aux_probe.hpp`)

**Interfaces:**
- Consumes: Task 1's `makeFilteredObjectSource`, Task 2's `rasterQueryAt`.
- Produces: for binding `i`, when `rasterQueryAt(i)` has any filter beyond the layer, the source is `makeLayerRasterSource(*filtered[i], layer, content)` over `filtered[i] = makeFilteredObjectSource(store.objects(), rasterQueryAt(i))`; otherwise as today.

- [ ] **Step 1: Write the failing test**

```cpp
TEST(StageRunner, LayerAsRasterThroughAQuerySelectsByMeasurement) {
  // blobStage("nuclei", f.nuclei) run first (its objects carry "area").
  // Read f.nuclei twice as Membership through probeChain: binding "all" (plain) and binding "big"
  // (ObjectQuery().layer(f.nuclei).measurementAtLeast("area", <above the median blob area>)).
  // Assert: status Complete; the probe's recorded foreground pixel count for "big" is > 0 and < that of "all".
}
```

(`aux_probe` records tiles today; extend `tests/workspace/support/aux_probe.hpp/.cpp` with `auxProbeForeground(binding)`: the count of nonzero plane-0 samples it saw.)

- [ ] **Step 2: Run to verify failure**

Run: `./build.sh && ./run-tests.sh -R 'workspace\.StageRunner\.LayerAsRasterThroughAQuery'`
Expected: FAIL, both counts equal.

- [ ] **Step 3: Implement in `prepare()`**

- [ ] **Step 4: Run** `./run-tests.sh -R 'workspace\.StageRunner'` Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add src/workspace/stage_runner.cpp tests/workspace/test_stage_runner.cpp tests/workspace/support/aux_probe.hpp tests/workspace/support/aux_probe.cpp
git commit -m "feat(workspace): StageRunner rasterises a query-bound layer read through a filtered object source"
```

---

### Task 5: The `PlaneMean` measurement kind

**Files:**
- Modify: `include/slideio/processor/algorithm/measure/measure.hpp:36-48` (enumerator `PlaneMean` after `Shape`; `count()` doc "0 to 10"), `src/algorithm/detail/measurement_kinds.hpp:17-25` (spelling `"PlaneMean"`, assert names `PlaneMean`), `src/algorithm/measure/measure.cpp:56-62` (`standard()` and `geometryOnly()` exclude it), `src/algorithm/detail/measurement_finish.hpp/.cpp` (`planeMean_` member; `finish()` removes `plane.*` names when unselected, after :303-317), `include/slideio/processor/pipeline/standard_measurements.hpp:51` doc and `src/pipeline/standard_measurements.cpp:44` (a partial with `channel < 0` sets only `plane.<-channel-1>.mean`, unit `MeasurementUnit::Intensity`), `src/algorithm/detail/region_emit.hpp:39` and `.cpp:73-160` (`emitRegions` gains a trailing `const BlockView* planeMeanInput = nullptr`: when not null, one extra partial per plane of it with `channel = -(plane + 1)`), `src/algorithm/segment/connected_components.cpp:185`, `watershed.cpp:348`, `multiresolution.cpp:678` (pass `&context.input()` when `measurements.contains(MeasurementKind::PlaneMean)`), `src/algorithm/segment/contours.cpp:235` and `tissue_detect.cpp:418` (pass nothing; they take no selection, builder confirms)
- Test: `tests/algorithm/test_measurement_finish.cpp`, `tests/algorithm/test_watershed.cpp`, `tests/pipeline/test_seam_run.cpp` or the watershed invariance test

**Interfaces:**
- Produces: `MeasurementKind::PlaneMean`, spelling `PlaneMean`, names `plane.<i>.mean` for input plane `i` of the segmenter at the analysis level, NaN skipped; crosses seams through `IntensityPartial` with a negative `channel` and `detail::combinePartials` unchanged.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(MeasurementSelectionTest, PlaneMeanSpellingRoundTrips)      // "PlaneMean" parses and formats; standard() and geometryOnly() do not contain it
TEST(MeasurementFinish, PlaneMeanNamesAreRemovedWhenUnselected)  // a record with plane.0.mean through a plan without PlaneMean loses it; with PlaneMean keeps it
TEST(StandardMeasurements, NegativeChannelPartialSetsPlaneMeanOnly) // tests/pipeline/test_standard_measurements.cpp (create if absent): channel -1 → "plane.0.mean" == sum/count, no "plane.0.stddev"
TEST(Watershed, PlaneMeanMeasuresTheFloodedSurface)              // a Float32 scene whose plane 0 is a known constant inside each disc; measurements "Area,PlaneMean"; every object's plane.0.mean equals that constant; no intensity.* names
TEST(Watershed, PlaneMeanInvariantAcrossSeams)                   // same scene at tiles {64, 100, 257} vs 512: expectSameObjects
```

- [ ] **Step 2: Run to verify failure** — `./build.sh && ./run-tests.sh -R 'PlaneMean'` Expected: build error on the enumerator.

- [ ] **Step 3: Implement**, in the order listed under Files; `MeasurementPlan`'s constructor reads `selection.contains(MeasurementKind::PlaneMean)` into `planeMean_`.

- [ ] **Step 4: Run** `./run-tests.sh -R 'MeasurementSelectionTest|MeasurementFinish|StandardMeasurements|Watershed\.|ConnectedComponents|Multiresolution|Registry'` Expected: PASS; every pre-existing measurement test unchanged.

- [ ] **Step 5: Commit**

```bash
git add include/slideio/processor/algorithm/measure/measure.hpp src/algorithm/detail/measurement_kinds.hpp src/algorithm/measure/measure.cpp src/algorithm/detail/measurement_finish.hpp src/algorithm/detail/measurement_finish.cpp include/slideio/processor/pipeline/standard_measurements.hpp src/pipeline/standard_measurements.cpp src/algorithm/detail/region_emit.hpp src/algorithm/detail/region_emit.cpp src/algorithm/segment/connected_components.cpp src/algorithm/segment/watershed.cpp src/algorithm/segment/multiresolution.cpp tests/algorithm/test_measurement_finish.cpp tests/algorithm/test_watershed.cpp tests/pipeline/test_standard_measurements.cpp tests/pipeline/CMakeLists.txt
git commit -m "feat(measure): opt-in PlaneMean kind records plane.<i>.mean over a segmenter's input planes"
```

---

### Task 6: `pixel.distance_weight`

**Files:**
- Create: `src/algorithm/pixel/distance_weight.cpp`
- Modify: `include/slideio/processor/algorithm/pixel/filter.hpp:152` area (`makeDistanceWeight`), `src/algorithm/detail/builtin_operations.hpp` (`makeDistanceWeightFactory`), `src/algorithm/registry.cpp:79` area (`registerOne("pixel.distance_weight", ...)`), `src/algorithm/CMakeLists.txt`, `tests/algorithm/test_registry.cpp:85-98` (name list gains it)
- Test: `tests/algorithm/test_distance_weight.cpp` (add to `tests/algorithm/CMakeLists.txt`)

**Interfaces:**
- Produces: `SLIDEIO_PROCESSOR_ENGINE_EXPORTS OperationPtr makeDistanceWeight(int32_t maximumDistancePx);` by-name key `maximumDistancePx` (1 to 4096, default 64). PerChannel, `Halo::uniform(maximum)`, output `Float32`: `out = in * min(edt(foreground(in)), maximum)` where foreground is `value != 0 && !isnan(value)`; NaN input gives 0. Working set declared as `pixel.distance_transform`'s plus one float per pixel. Reuse the transform: factor `DistanceTransformOperation::transformPlane` (`distance_transform.cpp:122`) into a detail function `void exactDistance(const BlockView& in, int32_t plane, int32_t maximum, float* outPlane, int64_t outStride)` in `src/algorithm/detail/exact_distance.hpp/.cpp` used by both operations.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(DistanceWeight, EqualsPlaneTimesBruteForceDistance)   // random Byte and Float32 masks with values, maximum 8; compare with a brute-force EDT clamped at 8, tolerance 1e-5 relative
TEST(DistanceWeight, TiledEqualsSingleTile)               // tiles {64,100,257} vs 4096, as test_remove_large_objects.cpp:323
TEST(DistanceWeight, ParametersAndRefusals)               // by name: default 64; 0 and 4097 refused naming "maximumDistancePx"; factory metadata: PerChannel, halo uniform(maximum), outputType Float32
```

- [ ] **Step 2: Run to verify failure** — `./build.sh && ./run-tests.sh -R 'DistanceWeight'` Expected: build error.

- [ ] **Step 3: Implement**; `Registry.RegisteredAtLoad` gains `"pixel.distance_weight"`.

- [ ] **Step 4: Run** `./run-tests.sh -R 'DistanceWeight|DistanceTransform|Registry|WorkingSetPixel'` Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add src/algorithm/pixel/distance_weight.cpp src/algorithm/detail/exact_distance.hpp src/algorithm/detail/exact_distance.cpp src/algorithm/pixel/distance_transform.cpp include/slideio/processor/algorithm/pixel/filter.hpp src/algorithm/detail/builtin_operations.hpp src/algorithm/registry.cpp src/algorithm/CMakeLists.txt tests/algorithm/test_distance_weight.cpp tests/algorithm/test_registry.cpp tests/algorithm/CMakeLists.txt
git commit -m "feat(pixel): pixel.distance_weight multiplies a plane by the clamped distance transform of its foreground"
```

---

### Task 7: Provenance tags through context, merger and finishing

**Files:**
- Modify: `include/slideio/processor/pipeline/operation.hpp` (`ObjectFinishContext` :144-148 gains `int64_t provenance = -1; int64_t joinKey = 0;`; `emitSeamFragment` six-argument overload after :575; `void emitObject(const ObjectRecord& record, int64_t provenance);` beside `objectSink()`), `src/pipeline/detail/operation_context_state.hpp:19-21` (`SeamFragmentCallback` gains a trailing `int64_t provenance`), `src/pipeline/operation_context.cpp:162-183`, `src/pipeline/executor.cpp:530-534`, `include/slideio/processor/pipeline/seam_merger.hpp:158-159` (`addFragment` gains `int64_t provenance = -1`), `src/pipeline/detail/seam_merger_access.hpp:33-38` (`SeamFragment::provenance`), `src/pipeline/seam_merger.cpp` (a component's fragments must agree, else `InternalError` naming the join key; the emitted record carries the tag), `src/pipeline/detail/finishing_sink.hpp/.cpp`, `src/pipeline/detail/tile_evaluator.hpp/.cpp` (`TileObjectFilter` forwards the tag)
- Test: `tests/pipeline/test_object_finishing.cpp`, `tests/pipeline/test_seam_merger.cpp`, `tests/pipeline/test_operation.cpp`

**Interfaces:**
- Produces: `ObjectRecord` is unchanged (it is stored and part of the format). The tag travels beside it: `ObjectSink::emitTagged(const ObjectRecord&, int64_t provenance, int64_t joinKey)` is a new virtual on `ObjectSink` (`core/flow.hpp:36-63`) defaulting to `emit(record)`. `TileObjectFilter`, `FinishingSink` and the merger's emit call it; `FinishingSink` passes `provenance` and `joinKey` into the `ObjectFinishContext` it hands `finishObject`, and after a kept finish calls `target_.emitTagged(record, provenance, joinKey)`.
- `OperationContext::emitObject(record, provenance)` calls `objectSink()->emitTagged(record, provenance, 0)`; `InternalError` when there is no sink, as `emitSeamFragment` does.
- The five-argument `emitSeamFragment` forwards with provenance -1.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(OperationContextTest, EmitObjectPassesProvenanceToTheSink)          // a RecordingSink overriding emitTagged sees (record, 77, 0)
TEST(OperationContextTest, SeamFragmentOverloadsPassProvenanceMinusOne) // five-argument form → callback provenance -1; six-argument → 77
TEST(SeamMerger, MergedObjectCarriesItsFragmentsProvenance)             // two fragments with provenance 77 → sink.emitTagged sees 77
TEST(SeamMerger, DisagreeingProvenanceIsInternalError)                  // 77 and 78 under one key → InternalError whose message contains the key
TEST(ObjectFinishing, FinishContextSeesProvenanceAndJoinKey)            // a test producer records context.provenance and context.joinKey
```

- [ ] **Step 2: Run to verify failure** — `./build.sh && ./run-tests.sh -R 'OperationContextTest\.Emit|SeamMerger\..*Provenance|ObjectFinishing\.FinishContextSees'` Expected: build errors.

- [ ] **Step 3: Implement**, in the order under Files. `SeamMerger` keeps the provenance per component (first fragment's; a later fragment that differs throws at `add`).

- [ ] **Step 4: Run** `./run-tests.sh -R 'OperationContextTest|SeamMerger|FragmentMerge|SeamRun|SeamSpill|ObjectFinishing|Seg3'` Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add include/slideio/processor/core/flow.hpp include/slideio/processor/pipeline/operation.hpp include/slideio/processor/pipeline/seam_merger.hpp src/pipeline/detail/operation_context_state.hpp src/pipeline/operation_context.cpp src/pipeline/executor.cpp src/pipeline/detail/seam_merger_access.hpp src/pipeline/seam_merger.cpp src/pipeline/detail/finishing_sink.hpp src/pipeline/detail/finishing_sink.cpp src/pipeline/detail/tile_evaluator.hpp src/pipeline/detail/tile_evaluator.cpp tests/pipeline/test_object_finishing.cpp tests/pipeline/test_seam_merger.cpp tests/pipeline/test_operation.cpp
git commit -m "feat(pipeline): emitted objects and fragments carry a provenance tag to the finishing step"
```

---

### Task 8: Derived-from edges from the per-run buffer

**Files:**
- Modify: `include/slideio/processor/pipeline/operation.hpp:638` (`virtual const char* provenanceBinding() const;` default null, appended after `finishesObjects`), `include/slideio/processor/pipeline/pipeline.hpp:40` area (`Pipeline& auxiliaryRaster(const char* name, TileRasterSource* source, LayerId layer);`), `src/pipeline/detail/pipeline_impl.hpp:46` (auxiliaries carry a `LayerId`, invalid by default), `src/pipeline/pipeline.cpp:107-121`, `:195-218` (`runInto`), `src/pipeline/detail/operation_context_state.hpp` and `operation_context.cpp` (`LayerId auxiliaryLayer(const char* name) const noexcept;`), `src/pipeline/detail/run_plan.cpp` (validation resolves each producer's `provenanceBinding()` to a layer: unbound binding → `InvalidArgumentError` naming the operation and binding), `src/pipeline/executor.cpp:512-516` (the finishing sink is given the per-run buffer and the provenance layer)
- Test: `tests/pipeline/test_bindings.cpp`, `tests/pipeline/test_object_finishing.cpp`

**Interfaces:**
- Produces:
  - `OperationContext::auxiliaryLayer(name)`: the layer passed with the binding, or an invalid `LayerId`.
  - `Pipeline::runInto`: after `sink.flush()` and before `edgeSink->flush()`, for every buffered `(ObjectId stored, int64_t tag)` with `tag != -1`: `edgeSink->assertDerivedFrom(stored, ObjectId::fromAnchor(provenanceLayer, unpack(tag)))` where `unpack` is the inverse of `(y << 31) | x` (`core/ids.hpp:264`). The buffer is a `std::vector<std::pair<ObjectId, int64_t>>` on `Pipeline::Impl`, filled by `FinishingSink` under a mutex when a kept record's provenance is not -1 and an edge sink is bound, cleared at the start of every run, documented as outside the memory budget.
  - `int64_t Pipeline::provenanceEdgeCount() const noexcept;` the number asserted by the last run (for tests and `RunResult`).

- [ ] **Step 1: Write the failing tests** (a `CountingEdgeSink` recording `assertDerivedFrom` pairs; a test operation `test.tagging` in `tests/pipeline/test_support/test_operations.hpp` that emits one object per foreground run with provenance = a parameter, and declares `provenanceBinding()` = `"raw"`)

```cpp
TEST(Provenance, StoredTaggedObjectsGetOneEdgeEach)        // 3 objects tagged 5, 6, 7 → three assertDerivedFrom calls with ObjectId::fromAnchor(layer 4, unpack(tag)) after sink flush; untagged (-1) none
TEST(Provenance, EdgesAreAssertedAfterTheObjectFlush)      // the edge sink records that sink.flush() happened first (a shared flag)
TEST(Provenance, UnboundProvenanceBindingIsRefusedAtValidate)
TEST(Bindings, AuxiliaryRasterRecordsItsLayer)             // auxiliaryLayer("coarse") == LayerId(9); unknown name invalid
```

- [ ] **Step 2: Run to verify failure** — `./build.sh && ./run-tests.sh -R 'Provenance\.|Bindings\.AuxiliaryRasterRecords'` Expected: build errors.

- [ ] **Step 3: Implement**

- [ ] **Step 4: Run** `./run-tests.sh -R 'Provenance|Bindings|ObjectFinishing|Executor|Pipeline'` Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add include/slideio/processor/pipeline/operation.hpp include/slideio/processor/pipeline/pipeline.hpp src/pipeline/detail/pipeline_impl.hpp src/pipeline/pipeline.cpp src/pipeline/detail/operation_context_state.hpp src/pipeline/operation_context.cpp src/pipeline/detail/run_plan.cpp src/pipeline/executor.cpp src/pipeline/detail/finishing_sink.hpp src/pipeline/detail/finishing_sink.cpp tests/pipeline/test_bindings.cpp tests/pipeline/test_object_finishing.cpp tests/pipeline/test_support/test_operations.hpp tests/pipeline/test_support/test_operations.cpp
git commit -m "feat(pipeline): a run asserts derived-from edges for tagged objects after the object flush"
```

---

### Task 9: `StageRunner` passes layers and gates the layer kinds

**Files:**
- Modify: `src/workspace/stage_runner.cpp:193-195` (pass `definition.rasterLayerAt(i)`), `:199` (after `pipeline.validate()`: the gate), `include/slideio/processor/workspace/stage_runner.hpp` (`RunResult` gains `int64_t derivedEdges`)
- Test: `tests/workspace/test_stage_runner.cpp`

**Interfaces:**
- Consumes: Task 8's `provenanceBinding()`, `Pipeline::resolvedParameters`, `LayerRegistry::kind/isDropped/pixelLayer` (`layer_registry.hpp:125,190,82`).
- Produces: for every operation of the spec with a non-null `provenanceBinding()` whose parameters have `derivedFromEdges` true (absent counts as true), the binding's layer must be `LayerKind::Primitive` and not dropped, and every target layer the stage writes must be `LayerKind::Semantic` and not `pixelLayer()`; otherwise `InvalidArgumentError` naming the stage, operation, binding and both layer names, rethrown as `StageError` by the existing `rethrowForStage` at `:201-203`. The operation instance is obtained through `OperationCatalog::instance().create(name, resolvedParameters(i))`.

- [ ] **Step 1: Write the failing tests** (register `test.tagging` from Task 8 in the workspace test support as the aux probe is)

```cpp
TEST(StageRunner, TaggedStageWithSemanticProvenanceLayerIsRefusedBeforeAnyWrite)   // message names stage, "raw", both layers; store unchanged (object count 0, status not Running)
TEST(StageRunner, TaggedStageWritingAPrimitiveLayerIsRefused)
TEST(StageRunner, TaggedStageOnADroppedPrimitiveLayerIsRefused)
TEST(StageRunner, TaggedRunStoresDerivedFromEdges)      // primitive raw layer with 3 objects from blobStage → declarePrimitive; a test.tagging stage writing a semantic layer; edges().count(derived) == 3; RunResult.derivedEdges == 3
TEST(StageRunner, TaggedRunEdgesBeyondOneBatchCommit)   // a direct Pipeline over the fixture's scene with test.tagging emitting 7 tagged objects, store.objects() writer as the sink and store.edges().writerForStage(stage) with setBatchSizeEdges(2) as the edge sink: after runInto, the writer's assertedCount() == 7 and the store holds 7 derived-from edges
```

- [ ] **Step 2: Run to verify failure** — `./build.sh && ./run-tests.sh -R 'workspace\.StageRunner\.Tagged'` Expected: FAIL (no refusal; no edges).

- [ ] **Step 3: Implement**

- [ ] **Step 4: Run** `./run-tests.sh -R 'workspace\.'` Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add src/workspace/stage_runner.cpp include/slideio/processor/workspace/stage_runner.hpp tests/workspace/test_stage_runner.cpp tests/workspace/support
git commit -m "feat(workspace): StageRunner records binding layers and refuses a tagged stage whose layer kinds storage would reject"
```

---

### Task 10: `BlockChain`

**Files:**
- Create: `include/slideio/processor/pipeline/block_chain.hpp`, `src/pipeline/block_chain.cpp`
- Modify: `src/pipeline/CMakeLists.txt`, `include/slideio/processor/pipeline/pipeline_all.hpp`
- Test: `tests/pipeline/test_block_chain.cpp`

**Interfaces:**
- Produces (engine export):

```cpp
struct BlockInputs {
    const BlockView* input;        // planes at the level; required
    const BlockView* sourceInput;  // planes for measurement; may equal input
    Rect64 rectAtLevel;            // the block's rect in level coordinates
    int32_t level;
    double levelScale;
    double pixelSizeMicrons;
};
class BlockChain {
public:
    static BlockChain fromJson(const char* operationsJson);           // the "operations" array of a PipelineSpec; InvalidArgumentError naming the index on a bad entry
    BlockChain();                                                     // empty
    BlockChain& add(const char* name, const OperationParameters& p);  // through OperationCatalog::instance().create
    void validate(DataType inputType, int32_t planeCount) const;      // InvalidArgumentError naming the position and reason
    bool empty() const noexcept;  int32_t size() const noexcept;
    Halo halo() const;                                                // the sum
    DataType outputType(DataType inputType) const;  int32_t outputPlaneCount(int32_t planeCount) const;
    bool producesObjects() const noexcept;                            // true iff the last operation does
    int64_t workingSetBytesPerPixel() const;                          // max over ops of workingSetBytesPerLevelPixel + the two intermediates' bytes per pixel
    void evaluate(const BlockInputs& in, BlockView& out, const CancellationToken& token) const;
    std::string toJson() const;                                       // the same spelling fromJson reads
};
```

  Validation rules (§5.3): arity and supported types via the catalog (`OperationCatalog::arity/supportedTypes`); `needsGlobalContext()` refused; a producer only last and only one of `segment.connected_components`, `segment.watershed`, `segment.multiresolution` (a `constexpr` name list in `block_chain.cpp`); a non-empty chain must end in a producer; `OperationCatalog::isDeterministic(name)` false refused. `evaluate` builds, per operation, an `OperationContext` through `detail::OperationContextAccess::make` with `tileRectAtLevel = haloRectAtLevel = levelRectAtLevel = in.rectAtLevel`, the level-0 rects via `levelScale`, no mask, no auxiliaries, null sinks, a discarding `ObjectSink`, a no-op seam callback, intermediates in `detail::PlaneBuffers`; PerChannel operations get one context per plane as `tile_evaluator.cpp:344-352` does (factor that helper out of `tile_evaluator.cpp` into `src/pipeline/detail/chain_step.hpp/.cpp` so both use it). `out` must be the last operation's output type and plane count over the block, else `InvalidArgumentError`.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(BlockChain, FromJsonAndToJsonRoundTrip)
TEST(BlockChain, ValidationRefusals)   // otsu threshold (global context), producer not last, segment.contours as producer, Int32 input to an op refusing it, a nonempty chain of pixel ops only; each message names the position
TEST(BlockChain, PixelChainEqualsOneTilePipeline)   // gaussian_blur then threshold_fixed on a 40x40 Byte block equals runEager of the same spec on a synthetic scene at tile 4096
TEST(BlockChain, SegmenterWritesLabelsForEveryRegionIncludingEdgeTouching)   // connected_components on a block with a region touching the edge and one below its minimumAreaPx: both labelled in out
TEST(BlockChain, WatershedOnABlockLabelsTwoBasins)
TEST(BlockChain, CancellationBetweenOperations)     // a token cancelled by the first op's apply (test op) → CancelledError before the second
TEST(BlockChain, EmptyChainEvaluatesToNothing)      // evaluate with empty chain leaves out untouched and returns
```

- [ ] **Step 2: Run to verify failure** — `./build.sh && ./run-tests.sh -R 'BlockChain'` Expected: build error.

- [ ] **Step 3: Implement**

- [ ] **Step 4: Run** `./run-tests.sh -R 'BlockChain|Executor|Seg3|Bindings'` Expected: PASS (the factored helper leaves the executor's tests unchanged).

- [ ] **Step 5: Commit**

```bash
git add include/slideio/processor/pipeline/block_chain.hpp include/slideio/processor/pipeline/pipeline_all.hpp src/pipeline/block_chain.cpp src/pipeline/detail/chain_step.hpp src/pipeline/detail/chain_step.cpp src/pipeline/detail/tile_evaluator.cpp src/pipeline/CMakeLists.txt tests/pipeline/test_block_chain.cpp tests/pipeline/CMakeLists.txt
git commit -m "feat(pipeline): BlockChain evaluates a chain of catalog operations on a block as its own level"
```

---

### Task 11: `segment.refine_objects`: parameters, factory, pass-through, remove, select, pieces

**Files:**
- Create: `src/algorithm/segment/refine_objects.cpp`
- Modify: `include/slideio/processor/algorithm/segment/segment.hpp` (after `makeWatershed`: `enum class OversizeObjects { Keep, Drop, Fail }`, `class RefineAction`, `class RefineObjectsParameters`, `makeRefineObjects`), `src/algorithm/detail/builtin_operations.hpp`, `src/algorithm/registry.cpp:86-92`, `src/algorithm/CMakeLists.txt`, `tests/algorithm/test_registry.cpp:85-98`
- Test: `tests/algorithm/test_refine_objects.cpp`

**Interfaces:**
- Produces (following `WatershedParameters`, pimpl + `detail::RefineObjectsParametersAccess`):

```cpp
class RefineAction {           // copyable
  RefineAction& select(const char* binding);
  RefineAction& addOperation(const char* name, const OperationParameters& parameters);
  RefineAction& minimumPieceAreaPx(int64_t areaPx);     // default 0
  RefineAction& maximumNeckRatio(double ratio);         // default 1.0
};
class RefineObjectsParameters {
  RefineObjectsParameters& auxiliaryName(const char*);                 // default ""
  RefineObjectsParameters& maximumObjectSizePx(int32_t);               // default 64, 1..4096
  RefineObjectsParameters& oversizeObjects(OversizeObjects);           // default Keep
  RefineObjectsParameters& addAction(const RefineAction&);
  RefineObjectsParameters& derivedFromEdges(bool);                     // default true
  RefineObjectsParameters& measurements(const MeasurementSelection&);  // default standard()
  RefineObjectsParameters& minimumAreaPx(int64_t);                     // default 0
  RefineObjectsParameters& targetLayer(const char*);
};
OperationPtr makeRefineObjects(const RefineObjectsParameters&);
```

  By-name keys exactly §6.1; `actions` is the JSON of §6.2 (`operations` entries in `PipelineSpec` spelling, parsed with `detail::parametersFromJson`, each chain a `BlockChain::fromJson`); the typed factory writes the same JSON into `parameters()`, so `parameters()` round-trips. `kName = "segment.refine_objects"`. Joint, every type, one `Int32` output plane, `producesObjects` true, `provenanceBinding()` returns `auxiliaryName` when `derivedFromEdges`, else null, `halo()` = `Halo::uniform(maximumObjectSizePx + max over actions of chain.halo().left)` (chains have uniform halos; assert so at validation). `workingSetBytesPerLevelPixel()` = 8 + the tracer's figure (take `segment.connected_components`'s 192 as the declared figure, measured in Task 13); `workingSetBytesPerTile()` = (S + 2h)² × (planes × widest type + 4 + chain.workingSetBytesPerPixel()) + 16384.
- `apply` (§6.3) without the neck test and absorption (Task 12): read `auxiliary(auxiliaryName)` and every `select` binding (one `Int64` plane each, sized as the halo rect, as `watershed.cpp:228-238` checks); label raw objects as 4-connected runs of equal anchor over the context (`detail::labelRegions` with `joins = anchor equal`); per raw object: extent → `oversizeObjects`; select by the anchor pixel (the raw anchor unpacked, mapped to context coordinates); block = bbox grown by the chain's halo; copy input planes under the object's pixels into `PlaneBuffers`, zero elsewhere; `chain.evaluate`; pieces = 4-connected parts of (label > 0 ∧ object); emit each piece and each unchanged object through `detail::traceRegions` + `detail::emitRegions(context, labels, stride, traced, measuredPlanes(context, 0, kName), 0, keys, planeMeanInput)` with join keys per §6.3 and the six-argument fragment / `emitObject` carrying the raw anchor when `derivedFromEdges`. Only tile-rect pixels are labelled for emission (regions clipped to the tile rect as `watershed.cpp:327-349` does). No per-object counters in v1 (§6.3 leaves them to the builder where unreachable from `apply()`; the only count the run reports is `RunResult.derivedEdges`, Task 9): a removed object simply emits nothing.

- [ ] **Step 1: Write the failing tests** (synthetic scenes via `ts::makeSyntheticScene`; anchor rasters via `ts::AnchorSource`; `runWithAnchors` extended in `tests/algorithm/support/harness.hpp` to bind several named rasters: `runWithRasters(scene, spec, tileSize, const std::vector<std::pair<std::string, TileRasterSource*>>&, workers)`)

```cpp
TEST(RefineObjects, ParametersRoundTripByNameAndTyped)   // typed → parameters() JSON → by-name create → equal parameters(); defaults per §6.1; refusals: empty auxiliaryName, size 0 and 4097, bad oversizeObjects, actions not an array, an action without "select", a chain BlockChain refuses (message names the action index)
TEST(RefineObjects, ObjectInNoSelectionPassesThroughUnchanged)   // two discs, no actions: output objects equal connected_components of the anchor mask, keyed by raw anchor, same measurements
TEST(RefineObjects, EmptyChainRemovesSelectedObject)              // "junk" raster marks one of two discs → one object out
TEST(RefineObjects, ChainSplitsATwoDiscClump)                     // one raw object = two overlapping discs; action chain distance_transform → watershed(minimumMarkerDistancePx 3) → two objects whose areas match the discs within 5%
TEST(RefineObjects, ChainLabellingNothingRemoves)                 // threshold_fixed above every value → connected_components labels nothing → object removed
TEST(RefineObjects, ChainLabellingPartReplaces)                   // threshold keeps the disc's core → one smaller object
TEST(RefineObjects, FirstMatchingActionWins)                      // object in "junk" and "clumps"; actions [clumps-split, junk-remove] → split; reversed → removed
TEST(RefineObjects, OversizePolicies)                             // an object wider than S: Keep → emitted unchanged; Drop → absent; Fail → error naming the operation, the anchor and the size
TEST(RefineObjects, ValidationRefusals)                           // unbound select; select bound to a UInt16 raster; select's layer differs from auxiliaryName's (direct Pipeline with auxiliaryRaster(name, src, LayerId))
TEST(RefineObjects, ProvenanceTagIsTheRawAnchor)                  // through a RecordingSink's emitTagged: each piece's provenance == raw anchor; derivedFromEdges false → -1
```

- [ ] **Step 2: Run to verify failure** — `./build.sh && ./run-tests.sh -R 'RefineObjects'` Expected: build error.

- [ ] **Step 3: Implement** parameters, factory and `apply`; register `"segment.refine_objects"`; `Registry.RegisteredAtLoad` gains it.

- [ ] **Step 4: Run** `./run-tests.sh -R 'RefineObjects|Registry|Watershed\.|ConnectedComponents'` Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add src/algorithm/segment/refine_objects.cpp include/slideio/processor/algorithm/segment/segment.hpp src/algorithm/detail/builtin_operations.hpp src/algorithm/registry.cpp src/algorithm/CMakeLists.txt tests/algorithm/test_refine_objects.cpp tests/algorithm/support/harness.hpp tests/algorithm/support/harness.cpp tests/algorithm/test_registry.cpp tests/algorithm/CMakeLists.txt
git commit -m "feat(segment): segment.refine_objects replaces query-selected objects by what an action's chain segments inside them"
```

---

### Task 12: Piece absorption and the neck test

**Files:**
- Modify: `src/algorithm/segment/refine_objects.cpp`
- Test: `tests/algorithm/test_refine_objects.cpp`

**Interfaces:**
- Produces, inside `refine_objects.cpp`, two detail functions exported for tests through `src/algorithm/detail/refine_pieces.hpp` (`SLIDEIO_PROCESSOR_ENGINE_TEST_EXPORTS`):
  - `int32_t absorbSmallPieces(int32_t* pieces, int64_t width, int64_t height, int64_t minimumAreaPx);` pieces labelled 1..K over the object's pixels (0 outside); a piece below the minimum joins the neighbour with the longest shared 4-boundary, ties to the piece whose first row-major pixel is earlier; repeated until none remains; a piece with no neighbour stays; returns the piece count after relabelling 1..K'.
  - `bool neckTestPasses(const int32_t* pieces, const float* distance, int64_t width, int64_t height, double maximumNeckRatio);` per §6.4 over the whole cut set: `2 * median(distance over cut pixels) <= ratio * min over pieces of (2 * max distance in piece)`; one piece → true; ratio 1 → true.
  - The distance transform of the object's mask comes from Task 6's `detail::exactDistance` over a Byte mask of the object with maximum = `maximumObjectSizePx`.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(RefinePieces, SmallPieceJoinsTheLongestBoundaryNeighbour)   // 3 pieces, the small one touching two; joins the longer boundary; tie → earlier first pixel
TEST(RefinePieces, IsolatedSmallPieceStays)
TEST(RefinePieces, NeckTestAcceptsThinNeckRejectsWideCut)         // two 9-px discs joined by a 2-px neck → passes at 0.85; a disc cut in half → fails at 0.85, passes at 1.0
TEST(RefineObjects, NeckTestKeepsASingleDiscWhole)                // a disc with a bright texture inside: the chain yields two basins; maximumNeckRatio 0.85 → one object, keyed by raw anchor
TEST(RefineObjects, MinimumPieceAreaAbsorbsSlivers)               // split result with one tiny basin → two objects, areas sum to the clump
```

- [ ] **Step 2: Run to verify failure** — `./run-tests.sh -R 'RefinePieces|RefineObjects\.NeckTest|RefineObjects\.MinimumPiece'` Expected: build error / FAIL.

- [ ] **Step 3: Implement** and call both from `apply` between pieces and emission (§6.3 step 4).

- [ ] **Step 4: Run** `./run-tests.sh -R 'RefinePieces|RefineObjects'` Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add src/algorithm/segment/refine_objects.cpp src/algorithm/detail/refine_pieces.hpp tests/algorithm/test_refine_objects.cpp
git commit -m "feat(segment): refine_objects absorbs small pieces and keeps an object whole when the cut is not narrower than its pieces"
```

---

### Task 13: Tiling invariance, restriction, working set

**Files:**
- Test: `tests/algorithm/test_refine_objects.cpp`, `tests/algorithm/test_working_set_segment.cpp`
- Modify: `src/algorithm/segment/refine_objects.cpp` only if a test fails

**Interfaces:**
- Consumes: `ts::runWithRasters` (Task 11), `ts::expectSameObjects` (`harness.hpp:164`), `ts::measureWorkingSetPeakOn` / `ts::declaredWorkingSet` (`support/working_set_check.hpp`), the restriction fixtures of `test_watershed.cpp`.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(RefineObjects, TilingInvariantAtThreeSizes)   // a 700x700 scene: 12 two-disc clumps, 20 singles, 4 pale blobs, 1 oversize object (bbox 90 > S = 64), one object in both selections; selections from AnchorSources; actions [junk-remove, clumps-split with neck 0.85 and minimumPieceAreaPx]; reference at 1024, tiles {64, 100, 257}; expectSameObjects on geometry, measurements and (through emitTagged) provenance; at least 6 clumps cut by seams at 64
TEST(RefineObjects, OversizeKeptLeavesAsOneObject)   // the oversize object spanning the 64-seam leaves as one object with the raw anchor at every tile size
TEST(RefineObjects, RestrictionKeepsPiecesAnchoredInsideTheRoi)   // a clump straddling the ROI edge: refined on its whole pixel set (the piece inside equals the whole-image run's piece); the piece anchored outside is absent
TEST(WorkingSetSegment, RefineObjectsBoundedOnClumps)   // measureWorkingSetPeakOn(...Apply, rasters) <= declaredWorkingSet over kWorkingSetTileSizes
TEST(WorkingSetSegment, CatalogMirrorsRefineObjects)
```

- [ ] **Step 2: Run** `./run-tests.sh -R 'RefineObjects\.Tiling|RefineObjects\.Oversize|RefineObjects\.Restriction|WorkingSetSegment\.RefineObjects|WorkingSetSegment\.CatalogMirrorsRefine'` Expected: PASS, or a failure that names a tiling bug to fix in `refine_objects.cpp` before proceeding.

- [ ] **Step 3: Record the measured per-pixel and per-tile figures** in `refine_objects.cpp`'s working-set comment (as `watershed.cpp:74-107`) and adjust the declared constants to bound them.

- [ ] **Step 4: Commit**

```bash
git add tests/algorithm/test_refine_objects.cpp tests/algorithm/test_working_set_segment.cpp src/algorithm/segment/refine_objects.cpp
git commit -m "test(segment): refine_objects is tile-invariant at three sizes, honours the restriction, and stays within its declared working set"
```

---

### Task 14: Workspace end to end

**Files:**
- Create: `tests/workspace/test_refine_stage.cpp` (add to `tests/workspace/CMakeLists.txt`)
- Modify: `src/workspace/stage_runner.cpp` (`RunResult.derivedEdges` filled from `Pipeline::provenanceEdgeCount()` if Task 9 left it at the edge writer's count; no other change expected)

**Interfaces:**
- Consumes: everything above; `Fixture` of `test_stage_runner.cpp:82-116` (copy the blob scene helper), `LayerLifecycle::declarePrimitive`, `dropPrimitive` (`layer_registry.hpp:216`), `StageRegistry::status`, staleness marking (SDS 04 §4.5).

- [ ] **Step 1: Write the tests** (the two-stage layout of §7 on the blob scene: stage `raw` = `segment.connected_components` with `measurements="Area,Perimeter,Shape,PlaneMean"` into a primitive layer; stage `refined` reads `all`, `junk` (`plane.0.mean` at most a value that selects the pale blobs the scene draws), `clumps` (`area` at least a value selecting the drawn clumps), restricted to the raw layer, writing a semantic layer)

```cpp
TEST(WorkspaceRefine, TwoStageLayoutRefinesAndLinks)      // refined count == raw − junk + extra pieces; every refined object has exactly one derived-from edge to a raw object; a junk raw object has none
TEST(WorkspaceRefine, DroppingTheRawLayerKeepsRefinedObjectsAndEdges)
TEST(WorkspaceRefine, RerunningTheRawStageMarksRefinedStale)
TEST(WorkspaceRefine, UnknownMeasurementSelectsNothing)   // "junk" bounds "no.such.measurement": run completes, refined count == raw count
TEST(WorkspaceRefine, RecordRoundTripsTheRefinedStage)     // reopen the workspace; definition(refined) sameDeclaration with what was declared
```

- [ ] **Step 2: Run** `./build.sh && ./run-tests.sh -R 'workspace\.WorkspaceRefine'` Expected: PASS, or failures that locate integration bugs to fix in the owning task's files.

- [ ] **Step 3: Commit**

```bash
git add tests/workspace/test_refine_stage.cpp tests/workspace/CMakeLists.txt src/workspace/stage_runner.cpp
git commit -m "test(workspace): a raw primitive stage refined into a semantic layer with derived-from edges, droppable raw layer, staleness"
```

---

### Task 15: Documentation and traceability

**Files:**
- Modify: `docs/requirements.md:7-11` (0.23, date, changes line), after `:708` (UR-SEG-11 text of §9), `:1443` (catalog "twenty-nine"); `docs/superpowers/specs/sds/01-core.md` (`makeFilteredObjectSource` beside `makeLayerRasterSource` ~:869); `sds/04-workspace.md` §4.2 (the query overload, the record's `query` key with the JSON of Task 3, the runner's filtered sources and layer-kind gate in §4.4); `sds/05-pipeline.md` §5.1 (`provenanceBinding`, `ObjectFinishContext` fields, `emitObject`, the six-argument fragment, `ObjectSink::emitTagged`), §5.5 (`auxiliaryRaster` with a layer, `runInto`'s edge buffer, `provenanceEdgeCount`), §5.7 (the tag on fragments), a new §5.12 "Block chains — `pipeline/block_chain.hpp`"; `sds/06-algorithm.md` §6.2 parameter tables (`segment.refine_objects` keys of §6.1, actions of §6.2, `pixel.distance_weight`), the working-set table (:248) rows, §6.4 (`### Distance weight` after :709's distance transform), §6.7 "The five operations" becomes six with `### segment.refine_objects` (the per-tile steps, the neck test, the exactness argument of §6.5), §6.8 kinds table (:2233) gains `PlaneMean | plane.<i>.mean | Intensity`, §6.9 correctness references rows, §6.10 (:2361 "twenty-nine", history sentence, catalog table rows, requirement mapping UR-SEG-11); `sds/08-*` class diagram; `docs/traceability.md` (regenerate per its header; the "twenty-seven" prose at :302 → "twenty-nine"); `docs/project.md`'s document list if it lists plans.

- [ ] **Step 1: Make the edits**, each cross-referenced to the test names of Tasks 1 to 14.

- [ ] **Step 2: Regenerate traceability** with the repository's generator (the header of `docs/traceability.md` names it) and check every new `TEST` name appears under UR-SEG-11.

- [ ] **Step 3: Run the full suite once** — `./run-tests.sh` Expected: PASS.

- [ ] **Step 4: Commit**

```bash
git add docs/requirements.md docs/superpowers/specs/sds docs/traceability.md docs/project.md
git commit -m "docs: UR-SEG-11 object refinement in requirements 0.23, SDS 01/04/05/06/08, traceability; catalog at twenty-nine"
```
