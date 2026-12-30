# Cell Propagation Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** `segment.expand_cells` gains `growth = Propagation`: each pixel goes to the nucleus with the cheapest path over the cytoplasm plane, with `intensityWeight`, capped at `radiusPx`, exact at every tile size with today's halo.

**Architecture:** A new helper `detail::propagateLabels` (multi-source Dijkstra with an indexed heap, lexicographic (cost, anchor) keys) sits beside `detail::labelledDistance`; `expand_cells.cpp` step 4 calls one or the other after building the shared seeds and blocked flags; everything after growth is untouched. A brute-force reference in the tests pins the helper; the operation's tiling, scale, restriction and compartment tests run in the new mode.

**Tech Stack:** C++17, gtest, CMake (`./run-tests.sh` one suite at a time), the library's `detail` helpers (`labelled_distance.hpp`, `anchor_pixel.hpp`, `sample.hpp`).

**Spec:** `docs/superpowers/specs/2026-12-30-cell-propagation-design.md`

## Global Constraints

- `growth`: string, `Distance` (default) | `Propagation`; recorded in the bag only as `Propagation`. `intensityWeight`: double, finite, ≥ 0, recorded only when set; refused with `Distance`: "segment.expand_cells: parameter 'intensityWeight' applies only to Propagation growth"; typed setter refuses negative/non-finite: "ExpandCellsParameters: parameter 'intensityWeight' must be finite and not negative". Unknown `growth` spelling: "segment.expand_cells: parameter 'growth' must be Distance or Propagation".
- Step cost √(Δd² + (w·(I(q) − I(p)))²) over 8 neighbours, Δd = 1 or √2; the intensity term is 0 when either sample is not finite. A pixel belongs to the nucleus with the least path cost ≤ R (`radiusPx`); ties to the smaller packed anchor; nucleus pixels are their nucleus's at cost 0. Blocked: beyond level, oversize nuclei, `limit` first plane 0/NaN, and (Propagation) a non-nucleus pixel whose plane-0 sample is not finite. A pixel that is both a seed and blocked is a seed.
- Halo unchanged: 2 · size + 2 · radius. Working-set declaration unchanged at 509 per halo pixel; the heap is indexed, one entry per pixel, no reallocation during the flood.
- Every existing test unedited (G2). Build and tests: `./run-tests.sh` (or the suite's documented command), never two at once; GCC/Clang `-Werror` on CI, so no unused variables or sign-compare warnings.
- Commit by explicit paths; never stage `build.log`, `tmp/`, `docs/algorithms/tissue-detection.md`. Human review before merge: every report says so.

## Review Focus

1. A seed pixel whose plane sample is NaN beside unblocked pixels: steps from it cost Δd (Task 2 test `NaNOnASeedCostsTheStep`).
2. Two nuclei with mathematically equal costs to a pixel via different paths: the tie rule must decide by anchor, and the brute-force reference agrees (Task 2 `TiesGoToTheSmallerAnchor`, random inputs with a flat plane).
3. A cell cut by a limit wall reached only through a gap longer than the straight line: cap applies to path cost (Task 3 `PropagationGoesAroundTheLimit`).
4. Weight 0 with no limit gives octagons, not discs: documented; test pins the octagon (Task 2 `WeightZeroIsTheOctagonalDistance`).
5. The heap on a halo rect of 4096 + 2·4096·2 pixels a side is not exercised; the meter test uses a 257-px tile with a radius covering it (Task 3).

---

### Task 1: Parameters and catalog

**Files:**
- Modify: `include/slideio/processor/algorithm/segment/segment.hpp` (ExpandCellsParameters table and class, ~1647-1843; add `enum class CellGrowth` before the class, in `WatershedMarkers`'s style at ~741), `src/algorithm/segment/expand_cells.cpp` (ExpandCellsValues ~38-48, setters ~611-655, bag read/write and validation ~525-600, descriptors ~660-710)
- Test: `tests/algorithm/test_expand_cells.cpp`

**Interfaces:**
- Produces: `enum class CellGrowth : int32_t { Distance, Propagation };` `ExpandCellsParameters& growth(CellGrowth)`, `CellGrowth growth() const`, `ExpandCellsParameters& intensityWeight(double)`, `bool hasIntensityWeight() const`, `double intensityWeight() const` (0 when unset; no `<optional>` in public headers); `detail::ExpandCellsValues` gains `CellGrowth growth = CellGrowth::Distance; std::optional<double> intensityWeight;`. Bag keys `growth`, `intensityWeight` as in Global Constraints.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(ExpandCells, GrowthRoundTripsByNameAndTyped) {
    const OperationPtr typed = makeExpandCells(cellParameters(4, 16).growth(CellGrowth::Propagation).intensityWeight(0.5));
    ParameterBag bag = cellParameters(4, 16).toBag-equivalent...  // use the file's existing round-trip pattern (see ParametersRoundTripByNameAndTyped ~244)
    bag.setString("growth", "Propagation"); bag.setDouble("intensityWeight", 0.5);
    EXPECT_EQ(typed->parameters(), OperationCatalog::instance().create("segment.expand_cells", bag)->parameters());
    EXPECT_FALSE(makeExpandCells(cellParameters(4, 16))->parameters().contains("growth"));
    EXPECT_FALSE(makeExpandCells(cellParameters(4, 16).growth(CellGrowth::Distance))->parameters().contains("growth"));
    EXPECT_FALSE(makeExpandCells(cellParameters(4, 16).growth(CellGrowth::Propagation))->parameters().contains("intensityWeight"));
}
TEST(ExpandCells, IntensityWeightRefusedWithDistance) { /* makeExpandCells(cellParameters(4,16).intensityWeight(1.0)) throws InvalidArgumentError with the Global Constraints message; by name likewise */ }
TEST(ExpandCells, IntensityWeightRejected) { /* typed: -1, NaN, inf throw with the setter message; by name: growth Propagation with intensityWeight -1 throws "must be finite and not negative" */ }
TEST(ExpandCells, GrowthSpellingRefused) { /* bag growth "Geodesic" throws the Global Constraints message */ }
```

- [ ] **Step 2: Run** `./run-tests.sh -R '^algorithm\.ExpandCells\.'`. Expected: compile failure / FAIL.
- [ ] **Step 3: Implement** the enum, values, setters/getters, bag read (`growth` string → enum, `intensityWeight` double) and write (only when Propagation / when set), the two validations, the two `ParameterDescriptor`s (string with choices; real) with text from the design §4 ("the nucleus with the cheapest path… an intensity change of 1/w costs as much as one pixel step; stopping is the limit's job; w ≈ radiusPx / (2 · contrast)"), the header table rows and getters' docs.
- [ ] **Step 4: Run** the filter; Expected: PASS, and every pre-existing ExpandCells test unchanged and passing.
- [ ] **Step 5: Commit** `git add include/slideio/processor/algorithm/segment/segment.hpp src/algorithm/segment/expand_cells.cpp tests/algorithm/test_expand_cells.cpp && git commit -m "feat(algorithm): segment.expand_cells growth and intensityWeight parameters; Distance recorded as today"`

### Task 2: The propagation helper and its reference

**Files:**
- Create: `src/algorithm/detail/propagate_labels.hpp`, `src/algorithm/detail/propagate_labels.cpp` (add to the library's CMake source list where `labelled_distance.cpp` is)
- Test: `tests/algorithm/test_propagate_labels.cpp` (add to the tests' CMake list beside `test_expand_cells.cpp`)

**Interfaces:**
- Produces: `namespace slideio::processor::detail { void propagateLabels(const char* operationName, const int64_t* seeds, const uint8_t* blocked, const double* plane, int64_t width, int64_t height, double weight, double maximum, int64_t* labels); }` — dense row-major; `seeds[i]` is the anchor or -1; `blocked[i]` 1 blocks (a seed is never blocked, whatever `blocked` says); `plane[i]` the cytoplasm sample (non-finite allowed: a non-seed non-finite pixel is blocked; the intensity term is 0 for a step with a non-finite end); `weight` ≥ 0 finite, `maximum` = R > 0; `labels[i]` = the anchor of the nucleus with the lexicographically least (cost, anchor) over all paths, when cost ≤ R, else -1; seeds get their own anchor. Throws `InvalidArgumentError` prefixed `operationName` on width/height ≤ 0 or weight/maximum invalid.
- Implementation: indexed binary heap (position array, one entry per pixel), lexicographic key (cost, anchor), 8-neighbour relaxation, settled flags.

- [ ] **Step 1: Write the failing tests** (a brute-force `referenceLabels` in the test file: repeat over all pixels relaxing all 8 neighbours with the (cost, anchor) pair until no change; O(n²) fine for ≤ 40×40):

```cpp
TEST(PropagateLabels, WeightZeroIsTheOctagonalDistance)   // one seed at (10,10) in 21x21, R = 6, flat plane: labelled set == {p : max(|dx|,|dy|) + (sqrt(2)-1)·min(|dx|,|dy|) <= 6 + 1e-9}
TEST(PropagateLabels, MatchesTheBruteForceReference)       // 30 seeded random inputs 24x24: 1-6 one-pixel seeds, random blocked 10 %, plane random in [0,1), w in {0, 2, 8}, R in {5, 9}: labels == reference exactly
TEST(PropagateLabels, TiesGoToTheSmallerAnchor)            // two seeds anchors 7 and 3 symmetric about x = 10 on a flat plane: the midline column is labelled 3
TEST(PropagateLabels, NonFinitePlaneBlocksNonSeeds)        // a NaN and an +inf pixel stay -1 and are not stepped through (a corridor of them cuts the growth)
TEST(PropagateLabels, NaNOnASeedCostsTheStep)              // a seed with NaN sample, w = 100, flat plane 0 elsewhere: its neighbours are labelled (cost 1), as with a finite equal sample
TEST(PropagateLabels, CapIsOnPathCost)                     // w = 4, plane 0 left half / 1 right half, seed left: pixels right of the step at straight distance <= R but path cost > R are -1
TEST(PropagateLabels, RefusesBadArguments)                 // weight -1, maximum 0, width 0
```

- [ ] **Step 2: Run** the new test target; Expected: FAIL/compile error.
- [ ] **Step 3: Implement** the helper (header doc in the style of `labelled_distance.hpp`, Requirements line `UR-SEG-16`).
- [ ] **Step 4: Run**; Expected: PASS.
- [ ] **Step 5: Commit** `git add src/algorithm/detail/propagate_labels.hpp src/algorithm/detail/propagate_labels.cpp tests/algorithm/test_propagate_labels.cpp <the two CMakeLists.txt> && git commit -m "feat(algorithm): detail::propagateLabels, cheapest-path labelling over a plane with an indexed heap; brute-force reference"`

### Task 3: Propagation growth in the operation

**Files:**
- Modify: `src/algorithm/segment/expand_cells.cpp` (step 4 ~305-350: branch on `growth_`; read plane 0 into a `std::vector<double>` over the halo rect via `detail::readSample`/`sampleAsDouble`; `kBytesPerPixel` comment gains the Propagation line, figure unchanged), `tests/algorithm/test_working_set_segment.cpp` (~1219-1300: a Propagation input), `tests/workspace/test_expand_cells_stage.cpp`
- Test: `tests/algorithm/test_expand_cells.cpp`

**Interfaces:**
- Consumes: Task 1's `growth_`/`weight_` members (store them in the operation as the other parameters are), Task 2's `propagateLabels`.

- [ ] **Step 1: Write the failing tests** in `test_expand_cells.cpp`, using the file's helpers (`cellParameters`, `ts::runWithRasters`, `ts::makeSyntheticScene`, `Layout`, `expectSameObjects`):

```cpp
TEST(ExpandCells, PropagationStopsAtADimGap)
// Level 96x64, Float32 plane: 1.0 everywhere, a 2-px wide column of 0.0 at x = 60..61. Nuclei: disc r=4 at (30,32), disc r=4 at (70,32); radius 40, size 16.
// Distance: the cells meet at the bisector x = 50 (count the pixels of each cell: left ~ right).
// Propagation w = 40 / (2 · 1.0) = 20: the right cell holds no pixel with x < 60 and the left cell no pixel with x > 61 (read the output plane / object geometry).
TEST(ExpandCells, PropagationWeightZeroGrowsAnOctagon)   // one disc r=3 at the centre, radius 10, flat plane: cell == disc ∪ octagonal ring per the Task 2 formula from the disc's pixels
TEST(ExpandCells, PropagationGoesAroundTheLimit)          // limit raster: a wall column x = 40 from y = 0..50 with a gap y = 51..63 on a 80x64 level; nucleus at (30,20), radius 30, w = 0: pixels at x > 40 are reached only with y near the gap and path cost <= 30 (assert a pixel at (45,20) is not in the cell, a pixel at (42,58) is)
TEST(ExpandCells, PropagationNonFinitePlaneBlocks)        // NaN and +inf pixels outside the nucleus are in no cell; a NaN pixel inside the nucleus stays the cell's
TEST(ExpandCells, PropagationCompartmentsMatchHandSums)   // as CompartmentMeasurementsMatchHandSums (~549) in Propagation mode, w = 1
TEST(ExpandCells, PropagationTilingInvariantAtThreeSizes) // as TilingInvariantAtThreeSizes (~789) with growth Propagation, w = 2, and a textured plane: value = 0.5 + 0.5·sin(x·0.21)·cos(y·0.17) as float
TEST(ExpandCells, PropagationNonIntegerLevelScaleKeepsEveryCellAtEveryTileSize) // as ~855 in Propagation mode
TEST(ExpandCells, PropagationRestrictionAdmitsACellWhereItsNucleusIs)          // as ~942 in Propagation mode
```

`test_expand_cells_stage.cpp`: `TEST(ExpandCellsStage, PropagationWithALimitFromATissueLayer)` as `LimitFromATissueLayer` (~248) in Propagation mode, w = 1, asserting exactness across two configurations as `StageIsExactAcrossConfigurations` does.
`test_working_set_segment.cpp`: a Propagation `ExpandInput` "propagation-sparse": one-pixel nuclei on a 16-px grid, radiusPx 24, maximumNucleusSizePx 4, with `growth(Propagation).intensityWeight(1.0)` (extend `expandCells(...)` with an optional growth/weight), run through `expectExpandCellsBounded` so the meter checks the declared 509 holds.

- [ ] **Step 2: Run** the ExpandCells filter; Expected: new tests FAIL (growth ignored).
- [ ] **Step 3: Implement** the branch: after seeds/blocked are built, `if (growth_ == CellGrowth::Propagation) { plane buffer; detail::propagateLabels(kName, seeds, blocked, plane, width, height, weight_.value_or(0.0), radius_, labels) } else { labelledDistance as today }`, then the existing post-pass (seeds keep their anchor, blocked → -1). Update the `kBytesPerPixel` comment.
- [ ] **Step 4: Run** the ExpandCells filter, the stage test target and the working-set segment target; Expected: PASS.
- [ ] **Step 5: Commit** `git add src/algorithm/segment/expand_cells.cpp tests/algorithm/test_expand_cells.cpp tests/workspace/test_expand_cells_stage.cpp tests/algorithm/test_working_set_segment.cpp && git commit -m "feat(algorithm): segment.expand_cells Propagation growth: cheapest path over the cytoplasm plane, exact at every tile size"`

### Task 4: Documentation

**Files:**
- Modify: `include/slideio/processor/algorithm/segment/segment.hpp` (the `makeExpandCells` brief: a "Propagation growth" paragraph with the rule, the weight's unit and guidance, the octagonal note, the halo argument's one sentence), `docs/superpowers/specs/sds/06-algorithm.md` (§6.2 key rows for `growth` and `intensityWeight` after the `expand_cells` rows ~241; §6.7 "### `segment.expand_cells`" step 2 gains the Propagation rule and a "Tile invariance in Propagation" paragraph; §6.9/§6.10 rows; the working-set table row ~334 gains the Propagation line), `docs/requirements.md` (UR-SEG-16 (Should) after UR-SEG-15, acceptance = the dim gap, the limit, the octagon, three tile sizes; "Changes in 0.32" at the top in the style of 0.31; the catalog count unchanged), `docs/traceability.md` (rows UR-SEG-16 → SDS §6.7, tests), `docs/roadmap-mcp.md` (row 1.4 "*Done (library: `growth = Propagation` on `segment.expand_cells`; bindings follow-up: `ihc_scoring.py` options).*"), create `docs/algorithms/cell-propagation.md` (short: the cost, the weight rule w ≈ R / (2 · contrast), stopping is the limit's job, weight 0 octagonal, when to prefer Distance).
- [ ] **Step 1: Write** the texts; every figure or rule copied from the design §4.
- [ ] **Step 2: Check** `grep -n "UR-SEG-16" docs/requirements.md docs/traceability.md docs/superpowers/specs/sds/06-algorithm.md` shows each; the header compiles (`./run-tests.sh` build only or the ExpandCells filter).
- [ ] **Step 3: Commit** `git add include/slideio/processor/algorithm/segment/segment.hpp docs/superpowers/specs/sds/06-algorithm.md docs/requirements.md docs/traceability.md docs/roadmap-mcp.md docs/algorithms/cell-propagation.md && git commit -m "docs(sds),docs: Propagation growth of segment.expand_cells; UR-SEG-16; roadmap 1.4 done"`
