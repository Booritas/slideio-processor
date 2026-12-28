# Scoring chain plan 3: region scores, the score summary and `object.score` Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A stage scores every region of a layer from the classes another stage asserted on a cell layer (cell counts, positivity, H-score, Allred), storing the scores on the regions; and any selection of cells is summarised the same way in one call, for the slide total.

**Architecture:** The arithmetic lives once, in `reporting/scores.hpp`: `ScoreSummary::fromCounts(perBin, bins, unclassified, positiveFrom, minimumCells)` turns bin counts into the figures. Two callers count: `scoreSummary(Store&, cells, classes, bins, positiveFrom, classMeasurement, token)` runs one `aggregate()` with a histogram over the class measurement *as asserted by the named stage*, which needs one appended setter, `AggregateQuery::assertedBy(StageId)`; and the rule `object.score` (`src/workspace/rules/score.cpp`, engine library) counts the cells of each region through the `RuleContext` it already has (a cursor with `AnchorInside`, a point read per cell), then asserts `<prefix>.<figure>` on the region. The rule registers beside `object.threshold_classes`; the oracle and the catalog describe it.

**Tech Stack:** C++17, CMake/Conan 2, SQLite 3.44, rapidjson, gtest. Build `./build.sh --skip-slideio`, test `./run-tests.sh`. One build or suite at a time on the host.

**Spec:** `docs/superpowers/specs/2026-12-28-scoring-chain-design.md` §6.4, §7 ("Scores"), §8, §9 (plan 3), §10 (last bullet), §11 items 2 and 8. Six decisions the design left open or stated differently are settled here and written back into §6.4 "as planned (plan 3)" by Task 5:

1. **How the summary counts.** Through `aggregate()`, not a cursor of point reads: a histogram with edges `0, 1, …, bins` over `classMeasurement` restricted to the named stage by the new `AggregateQuery::assertedBy(StageId)`. One SQL pass, exact, and the input is traceable to the stage the caller named (anti-goal 1). The rule counts per region by point reads, as designed; the "one implementation" the design asks for is `ScoreSummary::fromCounts`, and a test pins that the two counting paths agree (Task 4 `TheSummaryEqualsTheWholeLayerRegion`).
2. **`scoreSummary` takes `Store&`** (as `aggregate()`; `ObjectSource::query` is not const) and a trailing `const CancellationToken& = {}`.
3. **A class value is its bin by `floor`**: `1.5` is bin 1; a value below 0, at or above `bins`, NaN, or absent from the named stage is *unclassified*. Both counting paths follow this.
4. **`validate` checks `cells` by declaration only**: declared in the workspace, named with `readsLayer`, and not the selection's layer. `RuleContext` cannot tell a layer's kind; a non-semantic layer holds no objects and scores every region as empty.
5. **Allred by integers.** Proportion score from `positive` and `N`: 0 when `positive == 0`; 1 when `100 × positive < N`; 2 when `10 × positive <= N`; 3 when `100 × positive <= 33 × N`; 4 when `100 × positive <= 66 × N`; 5 otherwise. Intensity score: 0 when `positive == 0`, else `clamp(floor(meanBin + 0.5), 1, 3)` with `meanBin = Σ_{b ≥ positiveFrom} b × n_b / positive`. No floating comparison decides a boundary. *Corrected on final review: 3 when `3 × positive <= N`, 4 when `3 × positive <= 2 × N`, the thirds of Allred 1998.*
6. **`ScoreSummary::toJson` keys** (the one table the design asks for, in SDS 07 §7.9): `bins`, `positiveFrom`, `minimumCells`, `cells`, `unclassified`, `counts` (array of `bins` integers), `positive`, then `positivity`, `hScore`, `allred` only when they are numbers.

## Global Constraints

