# Neighbour queries (`object.neighbours`) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A new object rule `object.neighbours` records, for each selected object, the count of pool objects within a radius (edge to edge), the touching count, the nearest edge distance and the centroid distance to that neighbour, with `.um` twins, an optional pool layer and an optional class filter exact to a `threshold_classes` stage; documented and traced.

**Architecture:** A polygon-distance helper (internal) and a shared unrounded-centroid helper; the rule in `src/workspace/rules/neighbours.cpp` beside `score.cpp`, registered in `builtin_rules.cpp`, running one R-tree query per object through `RuleContext::objects()`; tests under `tests/workspace/`; documents at every site the design lists.

**Tech Stack:** C++17, GoogleTest, CMake (MSVC locally; GCC/Clang `-Werror` in CI), the existing object-stage framework.

**Spec:** `docs/superpowers/specs/2026-12-31-neighbour-queries-design.md`.

## Global Constraints

- Rule name `object.neighbours`. Parameters exactly: `radiusPx` (real, required, finite, > 0), `layer` (text, default `""`), `label` (text, default `""`), `labelledBy` (text, default `""`), `classMeasurement` (text, default `"class"`), `prefix` (text, default `"neighbours"`, non-empty, not ending in a dot). Read with `detail::BagReader` as `score.cpp` does; the declarations oracle (`tests/algorithm/test_declarations_oracle.cpp`) covers rules automatically through `isRule`/`createRule`.
- Measurements per selected object: `<prefix>.count`, `<prefix>.touching` (Dimensionless, always); `<prefix>.distance`, `<prefix>.centroidDistance` (Pixels) with `<prefix>.distance.um`, `<prefix>.centroidDistance.um` (Micrometres, value × pixel size) only when `context.pixelSizeMicrometres()` is true; the four distance values only when count > 0.
- Edge distance: the smallest distance between any two edges of the two polygons, every ring (holes included); 0 when a lattice vertex of one lies inside or on the other, or edges intersect. Point-in-polygon on the lattice vertex with boundary = inside (not `Polygon::contains`, which tests pixel centres).
- Candidates: `ObjectQuery().layer(pool).intersecting(box grown by floor(radiusPx) + 1).visibility(StageVisibility::CompletedOnly)` (the query may leave out objects whose box only touches the grown box, so a growth of exactly `ceil` misses a neighbour at an integer distance equal to the radius), plus `.label(labelId)` with a class filter; the object itself (same `ObjectId`) never counts; a candidate is dropped when `boxDistance > radiusPx`; with a class filter a candidate counts only when `view(C).assertedMeasurement(classMeasurement, labelledBy, v)` is true and `floor(v)` equals the index of `label` in the classifier's `classes`.
- Tie for the nearest neighbour: the smaller `ObjectId`.
- Centroid distance: between area-weighted unrounded centroids (the arithmetic of `centroidOf` in `src/algorithm/detail/measurement_finish.cpp`, moved to a shared header), not `Polygon::centroid()`.
- Refusals before the run, by name, following `score.cpp`'s `refuse(key, problem)` texts (an empty `classMeasurement` is refused too, as in `object.score`; a NaN `radiusPx` is refused by `OperationParameters::setDouble` before the rule sees it): `layer` set but not declared with `readsLayer`, or not in the workspace; `labelledBy` set but not declared with `dependsOn`, not in the workspace, not an `object.threshold_classes` stage, or its `classes` lacking `label` (the message lists the classes it has); `label` without `labelledBy`; `labelledBy` without `label`; `radiusPx` not finite or ≤ 0; empty `prefix` or a `prefix` ending in a dot.
- Visibility `CompletedOnly`; the cancellation token checked in every `apply`.
- No `std::optional` or `std::string` in public headers (nothing public changes here except none; the rule is internal).
- GCC/Clang `-Werror` clean (only MSVC locally: avoid unused variables and parameters, sign comparisons, implicit conversions).
- Documents: short declarative sentences, no em-dashes, every statement true of the code.
- Build before testing: `cmake --build build --config Release --parallel 8`, then `./run-tests.sh -R '<regex>'` (it does not build). Filters: `'^workspace\.PolygonDistance\.'`, `'^workspace\.ObjectNeighbours\.'`, `'OperationCatalog|DeclarationsOracle|public_headers'`, and the full suite `./run-tests.sh` (about 8 minutes) before the final review. One build or test process at a time.
- Commit by explicit paths only; never `git add -A`. The untracked `build.log`, `tmp/` and `docs/algorithms/tissue-detection.md` belong to the user and are never staged.

