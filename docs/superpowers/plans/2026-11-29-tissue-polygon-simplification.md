# Tissue Outline Simplification Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Two opt-in parameters on `segment.tissue_detect` — `simplifyTolerancePx` and `minimumHoleAreaPx` — that store simplified, valid tissue polygons with small holes (and their islands) removed.

**Architecture:** A topology-preserving Douglas–Peucker helper (`src/algorithm/detail/ring_simplify.*`) runs inside the existing per-object hook `Operation::finishObject()`, through `MeasurementPlan`, on objects that are already whole or merged — so tile invariance follows. `ObjectFinishContext` gains `levelScale` so the tolerance, given in analysis-level pixels, converts to level-0 pixels.

**Tech Stack:** C++17, CMake (Visual Studio 17 2022 on Windows), Google Test, ctest via `./run-tests.sh` (Git Bash).

**Spec:** `docs/superpowers/specs/2026-11-29-tissue-polygon-simplification-design.md` (commit 8b189f8). Executors read it; where this plan and the spec differ, the spec wins.

## Global Constraints

- Work on branch `feat/tissue-simplify` from local `main` (8b189f8). Do not push.
- Build: `cmake --build build --config Release`. Tests: `./run-tests.sh` (default suite must stay green; it was 1,482 tests with 4 skipped and 1 disabled on 413be80).
- With `simplifyTolerancePx == 0` and `minimumHoleAreaPx == 0`, objects are bit-identical to today and the parameter bag contains neither key.
- Parameter keys, verbatim: `simplifyTolerancePx` (double, default 0, finite, 0 to 64, analysis-level pixels); `minimumHoleAreaPx` (int, default 0, 0 to 2^53, square level-0 pixels). Each recorded in the bag only when > 0.
- Out-of-range values throw `InvalidArgumentError` naming the operation and the parameter, never the value.
- Finish order: remove holes with area < `minimumHoleAreaPx` (equal is kept) → simplify every remaining ring at `simplifyTolerancePx × levelScale` level-0 pixels → recompute `area`, `perimeter` (and `.um2`/`.um`) from the stored geometry → discard when final area < `max(minimumRegionAreaPx, minimumHoleAreaPx)`.
- Simplifier guarantees: output vertices are a subset of the ring's input vertices in cyclic order; every removed vertex is within the tolerance (Euclidean, level-0) of the output segment replacing it; each ring's topmost-leftmost vertex is kept; every coordinate occurring more than once in the polygon is kept before the normalising pass; no ring crosses itself or another; rings meet only at original contact points (vertex–vertex or, after normalisation, vertex-on-edge); holes stay inside; no ring below a positive-area triangle (else kept as traced); output passes `ringsAreNormalised`; deterministic, ties to the earlier vertex in ring order from the fixed start.
- `Polygon::anchor()` and the layer must not change (the `FinishingSink` debug assertion checks it).
- `ObjectFinishContext::levelScale` is a `double` appended after `level`, default member initialiser `1.0`. A tissue operation with tolerance > 0 that receives a non-finite or non-positive `levelScale` throws `InternalError`.
- No slide file name, path or other identifier in any committed file. Real-slide tests read the path from an environment variable.
- Messages never carry coordinates or values (existing convention: they could carry clinical data).
- All AI-generated code is human-reviewed before merge (org policy).

## Review Focus

1. **Two holes touching each other at one point**, at a tolerance larger than the holes: the shared point stays and the holes do not cross. Pinned in Task 2, `RingSimplify.HolesTouchingAtAPointStayApart`.
2. **A region much smaller than the tolerance** (e.g. a 3×3 speck at tolerance 64): kept as traced, not collapsed or dropped by the simplifier. Pinned in Task 2, `RingSimplify.TinyRingKeptAsTraced`, and Task 4, `TissueDetect.TinyRegionAtLargeTolerance`.
3. **A contact vertex that becomes collinear** after its neighbours are simplified away: the normalising pass removes it and the result is still valid. Pinned in Task 2, `RingSimplify.CollinearContactVertexNormalised`.
4. **All holes removed, then simplified**: the object ends with only its outer ring, `area` equals the outer ring's simplified area. Pinned in Task 3, `MeasurementFinish.AllHolesRemovedThenSimplified`.
5. **An analysis level whose scale is not a power of two**: the tolerance converts with the actual scale. Pinned in Task 4, `TissueDetect.ToleranceScalesWithLevel`, which uses the synthetic scene's level scales as reported by `LevelSelector` rather than assuming 2^level.