- Public API is added, never renamed or reordered; no `std::string`, `std::optional` or STL containers in public signatures (the `public_headers_abi` check); Doxygen with `@par Requirements` on every new public symbol (UR-CLS-2; UR-RES-22 for `assertedBy`). `reporting/scores.hpp` is in the data library (`SLIDEIO_PROCESSOR_DATA_EXPORTS`), and reporting reads core, config and storage headers only.
- Figures, over the per-bin counts `n_b` (b = 0 … bins−1), `N = Σ n_b`, `positive = Σ_{b ≥ positiveFrom} n_b`: `positivity = positive / N`; with `bins == 4` only, `hScore = Σ_b b × 100 × n_b / N` (0 to 300) and `allred` = proportion score + intensity score (decision 5, 0 to 8). With `N < minimumCells` nothing beyond `cells`, `unclassified` and `positive` is a number (`scored()` false). `bins` is 2 or 4; `1 <= positiveFrom < bins`; `minimumCells >= 0`.
- The rule's measurement names are `<prefix>.cells`, `<prefix>.unclassified`, and when scored `<prefix>.positive`, `<prefix>.positivity`, and with `bins == 4` `<prefix>.h_score`, `<prefix>.allred`; all `MeasurementUnit::Dimensionless`. `apply` returns true only when a figure beyond the counts was asserted.
- The rule reads cells with `ObjectQuery().layer(cells).withinPolygon(region.geometry(), SpatialPredicate::AnchorInside).visibility(StageVisibility::CompletedOnly)` and nothing else from the region selection; the class value through `ObjectView::assertedMeasurement(classMeasurement, classes, out)`.
- Refusals are `InvalidArgumentError`: `object.score: parameter '<key>' <problem>` from the rule (create and validate, as `threshold_classes`), `ScoreSummary::fromCounts: …` and `scoreSummary: …` from the summary, `AggregateQuery: …` / `aggregate: …` from the query; every refusal named here has a test.
- Cancellation: the rule checks `context.cancellation()` at the start of every `apply`; `scoreSummary` forwards its token to `aggregate()`.
- Requirements become 0.30 (UR-CLS-2 added, UR-RES-22 amended for `assertedBy`); traceability rows for every new or extended test file; SDS 03, 06, 07, 08 updated in the task that changes the code they describe; `docs/algorithms/scoring.md` written in Task 5.
- The oracle (`tests/algorithm/test_declarations_oracle.cpp`) must keep passing: the factory reads every parameter through `detail::BagReader` and declares exactly the keys it reads.
- Commit after every task on branch `feat/scoring-scores` from `main` 6d61235; never push or merge without the user's say.

## Review Focus

1. A class value the named stage asserted that is not a bin index (1.5, −1, 4, NaN): `1.5` counts in bin 1, the others as unclassified, in both the summary and the rule (Task 3 `ClassValuesOutsideTheBinsAreUnclassified`, Task 4 `TheRuleCountsOutOfRangeClassesAsUnclassified`).
2. A region with classified cells and no positive one: positivity 0, H-score 0, Allred 0, and it counts as annotated (Task 2 `NoPositiveCellGivesZeroScores`, Task 4 region R4).
3. Cells whose anchors lie in a hole of the region: not the region's (Task 4 `CellsInARegionsHoleAreNotCounted`).
4. Two score stages over one region layer with different prefixes: both sets of figures stand on the regions (Task 4 `TwoPrefixesCoexistOnARegion`).
5. The classifier still Running when the summary is asked: every cell unclassified under `CompletedOnly`, counted under `IncludeInFlight` (Task 3 `ARunningClassifierIsInvisibleUnderCompletedOnly`).

---

### Task 1: `AggregateQuery::assertedBy(StageId)`

**Files:**
- Modify: `include/slideio/processor/storage/aggregate_query.hpp` (`AggregateQuery` setters after `pixelSizeMicrometres`, accessors after `pixelSizeValue`), `src/storage/aggregate_query.cpp` (`Impl`, copy, setter, accessors, `validate()`), `src/storage/detail/aggregate_builder.cpp` (the `value` text :22-37), `src/storage/detail/aggregate_json.cpp` (:114 after `measurement`), `docs/superpowers/specs/sds/03-storage.md` §3.13 (the API listing, the "value of an object" paragraph, the JSON keys).
- Test: `tests/storage/test_aggregate_query.cpp`.

