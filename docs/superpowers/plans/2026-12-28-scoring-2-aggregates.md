# Scoring chain plan 2: anchor-inside membership, aggregate queries and integrated intensity Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A caller summarises a selection of objects in one call (count, sum, mean, standard deviation, min, max, percentiles, histogram, density, area fraction), grouped by label, by a stage's labels, by parent or by the regions whose outline holds the object's anchor pixel; and intensity measurements gain an integrated kind so H-score style bins can be set on optical-density totals.

**Architecture:** `SpatialPredicate::AnchorInside` is a third polygon predicate the cursor evaluates in C++. `storage/aggregate_query.hpp` holds three value classes (`AggregateQuery`, `AggregateGroup`, `AggregateResult`) and a free function `aggregate(Store&, ...)`; `src/storage/detail/aggregate_builder.cpp` spells one SQL statement per query yielding `(object, key, value, area)` rows ordered by key, and `src/storage/aggregate_query.cpp` reduces them in C++ (exact sums, nearest-rank percentiles over a group's buffered values, histogram by binary search). `RegionsOf` runs that statement once per region with the region's box bound and tests the anchor in C++. `Workspace::aggregate` forwards the workspace's pixel size. `MeasurementKind::IntensityIntegrated` is appended last and computed from the existing `IntensityPartial` sums times the level scale squared.

**Tech Stack:** C++17, CMake/Conan 2, SQLite 3.44 (no window functions needed), rapidjson, gtest. Build `./build.sh --skip-slideio`, test `./run-tests.sh`. One build or suite at a time on the host.

**Spec:** `docs/superpowers/specs/2026-12-28-scoring-chain-design.md` §6.2, §6.3, §7 ("Aggregates", "Integrated intensity"), §8, §9 (plan 2), §11 items 1, 5, 6. Three decisions the design left open or stated differently are settled here and written back into §6.2 "as planned (plan 2)" by Task 7:

1. **Measurement source.** The value of an object is the producer's measurement of that name when it has one, else the value asserted by the *visible* stage that completed most recently (ties by the larger stage id), so an aggregate over `class`, which only a rule asserts, works. `ObjectQuery`'s measurement bounds already see assertions.
2. **Pixel size travels on the query**: `AggregateQuery::pixelSizeMicrometres(double)`; unset means unknown and density and area fraction are NaN. `aggregate()` takes no optional (ABI check forbids `std::optional`); `Workspace::aggregate` fills it from `pixelSizeMicrons()` unless the caller set one.
3. **`aggregate()` takes `Store&`**, as `ObjectSource::query` does (`Store::objects()` is non-const).

## Global Constraints

- Public API is added, never renamed or reordered; a new enumerator is appended last; no `std::string`, `std::optional` or STL containers in public signatures (the `public_headers_abi` check); Doxygen with `@par Requirements` on every new public symbol (UR-RES-22, UR-SEG-5).
- Statistics are exact in double: population standard deviation `sqrt(sumsq/n - mean²)` clamped at 0 (as `applyStandardMeasurements`), nearest-rank percentile `value[ceil(p/100 × n) - 1]` on the ascending values (p = 0 gives the minimum), histogram counts `edges[i] <= v < edges[i+1]` plus `below` and `above`.
- Anchor membership: `region.contains(object.geometry().anchor())`, the existing `Polygon::contains` (even-odd on the pixel centre); nested regions each count the object; a cell on a shared edge is counted by exactly one region, pinned by test.
- Area of a group is `Polygon::area()` in level-0 square pixels (holes subtracted): the region's under `RegionsOf`, else the selection's `withinPolygon` polygon's, else undefined (NaN). `areaSquareMicrometres = px² × pixelSize²`; `densityPerSquareMillimetre = count / (areaSquareMicrometres / 1e6)`; `areaFraction = Σ producer "area" (SquarePixels) / area px²`, pixel size not needed.
- Refusals are `InvalidArgumentError` whose text starts `AggregateQuery: ` (validation) or `aggregate: ` (store-level) and names the offending field; every refusal in design §6.2 has a test.
- Cancellation: the token is checked before the statement, every 4096 rows, and between regions; a cancellation throws `CancelledError` and returns nothing partial.
- Integrated intensity: `intensity.<c>.integrated = Σ samples × levelScale²`, unit `Intensity`, NaN samples skipped as the mean skips them, opt-in only; compartments `nucleus|cytoplasm|cell.plane.<i>.integrated`; an input-plane partial (negative channel) writes `plane.<i>.integrated`.
- Requirements become 0.29 (UR-RES-22 added, UR-SEG-5 amended); traceability rows for every new or extended test file; SDS 01, 03, 04, 05, 06, 08 updated in the task that changes the code they describe.
- Commit after every task on branch `feat/scoring-aggregates` from `main` 2b7520d; never push or merge without the user's say.

## Review Focus

1. A selection whose objects have the measurement under two visible stages' assertions and none from the producer: the most recently completed stage's value is used, deterministically (Task 3 `AssertedValueComesFromTheLatestCompletedStage`).
2. A group with one object: standard deviation 0, every percentile equal to the value, histogram one count (Task 3 `SingleObjectGroupIsWellDefined`).
3. A histogram edge equal to a value: the value lands in the upper bin; a value equal to the last edge counts as `above` (Task 3 `HistogramEdgesAreHalfOpen`).
4. Two regions sharing an edge with a cell whose anchor centre lies on it: counted exactly once across the two groups (Task 4 `SharedEdgeAnchorIsCountedOnce`).
5. An object whose anchor lies inside a hole of the region: not a member (Task 1 `AnchorInsideAHoleIsOutside`).

---

### Task 1: `SpatialPredicate::AnchorInside`

**Files:**
- Modify: `include/slideio/processor/core/object_query.hpp` (`SpatialPredicate` :33, the Doxygen of `withinPolygon` :170), `src/storage/detail/query_builder.cpp` (`inRange` check :92), `src/storage/object_cursor.cpp` (:105 dispatch), `src/workspace/detail/stage_record.cpp` (:195 writer, :359-362 reader), `docs/superpowers/specs/sds/01-core.md` §1.10, `docs/superpowers/specs/sds/03-storage.md` §3.5 (the polygon predicate paragraph), `docs/superpowers/specs/sds/04-workspace.md` §4.3 (record spelling `"AnchorInside"`).
- Test: `tests/storage/test_object_query.cpp`, `tests/workspace/test_stage_definition.cpp` (record round trip).

**Interfaces:**
- Produces: `SpatialPredicate::AnchorInside` (appended after `ContainedBy`): the object's `geometry().anchor()` lies inside the polygon by `Polygon::contains`; the rtree box prefilter is unchanged; `canonicalQueryText` already writes the enumerator's integer; the record spells it `"AnchorInside"`.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST_F(ObjectQueryTest, AnchorInsideSelectsByTheAnchorPixel)  // a 10x10 square at (20,20): a polygon covering (15..25, 15..25) → ContainedBy false, Intersects true, AnchorInside true; a polygon covering (25..40, 25..40) → Intersects true, AnchorInside false; count() agrees with the cursor
TEST_F(ObjectQueryTest, AnchorInsideAHoleIsOutside)            // region ring (0..100)² with hole (10..30)²: an object anchored at (15,15) is not a member; one anchored at (50,50) is
TEST_F(ObjectQueryTest, AnchorOnASharedEdgeBelongsToOneRegion) // regions A (0..50)x(0..50) and B (50..100)x(0..50); an object anchored at (50,10): exactly one of the two AnchorInside counts is 1 (pins Polygon::contains's edge rule)
TEST(StageRecord, AnchorInsidePredicateRoundTrips)             // a layer-raster binding query with withinPolygon(p, AnchorInside) writes "AnchorInside" and reads back equal
```

- [ ] **Step 2: Run them to verify they fail** — Expected: compile error on `AnchorInside`.
- [ ] **Step 3: Implement** the enumerator, the range check, the cursor branch `built_.polygon.contains(geometry_.anchor())`, the record spelling.
- [ ] **Step 4: Run the suite** — Expected: all pass.
- [ ] **Step 5: Docs** — the three SDS paragraphs.
- [ ] **Step 6: Commit** — `git commit -m "feat(core): SpatialPredicate::AnchorInside selects objects whose anchor pixel a polygon holds"`

### Task 2: The aggregate query value classes and their refusals

**Files:**
- Create: `include/slideio/processor/storage/aggregate_query.hpp`, `src/storage/aggregate_query.cpp` (the three classes' pimpls and `validate()`; `aggregate()` is declared here and defined in Task 3: nothing calls it before then, and the header checks only parse).
- Modify: `include/slideio/processor/storage/storage.hpp` (umbrella include), `src/storage/CMakeLists.txt`, `tests/storage/CMakeLists.txt`, header checks under `tests/storage/header_check/` if the module has them (mirror an existing entry).
- Test: `tests/storage/test_aggregate_query.cpp` (new).

**Interfaces:**
- Produces (all `SLIDEIO_PROCESSOR_DATA_EXPORTS`, pimpl, copyable):
  ```cpp
  enum class Statistic : int32_t { Count, Sum, Mean, StdDev, Min, Max, Percentile, Histogram, Density, AreaFraction };
  enum class GroupBy : int32_t { None, ProducerLabel, LabelsOfStage, Parent, RegionsOf };
  class AggregateQuery {  // setters return *this
      selection(const ObjectQuery&); measurement(const char*); statistic(Statistic); percentile(double p); histogram(const double* edges, int32_t count);
      groupByProducerLabel(); groupByLabelsOf(StageId); groupByParent(); groupByRegionsOf(LayerId, const ObjectQuery& regions = ObjectQuery());
      includeUngrouped(bool); pixelSizeMicrometres(double);
      // accessors: hasSelection(), selectionValue(), measurementName() (""), hasStatistic(Statistic), percentileCount()/percentileAt(i), histogramEdgeCount()/histogramEdgeAt(i), groupBy(), groupStage(), groupLayer(), regionsValue(), includesUngrouped(), hasPixelSize(), pixelSizeValue()
      void validate() const;  // the refusals below; aggregate() calls it first
  };
  class AggregateGroup { kind(); label(); const char* labelName() const noexcept; object(); count(); measured(); sum(); mean(); stdDev(); min(); max(); percentileCount(); percentileAt(i); binCount(); binAt(i); belowFirstEdge(); aboveLastEdge(); areaSquareMicrometres(); densityPerSquareMillimetre(); areaFraction(); };
  class AggregateResult { groupCount(); groupAt(i); int32_t toJson(char* buffer, int32_t capacity) const; };  // the contract of OperationParameters::toJson (operation_parameters.hpp:312): returns the full length, fills what fits, NUL-terminates when capacity > 0
  AggregateResult aggregate(Store& store, const AggregateQuery& query, const CancellationToken& token = CancellationToken());
  ```
  Refusals (`validate()`, `InvalidArgumentError`, text `AggregateQuery: ...`): no selection (`no selection`); `measurement` empty with Sum/Mean/StdDev/Min/Max/Percentile/Histogram (`statistic <name> needs a measurement`); `percentile` outside [0, 100] or not finite; fewer than 2 histogram edges, non-ascending or non-finite edges, more than 1024 edges; the selection has `limit` (`the selection has a limit, which an aggregate cannot honour`); `RegionsOf` with a selection that has `withinPolygon` (`RegionsOf and a selection polygon cannot be combined; filter the regions through the regions argument`); `pixelSizeMicrometres` not finite or ≤ 0; a `regions` query that names a layer other than the `RegionsOf` layer (`the regions query names another layer`); a second `groupBy*` call replaces the first. The `RegionsOf` layer being non-semantic is checked by `aggregate()` against the store (`aggregate: layer <id> is not semantic`), as is an unknown stage for `LabelsOfStage` and an unknown measurement name (which is not an error: `measured() == 0` everywhere). Count is always included. Density/AreaFraction imply nothing else.

- [ ] **Step 1: Write the failing tests** — `TEST(AggregateQuery, SettersRoundTrip)`, `TEST(AggregateQuery, RefusalsNameTheField)` (one `EXPECT_THROW` + message substring per refusal above), `TEST(AggregateQuery, CopyIsIndependent)`, `TEST(AggregateQuery, SecondGroupByReplacesTheFirst)`.
- [ ] **Step 2: Run them to verify they fail** — Expected: compile error.
- [ ] **Step 3: Implement** the header, pimpls, `validate()`.
- [ ] **Step 4: Run the suite** — Expected: all pass (including the public-header ABI check).
- [ ] **Step 5: Commit** — `git commit -m "feat(storage): AggregateQuery, AggregateGroup and AggregateResult value classes with their refusals"`

### Task 3: `aggregate()` over a store: statistics and the non-region groupings

**Files:**
- Create: `src/storage/detail/aggregate_builder.hpp/.cpp` (`BuiltAggregate buildAggregate(const AggregateQuery&, const char* operation)`: SQL text + bound values; reuses `buildObjectQuery` for the selection's WHERE and the rtree prefilter; selects `o.rowid, o.layer_id, o.anchor_id, <key>, <value>, <area>[, o.geometry]` ordered by `<key>, <value>`, where `<value>` is `COALESCE((producer subquery), (latest visible assertion subquery ORDER BY sa.completed_at_ms DESC, sa.id DESC LIMIT 1))`, `<area>` the producer's `area` measurement or NULL, `<key>` is `o.label_id` / `la.label_id` (a `LEFT JOIN label_assertions la ON la.object_rowid = o.rowid AND la.stage_id = ?`, which yields one row per label and a NULL row for none) / `pe.parent_rowid` joined to the parent's `(layer_id, anchor_id)` / NULL for `None`).
- Modify: `src/storage/aggregate_query.cpp` (the reduction: a `GroupAccumulator` with count, measured, sum, sumsq, min, max, areaSum, and a `std::vector<double>` of values only when percentiles are requested; histogram counts by `std::upper_bound` over the edges; ungrouped key → a group with `label()`/`object()` invalid, included when `includesUngrouped()`), `src/storage/CMakeLists.txt`.
- Test: `tests/storage/test_aggregate_query.cpp` (extended), fixture: a store with a semantic layer, one stage Complete, nine squares with producer measurements `score` = 0.1 … 0.9 and `area`, labels on some, a second stage asserting `class` on all and a third stage (also Complete, completed later) asserting `class` on three of them with other values, parent edges from a `nuclei` layer; the GeoJSON importer or `ObjectWriter` builds it (see `tests/storage/test_object_query.cpp`'s fixture).

**Interfaces:**
- Consumes: Task 2's classes. Produces: `aggregate()` working for `GroupBy::None/ProducerLabel/LabelsOfStage/Parent`; `AggregateGroup::labelName()` resolved through `store.vocabulary().name()` at aggregation time.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST_F(AggregateTest, EveryStatisticAgainstHandValues)        // None: count 9, measured 9, sum 4.5, mean 0.5, stdDev sqrt(0.06), min 0.1, max 0.9; percentiles 0→0.1, 50→0.5, 100→0.9 (odd n) and on 8 objects (selection by label) 50→the 4th value (even n); histogram edges {0.25,0.55,0.85}: bins {3,3}, below 2, above 1
TEST_F(AggregateTest, MeasuredCountsOnlyObjectsWithTheValue) // measurement "missing": count 9, measured 0, mean NaN
TEST_F(AggregateTest, AssertedValueIsUsedWhenTheProducerHasNone)       // measurement "class": values from the assertions; measured 9
TEST_F(AggregateTest, AssertedValueComesFromTheLatestCompletedStage)   // the three objects asserted twice take the later stage's value; with the later stage set Running (IncludeInFlight off) the earlier stage's value is used
TEST_F(AggregateTest, ProducerLabelGroupsAndUngrouped)       // 3 labelled "positive", 2 "negative", 4 unlabelled: three groups, the ungrouped one last with invalid label; includeUngrouped(false) → two groups; labelName() spells the names
TEST_F(AggregateTest, LabelsOfStageCountsAnObjectInEveryLabel)  // a stage asserting two labels on one object: that object appears in both groups; an object the stage did not label is ungrouped
TEST_F(AggregateTest, ParentGroupsKeyByTheParentObjectId)
TEST_F(AggregateTest, SingleObjectGroupIsWellDefined)        // stdDev 0, percentiles equal the value, one histogram bin counted
TEST_F(AggregateTest, HistogramEdgesAreHalfOpen)             // values 0.25 and 0.85 with the edges above: 0.25 in the first bin, 0.85 counted above
TEST_F(AggregateTest, StoreLevelRefusals)                    // unknown LabelsOfStage stage: "aggregate: stage ... is not declared"; closed store refuses
TEST_F(AggregateTest, CancelledTokenRefusesBeforeReading)    // CancelledError, nothing read
```

- [ ] **Step 2: Run them to verify they fail** — Expected: `aggregate` stub throws / link error.
- [ ] **Step 3: Implement** the builder and the reduction.
- [ ] **Step 4: Run the suite** — Expected: all pass.
- [ ] **Step 5: Docs** — SDS `03-storage.md`: new "## 3.13 Aggregate queries — `storage/aggregate_query.hpp`" (the classes, the value rule from decision 1, the exact formulas, the SQL shape, refusals); `08-class-diagrams.md` storage diagram gains the three classes.
- [ ] **Step 6: Commit** — `git commit -m "feat(storage): aggregate() summarises a selection: exact statistics, percentiles, histograms, grouped by label, stage labels or parent"`

### Task 4: `RegionsOf`, areas, density and area fraction

**Files:**
- Modify: `src/storage/aggregate_query.cpp` (the region loop: `regions` query forced to the `RegionsOf` layer with the selection's visibility; per region: bind the region's box to the selection's rtree prefilter, run the statement, decode `o.geometry`, keep rows with `region.contains(geometry.anchor())`, reduce into that region's group keyed by the region's `ObjectId`; the token checked between regions; the group's area = `region.area()`), the area fields for every grouping (selection polygon area when present), `src/storage/detail/aggregate_builder.cpp` (the geometry column and the box parameters when `RegionsOf`).
- Test: `tests/storage/test_aggregate_query.cpp`.

**Interfaces:**
- Consumes: Task 1's `AnchorInside` semantics (the same `Polygon::contains` call, so the cursor and the aggregate agree). Produces: complete `aggregate()`.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST_F(AggregateTest, RegionsOfCountsByAnchorAndNestsRegions)  // regions R1 (0..100)², R2 (200..300)², R3 (20..40)² inside R1: cells anchored in R3 counted in R1 and R3; a cell outside every region is ungrouped
TEST_F(AggregateTest, SharedEdgeAnchorIsCountedOnce)           // R1 and R2 sharing x = 100; three cells anchored at (100, y): the two groups' counts sum to 3
TEST_F(AggregateTest, RegionsFilterNarrowsTheRegions)          // regions query by label "tumour": only those regions' groups
TEST_F(AggregateTest, ImportedRegionWithoutAreaGetsADensity)   // region polygon 100x100 px, pixel size 0.5 µm: areaSquareMicrometres 2500, 4 cells → densityPerSquareMillimetre 1600
TEST_F(AggregateTest, AreaFractionUsesTheObjectsAreaMeasurement) // cells of area 25 px² × 4 in a 100x100 region: areaFraction 0.01, with or without a pixel size
TEST_F(AggregateTest, SelectionPolygonGivesTheAreaWithoutRegions) // None grouping with withinPolygon(p, Intersects): area = p.area(); without a polygon: NaN area, NaN density, NaN fraction
TEST_F(AggregateTest, NoPixelSizeMeansNaNDensity)
TEST_F(AggregateTest, RegionsOfRefusals)                       // non-semantic layer; regions query naming another layer (validate); selection with a polygon (validate)
TEST_F(AggregateTest, CancellationBetweenRegions)              // through the test seam below: a hook that cancels the source after the first region; aggregate() throws CancelledError and the second region was never visited (the hook saw exactly one call)
```
  The seam, as `detail::trackForCloseTesting` in `store.hpp` (:34) is declared: under `#if defined(SLIDEIO_PROCESSOR_TEST_SEAMS)` in `aggregate_query.hpp`'s `detail` namespace, `SLIDEIO_PROCESSOR_DATA_EXPORTS void setAggregateRegionHookForTesting(void (*hook)(void*), void* state);` called by the region loop after each region's rows are reduced and before the token is checked; a null hook (the default) is never called. The macro is a global compile definition when the CMake option `SLIDEIO_PROCESSOR_TEST_SEAMS` is on (root `CMakeLists.txt:85-97`; the test build turns it on); `tests/storage/test_edge_store.cpp` shows a seam used from a test. The test is compiled only under the macro, as that one is.

- [ ] **Step 2: Run them to verify they fail.**
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run the suite** — Expected: all pass.
- [ ] **Step 5: Docs** — SDS 03 §3.13 gains the region loop and the area rules.
- [ ] **Step 6: Commit** — `git commit -m "feat(storage): aggregate() groups by the regions holding an object's anchor; areas, densities and area fractions"`

### Task 5: `AggregateResult::toJson`, `Workspace::aggregate`, and the scale test

**Files:**
- Modify: `src/storage/aggregate_query.cpp` (`toJson`), `include/slideio/processor/workspace/workspace.hpp` (after `pixelSizeMicrons()` :368: `AggregateResult aggregate(const AggregateQuery& query, const CancellationToken& token = CancellationToken());`), `src/workspace/workspace.cpp`.
- Test: `tests/storage/test_aggregate_query.cpp` (`ToJsonMatchesTheGolden`, `ToJsonReportsTheLengthAndTruncates`, `TwentyThousandObjectsSummarised`, `DISABLED_MillionObjectsSummarisedWithinBudget`), `tests/workspace/test_workspace.cpp` (`AggregateForwardsThePixelSize`: a workspace with a pixel-size override: density defined without the caller setting one; a query that sets its own pixel size keeps it).

**Interfaces:**
- Produces: JSON shape (keys in this order, fields absent when not requested or undefined):
  ```json
  {"measurement":"score","groupBy":"RegionsOf","statistics":["Count","Mean","Percentile","Histogram","Density"],
   "groups":[{"key":{"object":{"layer":3,"anchor":[20,20]}},"count":4,"measured":4,"mean":0.5,
              "percentiles":[{"p":50.0,"value":0.5}],"histogram":{"edges":[0.25,0.55,0.85],"counts":[3,3],"below":2,"above":1},
              "areaSquareMicrometres":2500.0,"densityPerSquareMillimetre":1600.0},
             {"key":null,"count":1,"measured":1,"mean":0.9}]}
  ```
  A label key is `{"label":"positive"}`; `"unit"` keys: `"areaUnit":"um2"`, `"densityUnit":"per_mm2"` written once at the top level only when a pixel size was set. Numbers through rapidjson `Double` (full precision), NaN fields omitted.
  `Workspace::aggregate`: copies the query, sets `pixelSizeMicrometres(pixelSizeMicrons())` when the query has none and the workspace knows one (an override, or the slide's own when `pixelSizeMicrons()` is finite and positive), calls `aggregate(*store(), ...)`; refuses on a closed workspace as other reads do.
  Scale test: 1,000,000 objects (small squares in a grid, one measurement) written through `ObjectWriter` in batches of 10,000; `aggregate` with Mean, Percentile 50 and a 10-edge histogram under `GroupBy::None` completes; assert the time is below 20 s and print it. Name it `DISABLED_MillionObjectsSummarisedWithinBudget` with a comment giving the run line, as `StoreFormatV3.DISABLED_GenerateFixtures` does (`tests/storage/test_store_format_v3.cpp:178`); a 20,000-object variant of the same test runs in the suite and asserts only the figures.

- [ ] **Step 1: Write the failing tests.**
- [ ] **Step 2: Run them to verify they fail.**
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run the suite** — Expected: all pass; run the scale test once by hand and record the time in the report.
- [ ] **Step 5: Docs** — SDS 03 §3.13 JSON form; SDS `04-workspace.md` §4.1 `aggregate` paragraph.
- [ ] **Step 6: Commit** — `git commit -m "feat(workspace): Workspace::aggregate forwards the pixel size; AggregateResult::toJson; million-object scale test"`

### Task 6: `MeasurementKind::IntensityIntegrated`

**Files:**
- Modify: `include/slideio/processor/core/measurement.hpp` (enumerator appended after `PlaneMean`; `MeasurementSelection` docs), `src/algorithm/detail/measurement_kinds.hpp` (spelling `"IntensityIntegrated"`, the static_assert's last name), `src/pipeline/standard_measurements.cpp` (:41-51: when selected, `(prefix + "integrated")` = `p.sum × levelScale²` for a scene channel, `plane.<i>.integrated` for a negative channel), `include/slideio/processor/pipeline/standard_measurements.hpp` (formula doc), `src/algorithm/detail/measurement_finish.cpp` (:170-180 `integrated_` flag; the partial already carries `sum`), `src/algorithm/measure/measure_intensity.cpp` (:44 selection add, :146 flag, :338-360 `intensity + ".integrated"` = `object.sum × scale²`, where the scale is the level scale the operation already knows for its restriction; `plane.<i>.integrated` for `namePrefix_` planes), `src/algorithm/segment/expand_cells.cpp` (:140 `setPlaneMean` gains a sibling `setPlaneIntegrated(set, compartment, p, sum, samples, pixelArea)` writing `<compartment>.plane.<i>.integrated = sum × pixelArea` when the kind is selected and `samples > 0`), `src/pipeline/detail/run_plan.cpp` (:49 list gains `",IntensityIntegrated,"`), `src/run/workspace_summary.cpp` (:69 kinds table), the measurement-kind column tables in `src/reporting/` if they enumerate kinds (grep `IntensityMax` under `src/reporting`).
- Test: `tests/pipeline/test_standard_measurements.cpp`, `tests/algorithm/test_measure_intensity.cpp`, `tests/algorithm/test_expand_cells.cpp`, `tests/algorithm/test_measurement_finish.cpp` (spelling round trip), `tests/pipeline/test_seg3_tiling_invariance.cpp` or the segmenter harness that checks tile invariance of intensity kinds (grep `IntensityStdDev` under `tests/` to find it and add the kind there).

**Interfaces:**
- Produces: `MeasurementKind::IntensityIntegrated`; names `intensity.<c>.integrated`, `plane.<i>.integrated`, `<compartment>.plane.<i>.integrated`; unit `Intensity`; neither `standard()` nor `geometryOnly()` selects it; spelled `IntensityIntegrated` in `measurements` parameters.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(StandardMeasurements, IntegratedIsTheSumTimesTheScaleSquared)  // partial sum 30 over 3 samples, levelScale 2: intensity.0.integrated == 120; not written when unselected; plane.-1 partial writes plane.0.integrated
TEST(MeasurementSelectionTest, IntensityIntegratedSpellingRoundTrips)
TEST(MeasureIntensity, IntegratedMatchesAHandSumAtLevelZeroAndScaleTwo)  // the synthetic plane of MatchesAPerObjectDoubleReference: Σ samples at level 0; at a level with scale 2 the same figure within 1e-9 relative (the sum over the coarser samples × 4 vs the level-0 sum: assert equality to the level-0 sum of the coarse samples × 4, not to the fine sum)
TEST(MeasureIntensity, IntegratedIsTileInvariant)              // as InvariantAtTwoTileSizes, kind IntensityIntegrated
TEST(ExpandCells, CompartmentIntegratedMatchesHandSums)        // nucleus/cytoplasm/cell .plane.0.integrated = sums × pixelArea; absent for a compartment with no sample
TEST(ExpandCells, IntegratedIsOptIn)                           // standard selection writes no .integrated name
```

- [ ] **Step 2: Run them to verify they fail** — Expected: compile error on the enumerator.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run the suite** — Expected: all pass (the declarations oracle and the catalog goldens may list the kind spellings: update goldens that enumerate kinds).
- [ ] **Step 5: Docs** — SDS `01-core.md` §1.5 (the kind), `05-pipeline.md` "One formula for object measurements" (the integrated line), `06-algorithm.md` §6.7 `segment.expand_cells` table (the three compartment names) and §6.8 `measure.intensity` table (the name); `docs/requirements.md` UR-SEG-5 amended: "per-channel intensity statistics (mean, standard deviation, min, max, and the integrated intensity, the sum of the samples over the object's level-0 pixel area)" with its acceptance ("the integrated intensity of a synthetic object equals the hand sum at level 0 and at a level of scale 2, and is tile-invariant").
- [ ] **Step 6: Commit** — `git commit -m "feat(measure): MeasurementKind::IntensityIntegrated, the sum of samples over level-0 pixel area, for channels, planes and cell compartments"`

### Task 7: Requirements 0.29, traceability, design as planned, roadmap

**Files:**
- Modify: `docs/requirements.md` (header 0.29 (draft), date; "Changes in 0.29" paragraph: UR-RES-22 added, UR-SEG-5 amended, `AnchorInside`; UR-RES-22 after UR-RES-21 (~:1142): "The library shall **summarise a selection of objects in one query**: count, sum, mean, standard deviation, minimum, maximum, percentiles, a histogram, density and area fraction of a named measurement, grouped by the producer's label, by the labels a stage asserted, by parent, or by the regions of a layer whose outline holds the object's anchor pixel, with the group's area from its geometry. The value of an object is its producer's measurement, else the most recently completed visible stage's assertion. *Acceptance:* every statistic against hand values on a store of known objects, percentiles on odd and even counts, histogram edges half-open; each grouping, an object with two labels of one stage counted in both, an unlabelled one ungrouped; nested regions each count a cell and a cell on a shared edge is counted once; density and area fraction with and without a pixel size; every refusal; a million objects summarised within the documented time (`tests/storage/test_aggregate_query.cpp`, `tests/workspace/test_workspace.cpp`)."; the UR-RES family max wherever the document lists it), `docs/traceability.md` (rows for `tests/storage/test_aggregate_query.cpp` → UR-RES-22, the extended `test_object_query.cpp` → UR-RES-22, `test_workspace.cpp`, and the intensity test files → UR-SEG-5), `docs/superpowers/specs/2026-12-28-scoring-chain-design.md` §6.2 (the three decisions above marked "as planned (plan 2)": measurement source, `pixelSizeMicrometres` on the query, `Store&`, the C++ reduction instead of window functions; `labelName()`; `toJson(char*, int32_t)`), `docs/roadmap-mcp.md` (1.1 and 1.7 marked Done (library; bindings in plan 4 of the scoring chain)), `README.md` (one line).
- Test: none; `grep -n "UR-RES-22" docs/traceability.md` finds every new test file.

- [ ] **Step 1: Make the edits.** - [ ] **Step 2: `git diff --stat` shows docs only.** - [ ] **Step 3: Commit** — `git commit -m "docs: requirements 0.29 (UR-RES-22, UR-SEG-5), SDS, design as planned and roadmap for aggregates and integrated intensity"`

## Self-review notes

- Spec coverage: §6.2 classes ✓ T2, semantics ✓ T3/T4, JSON and Workspace ✓ T5, `AnchorInside` ✓ T1, refusals ✓ T2/T3/T4, scale test ✓ T5; §6.3 ✓ T6; §7 "Aggregates" and "Integrated intensity" lists ✓; §8 ✓ T7; §11 items 1 (membership) ✓ T1/T4, 5 (pixel size) ✓ decision 2/T5, 6 (area) ✓ T4.
- Not in this plan: `object.score`, `scoreSummary`, `scoring.md` (plan 3); bindings (plan 4).
- Type consistency: `aggregate(Store&, const AggregateQuery&, const CancellationToken&)` in T2, T3, T5; `AggregateGroup::labelName()` in T2 and T5; `pixelSizeMicrometres(double)` setter in T2, T4, T5; `IntensityIntegrated` spelled identically in T6's six files.
