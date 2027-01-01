# Layer Overlap Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A catalog object rule `object.overlap` that records, per selected object, its intersection over union, matched fraction, overlapping count and coverage against one other layer, exactly on the pixel lattice, with an optional parent edge to the best match.

**Architecture:** A pixel-centre membership scanline in the engine (`src/workspace/rules/detail/pixel_runs.*`) turns a polygon into per-row runs over a window; run arithmetic gives areas, intersections and unions with memory proportional to the runs. The rule (`src/workspace/rules/overlap.cpp`) follows `object.relate`'s shape: parameters, `validate`, `prepare`, `apply`, a box query into the other layer, a small run cache keyed by candidate id.

**Tech Stack:** C++17, CMake, GoogleTest; no new dependency.

**Spec:** `docs/superpowers/specs/2027-01-01-layer-overlap-design.md`

## Global Constraints

- Build `cmake --build build --config Release --parallel 8`; tests `./run-tests.sh -R '<regex>'`; full suite `./run-tests.sh`; one build or test run at a time on the host. CI compiles GCC/Clang with `-Werror`.
- Membership: a pixel (x, y) belongs to a polygon exactly when `Polygon::contains(Point64{x, y})` is true (the pixel's centre inside by even-odd, with `contains`'s tie rule); every area, intersection and union is a count of such pixels at level 0.
- Figures per object, all asserted with `MeasurementUnit::None`: `<prefix>.count`, `<prefix>.iou`, `<prefix>.fraction`, `<prefix>.covered` as the design §5 defines them; ties in the best match go to the smaller id; `minimumIoU` gates the edge and the best figures only.
- Refusal texts have the shape `object.overlap: parameter '<key>' <problem>`; the selection's own layer: `object.overlap: parameter 'layer' is the selection's own layer`; `assignParent` with a layer that is not a proper ancestor of the selection's layer is refused with the text `object.relate` uses for the same case, with `object.overlap` in its place.
- The rule's catalog descriptor declares `layer` as a layer it reads (as `object.relate` declares `regions`), so the declarations oracle passes.
- Commit by explicit paths; never stage `build.log`, `tmp/`, `docs/algorithms/tissue-detection.md`.

## Review Focus

1. A non-empty outline whose membership count is 0 (a polygon thinner than a pixel, or a line): the object records four zeros, no division by zero (Task 2 test `AZeroAreaOutlineRecordsZeros`).
2. A MultiPolygon whose outer rings overlap: membership counts each pixel once, so `area` by membership differs from `Polygon::area()`; the figures use membership only (Task 1 test `OverlappingOuterRingsCountOnce`).
3. A candidate whose box intersects but whose pixels do not (diagonal neighbours): `count` 0 (Task 2 test `TouchingSquaresDoNotOverlap` and Task 3's two triangles on a diagonal).
4. Candidates of an unfinished stage are excluded (`CompletedOnly`) and a later completion makes the stage stale (Task 3 test `StaleWithTheOtherLayer`).
5. Boxes at large coordinates (near 2^31): the window arithmetic stays in int64 and the row loop covers only the window (Task 1 test `RunsAtLargeCoordinates`).

---

### Task 1: Pixel runs: membership scanline, areas, intersection, union

**Files:**
- Create: `src/workspace/rules/detail/pixel_runs.hpp`, `src/workspace/rules/detail/pixel_runs.cpp` (add to `src/workspace/CMakeLists.txt` beside `rules/detail/region_index.cpp`)
- Test: `tests/workspace/test_pixel_runs.cpp` (add to the workspace tests' CMake list as `test_object_relate.cpp` is)

**Interfaces:**
- Produces, in `namespace slideio::processor::detail`:
  ```cpp
  struct PixelRun { int64_t x0, x1; };              // half-open, absolute level-0 pixel x
  struct RowRuns {                                   // rows [y0, y0 + rows.size()), runs sorted and disjoint per row
      int64_t y0 = 0;
      std::vector<std::vector<PixelRun>> rows;
  };
  RowRuns membershipRuns(const Polygon& polygon, const Rect64& window);   // pixels of window whose centre is inside (== Polygon::contains per pixel)
  int64_t runsArea(const RowRuns& runs);                                  // sum of run lengths
  int64_t intersectionArea(const RowRuns& a, const RowRuns& b);           // pixels in both (windows may differ; absolute coordinates)
  void intersectInto(const RowRuns& a, const RowRuns& b, RowRuns& out);   // the runs of a ∩ b over a's window
  void unionInto(RowRuns& accumulator, const RowRuns& runs);              // accumulator ∪= runs, rows merged, runs kept sorted and disjoint (the accumulator's window grows to cover runs)
  ```
- Consumes: `Polygon` (`core/geometry.hpp`: `ringCount`, `ring(i)` points, `contains`, `boundingBox`), `Rect64`.

- [ ] **Step 1: Write the failing tests** (`tests/workspace/test_pixel_runs.cpp`, `// Requirements: UR-SPA-4`):