**Interfaces:**
- Produces: `AggregateQuery& assertedBy(StageId stage)` (an invalid id clears it), `bool hasAssertedBy() const noexcept`, `StageId assertedByValue() const noexcept`. With it set, an object's value is the one `stage` asserted under `measurement()`, the producer's measurement ignored; the stage must be visible under the selection's `visibility()` or the object is unmeasured. `validate()` refuses `assertedBy` without a measurement (`AggregateQuery: assertedBy needs a measurement`); `aggregate()` refuses an undeclared stage (`aggregate: stage <id> is not declared`, as `LabelsOfStage`). `toJson` writes `"assertedBy": <id>` right after `"measurement"` when set.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(AggregateQuery, AssertedBySetterRoundTrips)              // hasAssertedBy false by default; assertedBy(StageId(3)) → true, value 3; assertedBy(StageId()) clears; copy keeps it
TEST(AggregateQuery, AssertedByWithoutAMeasurementIsRefused)  // selection + assertedBy, no measurement → validate() throws "AggregateQuery: assertedBy needs a measurement"
TEST_F(AggregateTest, AssertedByReadsOneStagesValueOnly)      // producer score 0.1..0.9 on nine cells; stage A asserts "score" = 100 on cells 0-2, stage B asserts "score" = 7 on cells 0-8, both Complete; measurement("score").assertedBy(A): measured 3, sum 300, count 9; assertedBy(B): measured 9, sum 63; without assertedBy the producer's 4.5
TEST_F(AggregateTest, AssertedByFollowsTheSelectionsVisibility) // stage A Running (assertRunning): CompletedOnly → measured 0; IncludeInFlight → measured 3
TEST_F(AggregateTest, AssertedByAnUndeclaredStageIsRefused)   // StageId(999) → aggregate throws "aggregate: stage 999 is not declared"
TEST_F(AggregateTest, AssertedByAppearsInTheJson)             // toJson text holds "\"measurement\":\"score\",\"assertedBy\":<A>" (an exact substring)
```

- [ ] **Step 2: Run them to verify they fail** — Expected: compile error on `assertedBy`.
- [ ] **Step 3: Implement.** In the builder, with `assertedBy` set: `value = "(SELECT t.value FROM measurement_assertions t JOIN stages sa ON sa.id = t.stage_id WHERE t.object_rowid = o.rowid AND t.name_id = (SELECT id FROM measurement_names WHERE name = ?) AND t.stage_id = ?" + (completedOnly ? " AND sa.status = ?" : "") + " LIMIT 1)"`, binding name, stage id, then the visibility, in that order (the existing branch binds name, name, visibility). `aggregate()` checks `detail::stageExists` for `assertedBy` as it does for `groupStage()`.
- [ ] **Step 4: Run the storage tests** — `build/bin/Release/slideio_processor_storage_tests.exe --gtest_filter='Aggregate*'`. Expected: all pass.
- [ ] **Step 5: Docs** — SDS 03 §3.13: the setter in the listing, one sentence in the value paragraph ("With `assertedBy(stage)` …"), the `assertedBy` row in the JSON keys.
- [ ] **Step 6: Commit** — `feat(storage): AggregateQuery::assertedBy reads one stage's assertion`.

### Task 2: `ScoreSummary`: the arithmetic and its JSON

**Files:**
- Create: `include/slideio/processor/reporting/scores.hpp`, `src/reporting/scores.cpp`.
- Modify: `include/slideio/processor/reporting/reporting.hpp` (include), `src/reporting/CMakeLists.txt` (`scores.cpp`), `tests/reporting/CMakeLists.txt` (`test_scores.cpp`), `docs/superpowers/specs/sds/07-reporting.md` (new §7.9 "Scores — `reporting/scores.hpp`" before §7.8 "What is deliberately absent", renumbering nothing: place it as §7.8a if renumbering would touch cross-references), `docs/superpowers/specs/sds/08-class-diagrams.md` (reporting diagram: `ScoreSummary`, `scoreSummary`).
- Test: `tests/reporting/test_scores.cpp` (first line `// Requirements: UR-CLS-2`).

**Interfaces:**
- Produces, in `scores.hpp`, class `SLIDEIO_PROCESSOR_DATA_EXPORTS ScoreSummary` (pimpl, copyable, movable; the default one has `bins() == 0`, `cells() == 0`, every score NaN, `scored() == false`):
  - `static ScoreSummary fromCounts(const int64_t* perBin, int32_t bins, int64_t unclassified, int32_t positiveFrom, int32_t minimumCells);` — refuses (`InvalidArgumentError`, text `ScoreSummary::fromCounts: …`): `bins` not 2 or 4 (`bins must be 2 or 4`); `perBin` null (`perBin must not be null`); a negative count (`counts must not be negative`); `positiveFrom` outside `[1, bins)` (`positiveFrom must be at least 1 and below bins`); `minimumCells < 0` (`minimumCells must not be negative`).
  - `int32_t bins() const noexcept; int32_t positiveFrom() const noexcept; int32_t minimumCells() const noexcept; int64_t binCount(int32_t bin) const;` (`InvalidArgumentError` `ScoreSummary: bin index out of range`) `int64_t cells() const noexcept; int64_t unclassified() const noexcept; int64_t positive() const noexcept; bool scored() const noexcept; double positivity() const noexcept; double hScore() const noexcept; double allred() const noexcept;`
  - `int32_t toJson(char* buffer, int32_t capacity) const;` — the contract of `AggregateResult::toJson` (returns the length; writes up to `capacity − 1` and a terminator; null buffer or capacity 0 measures), keys per decision 6.