## Review Focus

1. Two polygons whose vertices are all outside each other but whose edges cross (a spike through a side): distance 0 from the segment intersection test, never a small positive number (Task 1 unit test).
2. A candidate whose bounding box lies within the radius but whose outline does not: counted out; and one whose box is farther than the radius is pruned without a polygon computation (Task 2 hand scene has both).
3. The object's own row is returned by the R-tree query for its own box: it must never count itself, including as "touching" (Task 2 test).
4. A class filter where another stage asserted the same label on a pool object: not counted, since the classifier's asserted bin is the test (Task 3 test).
5. A pool object of a stage that is stale or still running: not a neighbour under `CompletedOnly`; after the classifier re-runs the neighbours stage is stale and re-runs (Task 3 staleness test).

---

### Task 1: Geometry helpers: edge distance and the shared centroid

**Files:**
- Create: `src/workspace/rules/detail/polygon_distance.hpp`, `src/workspace/rules/detail/polygon_distance.cpp`
- Create: `src/algorithm/detail/polygon_centroid.hpp`, `src/algorithm/detail/polygon_centroid.cpp` (the `centroidOf` and `readRing` helpers moved out of `measurement_finish.cpp`, which then includes the header; behaviour unchanged)
- Modify: `src/algorithm/detail/measurement_finish.cpp`, `src/algorithm/CMakeLists.txt`, `src/workspace/CMakeLists.txt` (add the sources; `rules/detail/polygon_distance.cpp` needs no algorithm include path), `tests/workspace/CMakeLists.txt`
- Test: `tests/workspace/test_polygon_distance.cpp`

**Interfaces:**
- Produces (namespace `slideio::processor::detail`):
  - `double edgeDistance(const Polygon& a, const Polygon& b);` 0 when they touch, cross or one lies inside the other; every ring counts.
  - `double boxDistance(const Rect64& a, const Rect64& b);` 0 when the boxes overlap or touch (`Rect64` has `x, y, width, height`, `right()`, `bottom()`).
  - `void centroidOf(const Polygon& polygon, double& cx, double& cy);` as today in `measurement_finish.cpp`, now in `polygon_centroid.hpp`.

- [ ] **Step 1: Write the failing tests** `tests/workspace/test_polygon_distance.cpp`, suite `PolygonDistance` (helper `square(x0, y0, x1, y1)` building a `Polygon` with one ring; `withHole(outer, hole)`):

```cpp
TEST(PolygonDistance, SeparatedSquares) {        // (0,0)-(10,10) and (13,0)-(23,10): 3
TEST(PolygonDistance, DiagonalCorners) {         // (0,0)-(10,10) and (13,13)-(20,20): sqrt(18)
TEST(PolygonDistance, SharedEdgeIsZero) {        // (0,0)-(10,10) and (10,0)-(20,10)
TEST(PolygonDistance, SharedVertexIsZero) {      // (0,0)-(10,10) and (10,10)-(20,20)
TEST(PolygonDistance, ContainedIsZero) {         // (0,0)-(20,20) and (5,5)-(10,10), both orders
TEST(PolygonDistance, CrossingIsZero) {          // (0,0)-(10,10) and (5,5)-(15,15)
TEST(PolygonDistance, SpikeThroughASideIsZero) { // a thin triangle (12,4),(12,6),(-2,5) crossing the square's right side with no vertex inside
TEST(PolygonDistance, InsideAHoleMeasuresToTheHole) { // outer (0,0)-(30,30) with hole (10,10)-(20,20); inner square (13,13)-(17,17): 3
TEST(PolygonDistance, VertexJustOutsideADiagonalEdge) { // triangle (0,0),(10,0),(0,10) and square (6,6)-(16,16): the vertex (6,6) is outside the hypotenuse x+y=10 by 2/sqrt(2); expect sqrt(2), not 0
TEST(PolygonDistance, Symmetric) {               // edgeDistance(a,b) == edgeDistance(b,a) over the scenes above
TEST(PolygonDistance, BoxDistance) {             // overlapping 0, touching 0, side by side 3, diagonal sqrt(18)
TEST(PolygonDistance, CentroidOfMatchesMeasurementFinish) { // a square's centroid is (x0+x1)/2 exactly; an L shape against a hand value
```