```cpp
TEST(PixelRuns, ARectangleByHand)                // rectangle (2,3)-(7,9) over window (0,0,10,10): rows 3..8 each one run [2,7); runsArea 30
TEST(PixelRuns, ARightTriangleMatchesContains)   // (0,0),(10,0),(0,10): runsArea 45; every pixel of the window agrees with Polygon::contains
TEST(PixelRuns, RandomPolygonsMatchContains)     // 200 random 12-vertex stars (the RandomShapes generator of test_object_relate.cpp, copied or shared), every third with a square hole, each over its box grown by 2: pixel-by-pixel equality with contains
TEST(PixelRuns, OverlappingOuterRingsCountOnce)  // two overlapping squares as two outer rings of one Polygon: runsArea == count of pixels contains() accepts (even-odd: the overlap is a hole) — the value the rule will use
TEST(PixelRuns, IntersectionOfTwoRunSetsMatchesBruteForce)   // two random stars over their own boxes: intersectionArea == count of pixels in both by contains
TEST(PixelRuns, UnionMergesRuns)                  // unionInto over three run sets: runsArea == brute-force count of pixels in any
TEST(PixelRuns, AWindowClipsTheRows)              // a star over a window covering half of it: runs only inside the window, equal to contains there
TEST(PixelRuns, RunsAtLargeCoordinates)           // a rectangle at (2^31 - 20, 2^31 - 20) size 10: runsArea 100, runs at the right x
```

- [ ] **Step 2: Run** `./run-tests.sh -R 'PixelRuns'`: fails to build (no header).
- [ ] **Step 3: Implement.** Scanline per row y in the window: the test line is y + 0.5; collect the crossings of every ring edge with that line (an edge crosses when exactly one endpoint's y is ≤ y + 0.5 — no vertex lies on a half-integer line, since vertices are integers); sort; each pair [xa, xb) of crossings marks the pixels whose centre x + 0.5 lies in it, i.e. x from ceil(xa − 0.5) to ceil(xb − 0.5) − 1, clipped to the window; the tie at a centre exactly on a crossing must follow `Polygon::contains` (read `src/core/geometry.cpp`'s `contains` and replicate its comparison; the random-polygon test enforces equality). Merge adjacent pairs. Intersection and union by a two-pointer walk over sorted runs per row.
- [ ] **Step 4: Run** `./run-tests.sh -R 'PixelRuns'`: all pass.
- [ ] **Step 5: Commit** `git add src/workspace/rules/detail/pixel_runs.hpp src/workspace/rules/detail/pixel_runs.cpp src/workspace/CMakeLists.txt tests/workspace/test_pixel_runs.cpp tests/workspace/CMakeLists.txt` (or wherever the test list lives); `git commit -m "feat: pixel runs: membership scanline, areas, intersections and unions of polygons on the pixel lattice"`.

---

### Task 2: The rule: figures, best match, edge

**Files:**
- Create: `src/workspace/rules/overlap.cpp` (registered in `src/workspace/rules/builtin_rules.cpp` after `object.density`; listed in `src/workspace/CMakeLists.txt` with the same `INCLUDE_DIRECTORIES` property as `rules/relate.cpp`)
- Test: `tests/workspace/test_object_overlap.cpp` (`// Requirements: UR-SPA-4, UR-STG-14`; fixture modelled on `ObjectRelate`: two sibling layers "a" (the selection) and "b" (the other), objects imported from GeoJSON collections as `collection()` builds them, a `run(def)` and `expectRefused(def, text)` helper, figures read back as `expectFigures` does)