- `scoreSummary(...)` is Task 3's; declare it in Task 3.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(ScoreSummary, DefaultIsEmpty)                       // bins 0, cells 0, unclassified 0, positive 0, scored false, positivity/hScore/allred NaN
TEST(ScoreSummary, HandValuesOverFourBins)               // {4,2,2,6}, unclassified 0, positiveFrom 1, minimumCells 1: cells 14, positive 10, positivity 10/14, hScore 2400/14 (EXPECT_DOUBLE_EQ), allred 7 (proportion 5, intensity floor(2.4+0.5)=2)
TEST(ScoreSummary, HScoreZeroAndThreeHundred)            // {3,0,0,0} → hScore 0, allred 0, positivity 0; {0,0,0,4} → hScore 300, allred 8, positivity 1
TEST(ScoreSummary, AllredProportionBoundaries)           // N = 1000 with every positive cell in bin 1 (intensity 1): positive 0 → 0; 9 → 2; 10 → 3; 100 → 3; 101 → 4; 330 → 4; 331 → 5; 660 → 5; 661 → 6 (allred = proportion + 1); corrected on final review: the bands end at thirds, so 333 → 4; 334 → 5; 666 → 5; 667 → 6
TEST(ScoreSummary, AllredIntensityRoundsHalfUp)          // positives {b1:1,b2:1} → 2; {b1:2,b2:1} → 1; {b2:1,b3:1} → 3; positiveFrom 2 with {b2:0,b3:3} → 3; all in bin 1 → 1
TEST(ScoreSummary, PositiveFromShiftsThePositiveSet)     // {4,2,2,6} with positiveFrom 2: positive 8, positivity 8/14, hScore unchanged 2400/14, allred 4 + 3 (mean (4+18)/8 = 2.75 → 3) = 7
TEST(ScoreSummary, NoPositiveCellGivesZeroScores)        // {5,0,0,0}: positive 0, positivity 0, hScore 0, allred 0, scored true
TEST(ScoreSummary, TwoBinsHaveNoHScoreOrAllred)          // {3,7} positiveFrom 1: positivity 0.7, hScore NaN, allred NaN
TEST(ScoreSummary, MinimumCellsWithholds)                // {1,1,1,1} minimumCells 5: scored false, cells 4, positive 3, positivity NaN; {0,0,0,0} minimumCells 0: scored true, positivity NaN (0/0), hScore NaN, allred NaN
TEST(ScoreSummary, Refusals)                             // each refusal of fromCounts by its text; binCount(4) on four bins and binCount(-1) throw
TEST(ScoreSummary, ToJsonGolden)                         // HandValuesOverFourBins → exactly {"bins":4,"positiveFrom":1,"minimumCells":1,"cells":14,"unclassified":0,"counts":[4,2,2,6],"positive":10,"positivity":0.7142857142857143,"hScore":171.42857142857142,"allred":7.0}  — the implementer confirms the double spellings from rapidjson's Writer and keeps the test exact; TwoBins → no hScore/allred keys; unscored → no positivity key; capacity 1 writes "" and returns the length
```

- [ ] **Step 2: Run them to verify they fail** — Expected: compile error on `ScoreSummary`.
- [ ] **Step 3: Implement** `scores.hpp`/`scores.cpp` (rapidjson `Writer<StringBuffer>` for the JSON; `allred` written as a double).
- [ ] **Step 4: Run the reporting tests** — Expected: all pass; the `public_headers_abi` and header checks pass in `./build.sh`.
- [ ] **Step 5: Docs** — SDS 07 §7.9: purpose, the API, the formulas (as Global Constraints state them, with the Allred table and the half-up rounding), the JSON key table; SDS 08 reporting diagram.
- [ ] **Step 6: Commit** — `feat(reporting): ScoreSummary, the positivity, H-score and Allred arithmetic over bin counts`.

### Task 3: `scoreSummary()` over a store

**Files:**
- Modify: `include/slideio/processor/reporting/scores.hpp`, `src/reporting/scores.cpp`, `docs/superpowers/specs/sds/07-reporting.md` §7.9.
- Test: `tests/reporting/test_scores.cpp` (a `ScoreSummaryStore` fixture on `storage/store_fixture.hpp`, as `export_fixture.hpp` builds on it: a semantic layer `cells`, a Complete stage `seg` writing twenty 10 × 10 cells anchored at `(20 i, 0)`, i = 0 … 19, and a Complete stage `classify` asserting `class` on cells 0 … 17 as 7 × 0, 2 × 1, 2 × 2, 7 × 3 in that order; cells 18 and 19 get no class).

**Interfaces:**
- Produces: `SLIDEIO_PROCESSOR_DATA_EXPORTS ScoreSummary scoreSummary(Store& store, const ObjectQuery& cells, StageId classes, int32_t bins, int32_t positiveFrom, const char* classMeasurement = "class", const CancellationToken& token = {});` — refuses before touching the store: `bins` not 2 or 4, `positiveFrom` outside `[1, bins)`, `classMeasurement` null or empty (`scoreSummary: classMeasurement must not be empty`); an undeclared `classes` and a bad selection are `aggregate()`'s refusals, passed through. `minimumCells` is 1. Implementation: one `AggregateQuery` with `selection(cells)`, `measurement(classMeasurement)`, `assertedBy(classes)`, statistics `Count` and `Histogram` with edges `0, 1, …, bins`; `perBin[b] = group.binAt(b)`, `unclassified = group.count() − Σ perBin`.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST_F(ScoreSummaryStore, SummarisesTheWholeLayer)                    // cells 18, unclassified 2, counts {7,2,2,7}, positive 11, positivity 11/18, hScore 2700/18 = 150, allred 4 + 2 = 6
TEST_F(ScoreSummaryStore, SummarisesASelection)                       // ObjectQuery().layer(cells).withinPolygon(square 0..100 x 0..20, AnchorInside) → cells 0-4: counts {5,0,0,0}, hScore 0
TEST_F(ScoreSummaryStore, NamesTheStage)                              // a second Complete stage asserts class = 3 on every cell; scoreSummary with `classify` is unchanged, with the second stage counts {0,0,0,20}
TEST_F(ScoreSummaryStore, ClassValuesOutsideTheBinsAreUnclassified)   // a third stage asserts 1.5, -1, 4, NaN on cells 0-3 and nothing else: counts {0,1,0,0}, unclassified 19
TEST_F(ScoreSummaryStore, ARunningClassifierIsInvisibleUnderCompletedOnly) // classify set Running: CompletedOnly → cells 0, unclassified 20; visibility(IncludeInFlight) → as SummarisesTheWholeLayer
TEST_F(ScoreSummaryStore, TwoBins)                                    // a stage asserting 0/1 → bins 2: positivity, no hScore
TEST_F(ScoreSummaryStore, Refusals)                                   // bins 3; positiveFrom 0 and 4; classMeasurement "" and nullptr; StageId(999) → "aggregate: stage 999 is not declared"
TEST_F(ScoreSummaryStore, CancellationBeforeTheQueryThrows)           // a cancelled token → CancelledError
TEST_F(ScoreSummaryStore, TwentyThousandCellsSummarise)               // 20,000 cells with asserted classes: counts add up, runs in the suite
TEST_F(ScoreSummaryStore, DISABLED_MillionCellsSummarisedWithinBudget) // 1,000,000 cells, budget 20 s, the time recorded in SDS 07 §7.9 as plan 2 did in SDS 03 §3.13
```