- [ ] **Step 2: Run them to verify they fail** (build, then `./run-tests.sh -R '^workspace\.PolygonDistance\.'`). Expected: the test target does not compile or the tests fail.

- [ ] **Step 3: Implement** `polygon_distance.cpp`: `boxDistance` from the per-axis gaps; `edgeDistance`: read every ring of both polygons (closed rings; a ring of one point is a zero-length segment); if any vertex of `a` is inside or on `b` (an own even-odd lattice test that returns true on the boundary) or any of `b` inside or on `a`, return 0; else the minimum over edge pairs of the segment distance (0 on intersection, else the minimum of the four point-to-segment distances). Move `centroidOf`/`readRing` into `polygon_centroid.hpp/.cpp` and include it from `measurement_finish.cpp`.

- [ ] **Step 4: Run the tests and the measurement tests that pin centroids** (`-R '^workspace\.PolygonDistance\.|Centroid|Measure'`). Expected: PASS, and the existing centroid tests unchanged.

- [ ] **Step 5: Commit.**

```bash
git add src/workspace/rules/detail/polygon_distance.hpp src/workspace/rules/detail/polygon_distance.cpp src/algorithm/detail/polygon_centroid.hpp src/algorithm/detail/polygon_centroid.cpp src/algorithm/detail/measurement_finish.cpp src/algorithm/CMakeLists.txt src/workspace/CMakeLists.txt tests/workspace/CMakeLists.txt tests/workspace/test_polygon_distance.cpp
git commit -m "feat(workspace): edge distance between polygons; the unrounded centroid shared"
```

### Task 2: The rule, without the class filter

**Files:**
- Create: `src/workspace/rules/neighbours.cpp`
- Modify: `src/workspace/rules/builtin_rules.hpp` (`makeNeighboursFactory`), `src/workspace/rules/builtin_rules.cpp` (register `"object.neighbours"`), `src/workspace/CMakeLists.txt` (source; add `rules/neighbours.cpp` to the `set_source_files_properties` line that gives the rules `src/algorithm` on their include path), `tests/workspace/CMakeLists.txt`
- Test: `tests/workspace/test_object_neighbours.cpp`

**Interfaces:**
- Consumes: Task 1's helpers; `ObjectRule`, `RuleContext`, `ObjectView`, `StageDeclarationView` (`include/slideio/processor/pipeline/object_rule.hpp`); `BagReader` (`algorithm/detail/bag.hpp`); `ParameterDescriptor::real/text`.
- Produces: the rule with the parameters of the Global Constraints (`label`, `labelledBy`, `classMeasurement` accepted and validated for presence pairing in this task; their filtering is Task 3), the measurements, `ObjectRuleFactoryPtr makeNeighboursFactory()`.