**Interfaces:**
- Produces: the catalog rule `object.overlap` with parameters `layer` (text, required, declared as a read layer), `label`, `labelledBy`, `classMeasurement` (default "class"), `prefix` (default "overlap"), `minimumIoU` (real, default 0, inclusive 0..1), `assignParent` (boolean, default false); `makeOverlapFactory()` in `builtin_rules.cpp`'s list.
- Consumes: Task 1's `pixel_runs.hpp`; `RuleContext` (`objects().query(...)`, `edges().assertParent`, `parentOf`, `layerNamed`, `selectionLayer`, `cancellation`), `classifier_check.hpp`, the `ObjectQuery` builders as `relate.cpp` uses them.
- Per object A: `runsA = membershipRuns(A, box(A))`, `areaA = runsArea(runsA)`; if `areaA == 0`: assert four zeros and return. Query `layer` intersecting `box(A)`, `CompletedOnly`, class-filtered; per qualifying candidate B: `runsB` from the cache (`membershipRuns(B, box(B))`, cache the last `kKept` candidates by id, evicting the oldest; `kKept` and a run budget are the builder's), `I = intersectionArea(runsA, runsB)`; skip `I == 0`; `count++`; `iou = I / (areaA + areaB − I)`; track the best (greater iou, ties smaller id); `intersectInto(runsA, runsB, tmp); unionInto(coverage, tmp)`. Then `covered = runsArea(coverage) / areaA`; if `best.iou < minimumIoU`: `iou = fraction = 0`; else `fraction = I_best / areaA` and, with `assignParent` and no existing parent (`context.parentOf`), `edges().assertParent(A, best.id)`. Cancellation checked between candidates.

- [ ] **Step 1: Write the failing tests** (squares given as (x0, y0, x1, y1) on the corner lattice):

```cpp
TEST_F(ObjectOverlap, IdenticalSquares)          // a: (0,0,10,10); b: same → count 1, iou 1, fraction 1, covered 1
TEST_F(ObjectOverlap, HalfOverlappingSquares)    // a: (0,0,10,10); b: (5,0,15,10) → I 50: iou 50/150, fraction 0.5, covered 0.5, count 1
TEST_F(ObjectOverlap, ASquareInsideALargerOne)   // a: (2,2,6,6) (16 px); b: (0,0,10,10) → iou 0.16, fraction 1, covered 1
TEST_F(ObjectOverlap, TwoCandidatesCoverHalves)  // a: (0,0,10,10); b1: (0,0,5,10), b2: (5,0,10,10) → count 2, covered 1, iou 50/100 = 0.5 (both equal: the smaller id is best), fraction 0.5
TEST_F(ObjectOverlap, AHoleIsNotIntersection)    // a: (0,0,10,10) with hole (3,3,7,7) (84 px); b: (3,3,7,7) → I 0: count 0, zeros
TEST_F(ObjectOverlap, TouchingSquaresDoNotOverlap)   // a: (0,0,10,10); b: (10,0,20,10) → zeros, count 0
TEST_F(ObjectOverlap, NoCandidatesGiveZeros)     // b empty → zeros for every a
TEST_F(ObjectOverlap, AZeroAreaOutlineRecordsZeros)  // a: a polygon of zero area, e.g. (0,0),(10,0),(0,0) degenerate or a 1-wide sliver (0,0,0,10)? use (0,0),(10,0),(10,0) → four zeros, no throw
TEST_F(ObjectOverlap, MinimumIoUGatesTheBestFigures)  // HalfOverlapping with minimumIoU 0.5 → iou 0, fraction 0, count 1, covered 0.5
TEST_F(ObjectOverlap, AssignParentWritesTheEdgeToTheBest)   // layer b declared as the parent layer of a (ancestor layout); TwoCandidatesCoverHalves with assignParent true → a's parent is b1 (the smaller id)
TEST_F(ObjectOverlap, AssignParentKeepsAnExistingParent)    // a already has a parent (set by an earlier complete stage) → unchanged
TEST_F(ObjectOverlap, PrefixNamesTheMeasurements)     // prefix "ov" → ov.count, ov.iou, ov.fraction, ov.covered
```

- [ ] **Step 2: Run** `./run-tests.sh -R 'ObjectOverlap'`: the rule is unknown (refused at declare or run).
- [ ] **Step 3: Implement** the rule and its registration; the descriptor's `description` in the other rules' voice.
- [ ] **Step 4: Run** `./run-tests.sh -R 'ObjectOverlap|PixelRuns|OperationCatalog|DeclarationsOracle'`: all pass (the oracle's rule-reads check and the catalog count tests adapt if they pin the number of rules).
- [ ] **Step 5: Commit** `git add src/workspace/rules/overlap.cpp src/workspace/rules/builtin_rules.cpp src/workspace/CMakeLists.txt tests/workspace/test_object_overlap.cpp tests/workspace/CMakeLists.txt` (+ any catalog test adjusted); `git commit -m "feat: object.overlap: iou, fraction, count and coverage per object against another layer"`.

---

### Task 3: Class filter, refusals, staleness, cancellation, diagonals, many-to-one

**Files:**
- Modify: `src/workspace/rules/overlap.cpp`, `tests/workspace/test_object_overlap.cpp`

- [ ] **Step 1: Write the failing tests**:

```cpp
TEST_F(ObjectOverlap, OnlyTheLabelledClassCounts)     // a `threshold_classes` stage over b (as classRelating() in test_object_relate.cpp) with label/labelledBy: a candidate of the other class is ignored
TEST_F(ObjectOverlap, Refusals)                        // layer missing / not in readsLayers / the selection's own layer / label without labelledBy / labelledBy not in dependsOn / classMeasurement not "class" with labelledBy / minimumIoU 1.5 / prefix "" / assignParent with a sibling layer (the object.relate text with object.overlap) — each text asserted
TEST_F(ObjectOverlap, StaleWithTheOtherLayer)          // after the stage completes, re-running b's producer makes the overlap stage stale (the registry's staleness, as test_object_relate's staleness test shows)
TEST_F(ObjectOverlap, ACancelledTokenStopsTheRun)      // as ObjectRelate.ACancelledTokenStopsTheRun
TEST_F(ObjectOverlap, ADiagonalPolygonMatchesItself)   // a: triangle (0,0),(20,0),(0,20); b: the same → iou 1, fraction 1, covered 1
TEST_F(ObjectOverlap, TrianglesOnADiagonalDoNotOverlap) // a: (0,0),(20,0),(0,20); b: (20,0),(20,20),(0,20) → count 0
TEST_F(ObjectOverlap, TheCatalogDescribesTheRule)      // name, description, the seven parameters with their types and defaults, `layer` declared as read
TEST_F(ObjectOverlap, ManyCellsAgainstOneDetailedRegion)   // 2000 random cells (RandomShapes::cells) against one star of 20,000 vertices covering the field: the stage completes; every cell inside the star gets iou > 0; wall time under 10 s (a GTEST time check with a generous bound; the point is that the region is rasterised a bounded number of times, not 2000: count the cache misses through a test seam or assert the time)
```

- [ ] **Step 2: Run** `-R 'ObjectOverlap'`: the new cases fail.
- [ ] **Step 3: Implement** the class filter (`qualifies()` as relate's), the validation list of the design §5, the ancestor check for `assignParent`, the run cache with its budget.
- [ ] **Step 4: Run** `./run-tests.sh -R 'ObjectOverlap|PixelRuns|OperationCatalog|DeclarationsOracle|StageRegistry'`: all pass.
- [ ] **Step 5: Commit** `git add src/workspace/rules/overlap.cpp tests/workspace/test_object_overlap.cpp`; `git commit -m "feat: object.overlap: class filter, refusals, staleness, cancellation, diagonals, the run cache"`.

---

### Task 4: Documents

**Files:**
- Create: `docs/algorithms/overlap.md`
- Modify: `docs/requirements.md` (version 0.38; Changes entry "UR-SPA-4 added, layer overlap: ... (SDS 06-algorithm.md §6.11), so the v1 catalog stays at thirty-six operations"; the requirement after UR-SPA-3 in its form), `docs/superpowers/specs/sds/06-algorithm.md` (§6.11 subsection `object.overlap` after `object.density`, in the existing subsections' structure), `docs/superpowers/specs/sds/04-workspace.md` (where the object rules are listed by name), `docs/superpowers/specs/sds/08-class-diagrams.md` (only where rules are named), `docs/traceability.md` (rows for UR-SPA-4: `tests/workspace/test_pixel_runs.cpp` and `tests/workspace/test_object_overlap.cpp` with every test name), `README.md` (the rule list), `docs/roadmap-mcp.md` (row 2.5 "Done (library: `object.overlap` ...; the match summary with 6.3)"; row 2.4's "bindings follow" → "bindings shipped"), `docs/superpowers/specs/2027-01-01-layer-overlap-design.md` (an "As built" section for departures)

- [ ] **Step 1: Write `docs/algorithms/overlap.md`** in the voice of `docs/algorithms/relate.md`: purpose; membership by pixel centres (why not the shoelace area: diagonals; the triangle example 50 vs 55); the four figures with the hand cases of Task 2 as worked examples; which objects count (class filter; CompletedOnly); `minimumIoU` and `assignParent` (ancestor layers only); the search and its cost (box query, run cache); staleness; the test table.
- [ ] **Step 2: SDS 06 §6.11, SDS 04, SDS 08** as their neighbours read.
- [ ] **Step 3: Requirements, traceability, roadmap, README, the design's As built.**
- [ ] **Step 4: Check** every number, name and claim against the code and the tests; `for t in $(grep -o 'ObjectOverlap\.[A-Za-z]*\|PixelRuns\.[A-Za-z]*' docs/traceability.md | sort -u); do grep -q "${t#*.}" tests/workspace/test_object_overlap.cpp tests/workspace/test_pixel_runs.cpp || echo "missing $t"; done` prints nothing.
- [ ] **Step 5: Commit** `git add docs/algorithms/overlap.md docs/requirements.md docs/superpowers/specs/sds/06-algorithm.md docs/superpowers/specs/sds/04-workspace.md docs/superpowers/specs/sds/08-class-diagrams.md docs/traceability.md README.md docs/roadmap-mcp.md docs/superpowers/specs/2027-01-01-layer-overlap-design.md`; `git commit -m "docs: object.overlap: algorithm document, SDS, requirements 0.38, traceability, roadmap 2.5"`.