- [ ] **Step 2: Run them to verify they fail** — Expected: compile error on `scoreSummary`.
- [ ] **Step 3: Implement** in `scores.cpp` (include `<slideio/processor/storage/aggregate_query.hpp>`).
- [ ] **Step 4: Run the reporting tests** — Expected: all pass. Run the disabled test once with `--gtest_also_run_disabled_tests --gtest_filter='*Million*'` and note the time.
- [ ] **Step 5: Docs** — SDS 07 §7.9: the function, how it counts (decision 1), the visibility note (Review Focus 5), the measured time and the budget.
- [ ] **Step 6: Commit** — `feat(reporting): scoreSummary over any selection of cells, one aggregate pass`.

### Task 4: The rule `object.score`

**Files:**
- Create: `src/workspace/rules/score.cpp` (first line `// Requirements: UR-CLS-2, UR-STG-14, UR-ALG-9`), `tests/workspace/test_object_score.cpp` (first line `// Requirements: UR-CLS-2, UR-STG-14`).
- Modify: `src/workspace/rules/builtin_rules.hpp` (`makeScoreFactory()`), `src/workspace/rules/builtin_rules.cpp` (`registerOne("object.score", &makeScoreFactory)`), `src/workspace/CMakeLists.txt` (`rules/score.cpp`), `tests/workspace/CMakeLists.txt` (`test_object_score.cpp`), `tests/algorithm/test_declarations_oracle.cpp` (`setRulePlaceholder` :130: for `object.score`, `bins` → 2), `docs/superpowers/specs/sds/06-algorithm.md` §6.11 (a `### object.score` subsection after `threshold_classes`, in its form).
- Test: `tests/workspace/test_object_score.cpp`.