- [ ] **Step 1: Write the failing tests**, suite `ObjectNeighbours`, with a `Fixture` modelled on `test_object_score.cpp` (a workspace over a blob slide, layers imported from GeoJSON squares, a stage declared with `selectsObjects(ObjectQuery().layer(cells)).objectRule("object.neighbours", parameters)`, run with `StageRunner`, figures read back as asserted measurements of the stage). The hand scene, 10 × 10 squares in layer `cells` named by anchor: A (0,0), B (13,0) [3 from A], C (10,20) [touches nothing; 10 below A's bottom edge], D (30,0) [17 from B, box within radius 20 of B but outline 17], E (200,200) isolated.

```cpp
TEST_F(ObjectNeighboursTest, CountsAndDistancesByHand) {
    // Squares A (0,0)-(10,10), B (13,0)-(23,10), C (10,20)-(20,30), D (30,0)-(40,10), E (200,200)-(210,210).
    // Edge distances: A-B 3, A-C 10 (C starts 10 below A's bottom edge, overlapping in x), B-C 10, B-D 7, A-D 20.
    // radius 3:  A {count 1, touching 0, distance 3, centroidDistance 13}; B {1, 0, 3, 13}; C, D, E {0, 0, no distances}
    // radius 10: A {2, 0, 3, 13}; B {3, 0, 3, 13}; C {2, 0, 10, ...}; D {1, 0, 7, 17}; E {0, 0}
    // The implementer derives every figure from the coordinates and writes it as a literal with the derivation in a comment.
}
TEST_F(ObjectNeighboursTest, TouchingAlongAnEdgeIsCountedAtDistanceZero)   // add F (10,0)-(20,10) sharing A's right edge: A.touching 1, A.distance 0
TEST_F(ObjectNeighboursTest, NeverCountsItself)                            // every count excludes the object; an isolated object has count 0 and touching 0 and no distance
TEST_F(ObjectNeighboursTest, DistancesAbsentWithoutANeighbour)             // E: no <prefix>.distance, no <prefix>.centroidDistance asserted
TEST_F(ObjectNeighboursTest, BoxWithinRadiusButOutlineBeyondIsNotCounted)  // a thin diagonal bar (13,19),(14,20),(30,4),(29,3) beside A: its box (13..30, 3..20) is 3 from A's box, its outline sqrt(72), about 8.49, from A's corner (10,10), pinned exactly by the test; not counted at radius 5, counted at radius 10
TEST_F(ObjectNeighboursTest, MicrometreTwinsWhenThePixelSizeIsKnown)       // pixel size 0.5 um: .um twins equal half; without a pixel size no twin
TEST_F(ObjectNeighboursTest, AnotherLayerAsThePool)                        // layer "nuclei" imported inside the cells: a cell's own nucleus is touching (distance 0); `layer` needs readsLayer
TEST_F(ObjectNeighboursTest, PrefixNamesTheMeasurements)                   // prefix "near" -> near.count etc.
TEST_F(ObjectNeighboursTest, RefusedBeforeTheRun)                          // parametrised: radiusPx 0, -1, NaN; layer undeclared; layer unknown; label without labelledBy; labelledBy without label; prefix "" and "x."
TEST_F(ObjectNeighboursTest, TheCatalogDescribesTheRule)                   // OperationCatalog::instance().isRule("object.neighbours"); six parameters by name; correctnessReference names docs/algorithms/neighbours.md
```

- [ ] **Step 2: Run them to verify they fail** (`-R '^workspace\.ObjectNeighbours\.'`).

- [ ] **Step 3: Implement** `neighbours.cpp` after `score.cpp`'s shape: `Values`, `refuse`, `checkValues`, `NeighboursRule` (`validate`, `prepare`, `apply` as the design §6.1 says, class filter hooks left for Task 3 but `label`/`labelledBy` pairing refused in `checkValues`), `NeighboursFactory` with descriptors and `correctnessReference` `"docs/algorithms/neighbours.md"`, `makeNeighboursFactory`; register it.

- [ ] **Step 4: Build, run the suite filters** `'^workspace\.ObjectNeighbours\.'` and `'OperationCatalog|DeclarationsOracle|public_headers'`. Expected: PASS (the oracle picks the new rule up by itself; if it refuses a default, the descriptor is wrong, not the oracle).

- [ ] **Step 5: Commit.**

```bash
git add src/workspace/rules/neighbours.cpp src/workspace/rules/builtin_rules.hpp src/workspace/rules/builtin_rules.cpp src/workspace/CMakeLists.txt tests/workspace/CMakeLists.txt tests/workspace/test_object_neighbours.cpp
git commit -m "feat(workspace): object.neighbours: neighbours within a radius, edge to edge, with the nearest distances"
```

### Task 3: The class filter, brute force and tiling

**Files:**
- Modify: `src/workspace/rules/neighbours.cpp`
- Test: `tests/workspace/test_object_neighbours.cpp`

**Interfaces:**
- Consumes: `RuleContext::stageRule(StageId, const char*&, OperationParameters&)` and `OperationParameters::getStringArray` for the classifier's `classes`; `ObjectView::assertedMeasurement(name, stage, out)`; `LabelResolver::find`.
- Produces: the complete rule.

- [ ] **Step 1: Write the failing tests.**

```cpp
TEST_F(ObjectNeighboursTest, OnlyTheNamedClassCounts)
    // cells carry a producer measurement "score"; a threshold_classes stage "classify" with cutoffs {0.5} classes {"negative","positive"};
    // label "positive", labelledBy "classify": counts over positives only; a negative neighbour at distance 1 is ignored
TEST_F(ObjectNeighboursTest, TheSameLabelFromAnotherStageDoesNotCount)
    // a second rule stage (the test-support rule that asserts a label by name, or threshold_classes under another name on another measurement)
    // puts "positive" on a cell the classifier called negative: not counted
TEST_F(ObjectNeighboursTest, AClassNobodyHasGivesZeroEverywhere)
    // classes {"negative","positive"} but every score is below the cut-off: counts 0, no distances, the run succeeds
TEST_F(ObjectNeighboursTest, ClassifierRefusals)
    // labelledBy not in dependsOn; labelledBy unknown; labelledBy a stage with another rule (object.score); label not among the classifier's classes: the message lists them
TEST_F(ObjectNeighboursTest, StaleWithTheClassifier)
    // re-declare classify with other cut-offs and run: the neighbours stage is stale and re-running it changes the counts
TEST_F(ObjectNeighboursTest, AgreesWithAllPairs)
    // 300 random convex polygons (hulls of 6 random points in a 20 px disc, placed on a 2000 x 2000 field, seed fixed), radius 25:
    // for every object count/touching/distance/centroidDistance from an all-pairs loop over edgeDistance equal the stage's figures
TEST_F(ObjectNeighboursTest, IdenticalAtTwoTileSizes)
    // a segmentation stage over the blob slide (as test_expand_cells_stage.cpp builds one) at tile sizes 64 and 257 into two workspaces;
    // the neighbours figures of every object (matched by anchor) are identical
```

- [ ] **Step 2: Run them to verify they fail.**

- [ ] **Step 3: Implement** the class filter: `validate` reads the classifier's rule and parameters through `stageRule`, refuses a non-`threshold_classes` rule, finds `label` in its `classes` (refuses listing them); `prepare` stores the bin index, the `LabelId` (`find`; invalid → empty pool: `apply` asserts 0 and 0 and returns true); `apply` adds `.label(labelId)` to the query and the asserted-bin check per candidate.

- [ ] **Step 4: Build; run `'^workspace\.ObjectNeighbours\.|^workspace\.PolygonDistance\.'`; then the full suite** `./run-tests.sh`. Expected: all pass.

- [ ] **Step 5: Commit.**

```bash
git add src/workspace/rules/neighbours.cpp tests/workspace/test_object_neighbours.cpp
git commit -m "feat(workspace): object.neighbours counts a class exactly to its classifier; all-pairs and tiling checks"
```

### Task 4: Documents

**Files:**
- Create: `docs/algorithms/neighbours.md`
- Modify: `docs/superpowers/specs/sds/06-algorithm.md` (§6.11: an `object.neighbours` subsection in the format of `object.score`; the rule count where §6.11's introduction or §6.10 states it), `docs/requirements.md` (new section 9c "Spatial relations" with UR-SPA-1; a "Changes in 0.34" block at the top in the format of 0.33; the test file named in the acceptance), `docs/traceability.md` (rows for `tests/workspace/test_polygon_distance.cpp` and `test_object_neighbours.cpp` generated the way the existing workspace rows are), `docs/roadmap-mcp.md` (row 2.1 "*Done (library: `object.neighbours` ...; bindings follow).*"; row 1.5's "bindings and the example follow" becomes "bindings main f71cb9e, 2026-12-31"), `src/workspace/rules/neighbours.cpp` (only if the description or `correctnessReference` text needs to match the document)

**Interfaces:**
- Consumes: the rule as built (Tasks 2 and 3), the test names (Task 3), the design.

- [ ] **Step 1: Write `docs/algorithms/neighbours.md`** in the voice of `docs/algorithms/scoring.md`: purpose; the relation (edge to edge, touching, holes, cuts); the figures and units (twins); the pool (own layer, another layer, a class exact to its classifier, what a label nobody has gives); choosing the radius (in level-0 pixels; the examples convert from µm); what touching means for an expanded cell layer (§6.5 of the design); complexity (per object one R-tree query over the grown box, candidates × polygon size; a radius far larger than the cells is allowed and slow); staleness; the tests that pin each statement, by name.
- [ ] **Step 2: SDS 06 §6.11 subsection**: requirements line (UR-SPA-1, UR-STG-14), the parameter table, the algorithm in the format of `object.score`, the refusals, "Verified by" test names.
- [ ] **Step 3: Requirements and traceability**: UR-SPA-1 (Must) with acceptance naming the two test files; the 0.34 changes block; traceability rows; roadmap rows 2.1 and 1.5.
- [ ] **Step 4: Check every number, name and claim against the code and the tests** (parameter names and defaults, measurement names, units, refusal texts, test names). Run `'OperationCatalog|DeclarationsOracle'` if `neighbours.cpp` changed.
- [ ] **Step 5: Commit.**

```bash
git add docs/algorithms/neighbours.md docs/superpowers/specs/sds/06-algorithm.md docs/requirements.md docs/traceability.md docs/roadmap-mcp.md
git commit -m "docs: object.neighbours at every site; UR-SPA-1; roadmap 2.1 done"
```