---

### Task 1: Validity checker and the plain simplifier

**Files:**
- Create: `src/algorithm/detail/ring_simplify.hpp`, `src/algorithm/detail/ring_simplify.cpp`
- Create: `tests/algorithm/support/polygon_validity.hpp`, `tests/algorithm/support/polygon_validity.cpp`
- Create: `tests/algorithm/test_ring_simplify.cpp`
- Modify: `src/CMakeLists.txt` (add the new source to the engine's algorithm sources, next to `measurement_finish.cpp`), `tests/algorithm/CMakeLists.txt` (add the test and support files to `slideio_processor_algorithm_tests`)

**Interfaces:**
- Produces:
  - `namespace slideio::processor::detail { Polygon simplifyPolygon(const Polygon& polygon, double toleranceLevel0Px); }` — returns the input unchanged when `toleranceLevel0Px <= 0`. Throws `InvalidArgumentError` for a non-finite tolerance.
  - Test-only: `namespace slideio::processor::testsupport { bool polygonIsValid(const Polygon& polygon, std::string* why); }` — brute-force O(n²) segment checks: each ring simple; rings meet only at points; every hole inside an outer ring (point-in-ring of a hole vertex not on the outer ring); each ring ≥ 3 vertices and positive area. Contacts that are vertex–vertex or vertex-on-edge are allowed; proper crossings and shared segments of positive length are not. Independent of the simplifier.
  - Test-only: `double maxDeviation(const Polygon& input, const Polygon& output)` in the same support file — the largest distance from a removed input vertex to the output segment that replaced it; requires the subset property, and reports failure (returns +infinity) if it does not hold.

- [ ] **Step 1: Write the failing tests** in `tests/algorithm/test_ring_simplify.cpp`:
  - `RingSimplify.ZeroToleranceIsIdentity` — any polygon at tolerance 0 compares equal ring by ring.
  - `RingSimplify.StaircaseCollapsesAtToleranceOne` — a 40-step staircase triangle (vertices (0,0) … stepping (1,0),(0,1) to (40,40), closed through (0,40)): at tolerance 1.0 the output has exactly the 3 corner vertices; `maxDeviation <= 1.0`.
  - `RingSimplify.SubsetInCyclicOrder` — for the staircase and a random lattice blob (seeded `std::mt19937 rng(12345)`, a 4-connected blob traced by `detail::traceRegions` or built from a label image via the existing `tests/algorithm/support` helpers), every output vertex is an input vertex and their order is the input's cyclic order.
  - `RingSimplify.ErrorBoundHolds` — the blob at tolerances 0.5, 1, 2, 4: `maxDeviation(in, out) <= tolerance`.
  - `RingSimplify.AnchorKept` — `out.anchor() == in.anchor()` for every case above, and each ring's first vertex is its topmost-leftmost.
  - `RingSimplify.NonFiniteToleranceThrows` — NaN and +inf throw `InvalidArgumentError`.
  - `PolygonValidity.DetectsCrossing` / `DetectsHoleOutside` / `AcceptsVertexContact` — the checker itself: a bow-tie is invalid; a hole outside its outer is invalid; a ring touching itself at one vertex is valid.

- [ ] **Step 2: Run to see them fail**

Run: `cmake --build build --config Release && ./build/bin/Release/slideio_processor_algorithm_tests.exe --gtest_filter="RingSimplify.*:PolygonValidity.*"`
Expected: link errors or FAIL (no `simplifyPolygon`).

- [ ] **Step 3: Implement `simplifyPolygon` (plain per-ring Douglas–Peucker, fixed vertices kept, no crossing checks yet) and the checker**

Per ring: rotate to start at the ring's topmost-leftmost vertex; mark fixed the start vertex and every vertex whose coordinate occurs more than once in the whole polygon; run Douglas–Peucker between consecutive fixed vertices (a ring with one fixed vertex: split at the vertex farthest from it first). Iterative, explicit stack — rings reach 500k vertices. Distances in double; tie to the earlier vertex.

- [ ] **Step 4: Run to see them pass** (same command). Expected: all PASS.

- [ ] **Step 5: Commit**

```bash
git add src/algorithm/detail/ring_simplify.* tests/algorithm/support/polygon_validity.* tests/algorithm/test_ring_simplify.cpp src/CMakeLists.txt tests/algorithm/CMakeLists.txt
git commit -m "algorithm: ring simplifier (Douglas-Peucker with fixed vertices) and a polygon validity checker for tests"
```

### Task 2: Topology preservation, collapse rule and normal form

**Files:**
- Modify: `src/algorithm/detail/ring_simplify.cpp`, `src/algorithm/detail/ring_simplify.hpp` (doc comment states all guarantees from Global Constraints)
- Test: `tests/algorithm/test_ring_simplify.cpp`

**Interfaces:**
- Consumes: `simplifyPolygon`, `polygonIsValid`, `maxDeviation` (Task 1); `detail::normaliseRings(Polygon&)` and `detail::ringsAreNormalised(const Polygon&)` from `src/pipeline/detail/fragment_merge.hpp`.
- Produces: `simplifyPolygon` with the full guarantee set; signature unchanged.

- [ ] **Step 1: Write the failing tests**
  - `RingSimplify.NarrowHoleNearOutlineDoesNotCross` — outer square 0..100; a hole 1 px from the outer edge, 60 px long, 2 px wide, with a 1-px staircase along it; at tolerance 4: `polygonIsValid(out)`, hole count unchanged.
  - `RingSimplify.TwoCloseHolesDoNotCross` — two staircase holes 1 px apart; tolerance 4; valid.
  - `RingSimplify.HolesTouchingAtAPointStayApart` — two holes sharing exactly one vertex; tolerance 8; valid and the shared coordinate present in both output holes (or on an edge of one after normalisation).
  - `RingSimplify.RingTouchingItselfKeepsContact` — an outer ring passing twice through one point (as `mergeFragments` produces); tolerance 4; valid.
  - `RingSimplify.TinyRingKeptAsTraced` — a 3×3 square with a 1-px notch, tolerance 64: output ring equals the normalised input ring.
  - `RingSimplify.CollinearContactVertexNormalised` — a case where a fixed contact vertex ends between two kept vertices on one line: output `ringsAreNormalised` and valid.
  - `RingSimplify.OutputIsNormalised` — every case in this file: `ringsAreNormalised(out)`.
  - `RingSimplify.Deterministic` — the random blob simplified twice gives equal output; the same blob built with each ring rotated to start elsewhere (then normalised) gives equal output.
  - `RingSimplify.RandomBlobsValid` — 200 seeded random lattice blobs with holes (seed 20261129), tolerances {0.5, 1, 2, 4, 8}: valid, normalised, `maxDeviation <= tolerance`, anchor kept.

- [ ] **Step 2: Run to see the topology cases fail** (filter `RingSimplify.*`). Expected: crossing cases FAIL `polygonIsValid`.

- [ ] **Step 3: Implement the refinement, the collapse rule and the normalising pass**

After the plain pass, check every kept shortcut segment against all other kept segments of the polygon (all rings) with a uniform-grid segment index; for each shortcut that properly crosses another segment, overlaps it, or passes on the wrong side of a contact point, restore the farthest removed vertex in its span (split) and recheck until no conflict remains. Then: any ring whose simplified area is ≤ 0 or has < 3 vertices is replaced by its input ring; finally `detail::normaliseRings(result)`. The refinement must terminate: each iteration restores at least one vertex, bounded by the input count.

- [ ] **Step 4: Run to see them pass** (filter `RingSimplify.*:PolygonValidity.*`). Expected: all PASS; `RandomBlobsValid` under 10 s in Release.

- [ ] **Step 5: Commit**

```bash
git add src/algorithm/detail/ring_simplify.* tests/algorithm/test_ring_simplify.cpp
git commit -m "algorithm: ring simplifier preserves topology, never collapses a ring, emits normalised rings"
```

### Task 3: `levelScale` in the finish context, and the outline step in `MeasurementPlan`

**Files:**
- Modify: `include/slideio/processor/pipeline/operation.hpp` (`ObjectFinishContext`; the `finishObject()` doc — relaxed contract, verbatim from spec §"API and contract changes")
- Modify: `src/pipeline/detail/finishing_sink.hpp`, `src/pipeline/detail/finishing_sink.cpp` (constructor takes `double levelScale`, stored in `context_`)
- Modify: `src/pipeline/executor.cpp` (pass `state.selector->scaleOfLevel(plan.level)` — use whatever accessor `LevelSelector` exposes for the plan's level; it is the same value `StageRunner::prepare` uses)
- Modify: `src/algorithm/detail/measurement_finish.hpp`, `src/algorithm/detail/measurement_finish.cpp`
- Test: `tests/algorithm/test_measurement_finish.cpp`, `tests/pipeline/test_executor.cpp`

**Interfaces:**
- Consumes: `simplifyPolygon` (Task 2).
- Produces:
  - `struct ObjectFinishContext { double pixelSizeMicrons; int32_t level; double levelScale = 1.0; };` — doc: "The analysis level's scale, level-0 pixels per level pixel; 1.0 by default."
  - `namespace detail { struct OutlineRules { int64_t minimumHoleAreaPx = 0; double simplifyTolerancePx = 0.0; }; }` in `measurement_finish.hpp`.
  - `MeasurementPlan(const MeasurementSelection& selection, double minimumAreaPx, double maximumAreaPx, bool keepHoles, const OutlineRules& outline = OutlineRules());` — existing callers compile unchanged.
  - `MeasurementPlan::finish` applies, when `keepHoles` and outline rules are set: holes below `minimumHoleAreaPx` removed → `simplifyPolygon(geometry, simplifyTolerancePx * context.levelScale)` → `area`/`perimeter` recomputed from the geometry whenever either step changed it → area filter with bound `max(minimumAreaPx, minimumHoleAreaPx)`. Throws `InternalError` ("levelScale must be finite and positive", no value) when `simplifyTolerancePx > 0` and `levelScale` is not finite or ≤ 0.

- [ ] **Step 1: Write the failing tests** in `tests/algorithm/test_measurement_finish.cpp`:
  - `MeasurementFinish.DefaultOutlineRulesChangeNothing` — existing fixtures through a plan built with and without `OutlineRules()`: identical records.
  - `MeasurementFinish.HoleBelowBoundRemovedEqualKept` — outer 0..100 square with holes of area 15 and 16; `minimumHoleAreaPx = 16`: the 15 is removed, the 16 kept; `area == 10000 - 16`.
  - `MeasurementFinish.AllHolesRemovedThenSimplified` — a staircase-edged outer with two small holes, hole bound above both, tolerance 1, `levelScale` 1: one ring left; `area` equals `record.geometry().area()`; `perimeter` equals `record.geometry().perimeter()`.
  - `MeasurementFinish.ToleranceUsesLevelScale` — the 40-step staircase at tolerance 0.25 with `levelScale` 4.0 gives the same geometry as tolerance 1.0 with `levelScale` 1.0.
  - `MeasurementFinish.RegionBoundIsMaxOfBoth` — region bound 50 / hole bound 100: a 4×20 (area 80) object discarded; region bound 100 / hole bound 50: discarded; region 50 / hole 0: kept.
  - `MeasurementFinish.IslandDiscardedWithItsHole` — object A: outer 0..100 with a 10×10 hole at (40,40); object B: a 4×4 island at (43,43). Hole bound 101, region bound 0: A has no holes, area 10000; B (area 16) is discarded by the bound `max(0, 101)`. Hole bound 100: A keeps its hole (area exactly 100 — the bound is inclusive).
  - `MeasurementFinish.IslandKeptWithItsHole` — object A: outer 0..200 with a 30×30 hole at (80,80); object B: a 12×12 island at (89,89). Hole bound 100, region bound 0: A keeps the hole, B (area 144 ≥ 100) is kept.
  - `MeasurementFinish.MicrometreFormsFollowStoredGeometry` — with pixel size 0.5, `area.um2 == area * 0.25` after simplification.
  - `MeasurementFinish.BadLevelScaleThrows` — tolerance 1 with `levelScale` 0, −1, NaN: `InternalError`; tolerance 0 with `levelScale` 0: no throw.
- [ ] In `tests/pipeline/test_executor.cpp`: `Executor.FinishContextCarriesLevelScale` — a recording operation whose `finishObject` stores the context it gets; a run at analysis level 1 of a synthetic two-level scene reports that level's scale (from the scene's own level info, not 2.0 hard-coded).

- [ ] **Step 2: Run to see them fail**

Run: `cmake --build build --config Release && ./build/bin/Release/slideio_processor_algorithm_tests.exe --gtest_filter="MeasurementFinish.*" && ./build/bin/Release/slideio_processor_pipeline_tests.exe --gtest_filter="Executor.FinishContextCarriesLevelScale"` (use the pipeline test executable's actual name from `tests/pipeline/CMakeLists.txt`).
Expected: compile errors / FAIL.

- [ ] **Step 3: Implement** the struct field, the sink and executor wiring, the `OutlineRules` overload and the steps in `finish()` in the order above. Do not touch the `keepHoles == false` path.

- [ ] **Step 4: Run to see them pass**, then the whole default suite: `./run-tests.sh`. Expected: all PASS (the existing aggregate initialisers `{0.0, 0}` still compile).

- [ ] **Step 5: Commit**

```bash
git add include/slideio/processor/pipeline/operation.hpp src/pipeline/detail/finishing_sink.* src/pipeline/executor.cpp src/algorithm/detail/measurement_finish.* tests/algorithm/test_measurement_finish.cpp tests/pipeline/test_executor.cpp
git commit -m "pipeline: finish context carries the level scale; MeasurementPlan removes small holes and simplifies outlines"
```

### Task 4: The two parameters on `segment.tissue_detect`

**Files:**
- Modify: `include/slideio/processor/algorithm/segment/segment.hpp` (`TissueDetectParameters` setters; `makeTissueDetect()` doc: finish order, units, islands, restriction band, raster disagreement, overlaps — content from the spec's "Consequences" section)
- Modify: `src/algorithm/segment/tissue_detect.cpp` (values struct, setters, validation, bag read and write, `MeasurementPlan` built with `OutlineRules`)
- Test: `tests/algorithm/test_tissue_detect.cpp`

**Interfaces:**
- Consumes: `MeasurementPlan(..., OutlineRules)` and `ObjectFinishContext::levelScale` (Task 3).
- Produces: `TissueDetectParameters& TissueDetectParameters::simplifyTolerancePx(double tolerancePx);` and `TissueDetectParameters& TissueDetectParameters::minimumHoleAreaPx(int64_t areaPx);` — keys `simplifyTolerancePx`, `minimumHoleAreaPx`.

- [ ] **Step 1: Write the failing tests** (use the file's existing `specOf`, `slideScene`, `expectSameObjects`, `ts::runEagerObjects`; set `closingRadiusPx(0)` wherever a test relies on small holes or specks, since the default closing of radius 2 fills them):
  - `TissueDetect.DefaultsUnchanged` — every existing scene in the file at defaults: objects equal to a run with both setters called with 0; `BrightfieldBagUnchanged` and the fluorescence bag tests still pass untouched.
  - `TissueDetect.KeysRecordedOnlyWhenSet` — bag lacks both keys at 0; has `simplifyTolerancePx == 1.5` and `minimumHoleAreaPx == 64` when set; typed and by-name bags equal (extend `TypedAndNamedBagsAreEqual` pattern).
  - `TissueDetect.RejectsBadOutlineParameters` — tolerance −1, NaN, +inf, 64.0001 and hole area −1, 2^53+1: `InvalidArgumentError` whose message names the parameter and contains no digits of the value; 64 and 2^53 accepted.
  - `TissueDetect.SimplifiedObjectsValidAndAnchored` — a synthetic slide with a ragged-edged tissue blob with holes at level 0, tolerance 2: every object `polygonIsValid`, ids equal to the unsimplified run's ids, fewer vertices in total.
  - `TissueDetect.SmallHolesAndIslandsRemoved` — a blob with a 4×4 glass hole containing a 1×1 tissue island and a 12×12 glass hole: hole bound 32 → the small hole and its island gone, the large hole kept, object count one less than at defaults.
  - `TissueDetect.TinyRegionAtLargeTolerance` — a lone 3×3 tissue speck, tolerance 64, region and hole bounds 0: kept, geometry equal to the default run's.
  - `TissueDetect.SimplifiedTilingInvariant` — the scene of `TilingInvariantAtThreeSizes`, tolerance 2 and hole bound 16: identical objects at tiles 1000, 256, 100 (4 workers) and 100 (1 worker).
  - `TissueDetect.ToleranceScalesWithLevel` — the scene of `LevelTwoAreasInLevelZeroPixels` at level 2, tolerance 1: every removed vertex within `1 × scale` level-0 px of its replacement (`maxDeviation`), where `scale` is the level's scale read from the scene, and not within `0.5 × scale` for at least one vertex (the conversion is applied, not skipped).

- [ ] **Step 2: Run to see them fail** — `--gtest_filter="TissueDetect.*"`. Expected: compile errors / FAIL.

- [ ] **Step 3: Implement** setters, `makeTissueDetect()` checks, `fromBag` reads, bag writes only when > 0, and the plan's `OutlineRules`. Update the operation's catalog test-description string (`tissue_detect.cpp`, the "Analytic: …" text) with one clause on simplification.

- [ ] **Step 4: Run to see them pass**, then `./run-tests.sh`. Expected: all PASS.

- [ ] **Step 5: Commit**

```bash
git add include/slideio/processor/algorithm/segment/segment.hpp src/algorithm/segment/tissue_detect.cpp tests/algorithm/test_tissue_detect.cpp
git commit -m "segment.tissue_detect: simplifyTolerancePx and minimumHoleAreaPx"
```

### Task 5: Requirements and design documents

**Files:**
- Modify: `docs/requirements.md` (version 0.17 → 0.18 with change-log line; new UR-SEG-10 verbatim from the spec; note under UR-SEG-4)
- Modify: `docs/superpowers/specs/sds/06-algorithm.md` (two rows in the `segment.tissue_detect` parameter table, in the style of the `mode` row; a subsection "Outline simplification" with the guarantees and the finish order; per-object working memory note: proportional to the object's vertex count, `workingSetBytesPerLevelPixel` unchanged)
- Modify: `docs/superpowers/specs/sds/05-pipeline.md` (the `finishObject` contract relaxation and `ObjectFinishContext::levelScale`)

**Interfaces:** none.

- [ ] **Step 1: Write the changes.** Every statement must match the code of Tasks 1–4; cite requirement ids as the documents already do.
- [ ] **Step 2: Verify**: `grep -n "UR-SEG-10" docs/requirements.md docs/superpowers/specs/sds/06-algorithm.md include/slideio/processor/algorithm/segment/segment.hpp` shows the requirement, the SDS reference and the header's `@par Requirements` line (add UR-SEG-10 there).
- [ ] **Step 3: Commit**

```bash
git add docs/requirements.md docs/superpowers/specs/sds/05-pipeline.md docs/superpowers/specs/sds/06-algorithm.md include/slideio/processor/algorithm/segment/segment.hpp
git commit -m "docs: UR-SEG-10 and SDS for tissue outline simplification"
```

### Task 6: Real-slide check and the gate report

**Files:**
- Create: `tests/algorithm/test_tissue_simplify_real.cpp` (in `slideio_processor_algorithm_tests`)
- Create: `docs/superpowers/specs/2026-11-29-tissue-polygon-simplification-gate.md`
- Modify: `tests/algorithm/CMakeLists.txt`

**Interfaces:**
- Consumes: everything above.

- [ ] **Step 1: Write `TissueSimplifyReal.SlideFromEnvironment`** — `GTEST_SKIP()` unless env `SLIDEIO_TISSUE_REAL_SLIDE` names a readable file (driver from env `SLIDEIO_TISSUE_REAL_SLIDE_DRIVER`, default `GDAL`). Runs `segment.tissue_detect` at defaults and with tolerance 1 and hole bound 256, at tile 256 and 1024, 4 workers. Asserts: every simplified object `polygonIsValid`; anchors of objects present in both runs unchanged; objects identical across the two tile sizes. Prints total vertices, largest object's vertices and the finish-step wall time via `RecordProperty` and stdout. No slide name in the file.
- [ ] **Step 2: Run it** on the owner's slide (path supplied at execution time, never committed):

Run: `SLIDEIO_TISSUE_REAL_SLIDE=<path> ./build/bin/Release/slideio_processor_algorithm_tests.exe --gtest_filter="TissueSimplifyReal.*"`
Expected: PASS; vertex totals of the same order as the spec's measurement (traced ≈ 558k on the measured slide; with tolerance 1 and hole bound 256 well below 128k).
- [ ] **Step 3: Write the gate report** — the measured vertex counts, the simplification wall time against the tissue stage's own wall time (spec target: well under it), and the restriction-mask benchmark figure re-measured with the simplified store if the owner wants it. Refer to the slide only as "the owner's single-level brightfield test slide".
- [ ] **Step 4: Run the default suite** `./run-tests.sh` — the new test is skipped without the variable.
- [ ] **Step 5: Commit**

```bash
git add tests/algorithm/test_tissue_simplify_real.cpp tests/algorithm/CMakeLists.txt docs/superpowers/specs/2026-11-29-tissue-polygon-simplification-gate.md
git commit -m "tests: env-gated real-slide check of tissue simplification; gate report"
```