**Interfaces:**
- Consumes: `ScoreSummary::fromCounts` (Task 2), `RuleContext`, `StageDeclarationView`, `ObjectView`, `AnnotationSink` (`pipeline/object_rule.hpp`), `detail::BagReader` (`algorithm/detail/bag.hpp`), `context.stageRule()` for the `bins` check.
- Produces: the catalogued rule `object.score` with parameters, in declaration order: `cells` (text, required), `classes` (text, required), `classMeasurement` (text, default `"class"`), `bins` (integer, required), `positiveFrom` (integer, default 1), `prefix` (text, required), `minimumCells` (integer, default 1). `create()` refuses (`object.score: parameter '<key>' …`): an empty `cells`, `classes`, `classMeasurement` or `prefix` (`must not be empty`); a `prefix` ending in `.` (`must not end with a dot`); `bins` not 2 or 4; `positiveFrom` outside `[1, bins)`; `minimumCells < 0`. `validate()` refuses, in this order: `cells` not named with `readsLayer` (`names layer "<x>", which the stage does not declare with readsLayer`), not in the workspace (`which the workspace does not have`), equal to `stage.selectionLayer()` (`which is the layer the stage selects`); `classes` not in `dependsOn` (`names stage "<x>", which the stage does not declare with dependsOn`), not in the workspace (`which the workspace does not have`); and, when `context.stageRule(classes, name, parameters)` says the stage runs `object.threshold_classes`, `bins != parameters.getDoubleArray("cutoffs", nullptr, 0) + 1` (`parameter 'bins' is <bins> but stage "<x>" produces <n> bins`). `prepare()` keeps the context pointer and resolves the layer and stage ids. `apply()` per Global Constraints; the cancellation check first.
- Description: `Scores each region from the classes a stage asserted on the cells whose anchor it holds: cell counts, positivity, H-score and Allred, as <prefix>.<figure>.` Correctness reference: `Allred, Harvey, Berardo and Clark 1998 (Allred); McCarty et al. 1985 (H-score); the intensity score from binned cells is this library's definition (docs/algorithms/scoring.md)`.

**The fixture** (`tests/workspace/test_object_score.cpp`, modelled on `test_object_stage.cpp`'s `Fixture`): a workspace on a 600 × 600 blob slide; layer `cells` imported from GeoJSON as 10 × 10 squares with `measurements.score` (none for an unscored cell), anchored at the square's top-left; layer `regions` imported from GeoJSON. The stage `classify` runs `object.threshold_classes` over `cells` with cutoffs `{0.25, 0.5, 0.75}` and classes `{"negative","weak","moderate","strong"}` (scores 0.1, 0.3, 0.6, 0.9). The stage `score` selects `regions`, `readsLayer("cells")`, `dependsOn("classify")`, rule `object.score` with `cells="cells"`, `classes="classify"`, `bins=4`, `prefix="ki67"`. Regions and cells:

| Region | Outline | Cells (anchor, score) | Expected |
|---|---|---|---|
| R1 | (0,0)–(200,200) | row y=10, x = 10 + 18 i, i = 0…9: 4 × 0.1, 2 × 0.3, 2 × 0.6, 2 × 0.9; plus R3's | cells 14, unclassified 0, positive 10, positivity 10/14, h_score 2400/14, allred 7 |
| R3 (inside R1) | (50,50)–(150,150) | y=100, x = 60, 80, 100, 120: 4 × 0.9 | cells 4, positive 4, positivity 1, h_score 300, allred 8 |
| R4 | (0,200)–(200,400) | y=250, x = 10, 30, 50: 3 × 0.1 | cells 3, positive 0, positivity 0, h_score 0, allred 0; annotated |
| R2 | (200,0)–(400,200) | y=50, x = 250, 270: unscored | cells 0, unclassified 2, nothing else; skipped |
| R5 | (200,200)–(400,400) with hole (250,250)–(350,350) | (260,260) 0.9 and (300,300) 0.9 in the hole; (220,220) 0.3 outside it | cells 1, positive 1, positivity 1, h_score 100, allred 5 + 1 = 6 |
| none | | (450,450) 0.9 | counted by no region |

Helpers: `scoreOf(regionAt(x, y), "ki67.h_score")` reads `AnnotationStore::assertedMeasurement` for the `score` stage (false when absent); `expectRefused` as in `test_object_stage.cpp`.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(ObjectScore, ScoresEveryRegionAgainstHandValues)       // the table; every figure EXPECT_DOUBLE_EQ; R2 has no ki67.positive; objectsAnnotated 4, objectsSkipped 1; the outside cell changes nothing
TEST(ObjectScore, MinimumCellsWithholdsTheScores)           // minimumCells 5: only R1 scored; R3, R4, R5 get cells and unclassified only; annotated 1, skipped 4
TEST(ObjectScore, TwoBinsGiveOnlyPositivity)                // classify with cutoffs {0.5}, classes {neg, pos}; bins 2: R1 positive 8, positivity 8/14, no ki67.h_score, no ki67.allred
TEST(ObjectScore, PositiveFromShiftsThePositiveSet)         // positiveFrom 2: R1 positive 8, positivity 8/14, h_score 2400/14, allred 7 (4 + 3)
TEST(ObjectScore, TheRuleCountsOutOfRangeClassesAsUnclassified) // a test-only Complete stage `odd` asserting class 1.5, -1, 4, NaN on R4's three cells and one R1 cell, `classes="odd"` with dependsOn: R4 cells 0, unclassified 3 → skipped; R1 cells 1 (the 1.5 → bin 1)
TEST(ObjectScore, CellsInARegionsHoleAreNotCounted)         // R5's row of the table
TEST(ObjectScore, TwoPrefixesCoexistOnARegion)              // a second score stage with prefix "pr" (bins 4) → R1 holds ki67.* and pr.* alike
TEST(ObjectScore, BinsMismatchIsRefusedAtTheGate)           // bins 2 against the four-class classify → StageError holding "object.score: parameter 'bins' is 2 but stage \"classify\" produces 4 bins"; the regions keep no ki67.* and the stage's status is unchanged
TEST(ObjectScore, UndeclaredCellsOrClassesAreRefusedAtTheGate) // five definitions: no readsLayer; cells "nowhere" (declared with readsLayer? readsLayer of an unknown layer is declare's refusal — use a declared layer the stage does not read); cells == "regions"; no dependsOn; classes "nowhere" with dependsOn (if declare refuses an unknown dependsOn, assert that refusal instead) — each by its text
TEST(ObjectScore, CreateRefusals)                           // through OperationCatalog::createRule: each create() refusal by its text
TEST(ObjectScore, GoesStaleWhenTheClassifierReruns)         // as ObjectStage.GoesStaleWhenTheLayersProducerReruns, rerunning `classify`; a rerun of `score` recomputes the same figures
TEST(ObjectScore, TheSummaryEqualsTheWholeLayerRegion)      // a second regions layer `slide` with one region (0,0)–(600,600); score over it; its figures equal scoreSummary(*store, ObjectQuery().layer(cells), classify, 4, 1) field by field (cells 18, unclassified 2, positive 11, positivity 11/18, h_score 2700/18, allred 6); corrected on final review: the fixture tabled above gives cells 21, unclassified 2, positive 14, positivity 14/21, h_score 3400/21, allred 6 (14 of 21 is exactly two thirds: 4 + 2)
TEST(ObjectScore, DescribedInTheCatalog)                    // as ThresholdClasses.DescribedInTheCatalog: kind objectRule, 7 properties, bins of type integer
```

- [ ] **Step 2: Run them to verify they fail** — Expected: `ObjectScore.*` fail on "no rule named object.score" and the oracle is unchanged.
- [ ] **Step 3: Implement** `score.cpp` (a `Values` struct, `checkValues`, `ScoreRule`, `ScoreFactory`, in `threshold_classes.cpp`'s form), the registration, the oracle placeholder.
- [ ] **Step 4: Run** the workspace tests and `slideio_processor_algorithm_tests --gtest_filter='DeclarationsOracle.*'` — Expected: all pass.
- [ ] **Step 5: Docs** — SDS 06 §6.11 `object.score`: the parameter table, the membership and visibility rule, `validate`, `prepare`, `apply` and the measurement names, the correctness reference.
- [ ] **Step 6: Commit** — `feat(workspace): object.score asserts cell counts, positivity, H-score and Allred on each region`.

### Task 5: `docs/algorithms/scoring.md`, requirements 0.30, traceability, design as planned, roadmap

**Files:**
- Create: `docs/algorithms/scoring.md`.
- Modify: `docs/requirements.md`, `docs/traceability.md`, `docs/superpowers/specs/2026-12-28-scoring-chain-design.md` (§6.4 "As planned (plan 3)" block with decisions 1–6; §10 last bullet: the JSON tables are SDS 03 §3.13 and SDS 07 §7.9), `docs/roadmap-mcp.md` (1.8 `*Done (library: object.score, scoreSummary; bindings in plan 4 of the scoring chain).*`), `README.md` (one line beside `object.threshold_classes` :153).

- [ ] **Step 1: `docs/algorithms/scoring.md`** in `cell-expansion.md`'s form (title, the table of name / implementation / public API / requirements, numbered sections): 1 Purpose; 2 Classes (`object.threshold_classes`, bins by cut-offs, `source`); 3 Which cells a region scores (anchor pixel inside the outline, even-odd, holes, shared edges belong to one region, `CompletedOnly`); 4 The figures: counts, positivity, H-score (McCarty KS Jr, Miller LS, Cox EB, Konrath J, McCarty KS Sr. *Estrogen receptor analyses: correlation of biochemical and immunohistochemical methods using monoclonal antireceptor antibodies.* Arch Pathol Lab Med 1985;109:716–721), Allred (Allred DC, Harvey JM, Berardo M, Clark GM. *Prognostic and predictive factors in breast cancer by immunohistochemical analysis.* Mod Pathol 1998;11:155–168) with the proportion table and the intensity score, and the caveat that an intensity score from binned cells is this library's definition, not the published one; 5 `minimumCells`, unclassified cells and out-of-range classes; 6 The slide total (`scoreSummary`, `assertedBy`, visibility); 7 Staleness and traceability (the stage record names the cell layer, the classifier, the bins and the prefix; `dependsOn`).
- [ ] **Step 2: Requirements 0.30** — header version and date; a "Changes in 0.30" paragraph above 0.29's (UR-CLS-2 added, the third part of the scoring chain; UR-RES-22 amended: the value one named stage asserted); UR-CLS-2 after UR-CLS-1: "The library shall **score the regions of a layer from the classes asserted on a cell layer**: for each region, the cells whose anchor pixel its outline holds are counted per class and the counts, the positive fraction, the H-score and the Allred score are stored on the region as measurements of the scoring stage, which goes stale with the cell layer, the classifier and the parameters; the same figures are available for any selection of cells in one call. *Acceptance:* five regions of known cells, one nested, one with a hole, each figure against hand values including H-score 0, 300 and a fractional one; the Allred table's boundaries at exactly 1 %, 10 %, 33 % and 66 % and the rounding of the intensity score; a minimum cell count withholds the scores; a bin count disagreeing with the classifier is refused before the run; staleness when the classifier re-runs; the summary of the whole layer equals a whole-slide region's figures (`tests/workspace/test_object_score.cpp`, `tests/reporting/test_scores.cpp`)."; UR-RES-22's sentence "The value of an object is its producer's measurement, else the most recently completed visible stage's assertion" gains ", or the value one named stage asserted".
- [ ] **Step 3: Traceability** — rows for `tests/workspace/test_object_score.cpp` (UR-CLS-2, UR-STG-14), `tests/reporting/test_scores.cpp` (UR-CLS-2), and the new tests in `tests/storage/test_aggregate_query.cpp` (UR-RES-22), test names in file order; the reporting module paragraph names `scores.hpp`.
- [ ] **Step 4: Design, roadmap, README** as listed.
- [ ] **Step 5: Full build and suite** — `./build.sh --skip-slideio` then `./run-tests.sh`. Expected: 0 warnings, 100 % passed.
- [ ] **Step 6: Commit** — `docs: scoring.md, requirements 0.30 (UR-CLS-2), traceability, design as planned, roadmap for region scores`.

## Self-review notes

- Spec coverage: §6.4 table and steps 1–4 → Task 4; `scoreSummary` with `toJson` → Tasks 2–3; "the rule and the summary share one implementation" → `fromCounts` (decision 1); §7 "Scores" list → Task 4 tests (three regions became five: nested, hole, empty, zero-positive added); `bins` mismatch, staleness, summary equals whole-layer region → Task 4; §8 scoring.md, UR-CLS-2, traceability, SDS 06/07/08 → Tasks 2–5; §11 item 2 (visibility, no carry-over of the region selection's filters) → Global Constraints and Task 4's query; item 8 (`stageRule`) → Task 4 `validate`.
- Not in this plan: the Python bindings (plan 4); a `Workspace::scoreSummary` convenience (the bindings call `scoreSummary(*workspace.store(), …)`; add one in plan 4 if the binding wants the workspace's visibility defaults).
- Type consistency: `ScoreSummary::fromCounts(const int64_t*, int32_t, int64_t, int32_t, int32_t)` in Tasks 2, 3 and 4; `scoreSummary(Store&, const ObjectQuery&, StageId, int32_t, int32_t, const char*, const CancellationToken&)` in Tasks 3 and 4; `AggregateQuery::assertedBy(StageId)` in Tasks 1 and 3.
