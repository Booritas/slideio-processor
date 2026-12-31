# `object.relate` Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** The object rule `object.relate` attaches each selected object to the region of another layer that holds its anchor (a real parent edge) and records its signed distances to the nearest region boundary, tested, documented, with the rule interface able to write edges.

**Architecture:** `RuleContext` gains `edges()`, `parentLayer()` and `parentOf()`; `StageRuleContext` serves them from the store and `StageRunner::runObjects` binds and flushes the stage's `EdgeWriter`. A `RegionIndex` (a region's rings under a uniform segment grid, in a small LRU cache) answers outline and point distances fast. The rule follows `neighbours.cpp`'s shape: `Values`, `refuse`, `checkValues`, `RelateRule`, `RelateFactory`, registered in `builtin_rules.cpp`.

**Tech Stack:** C++17, MSVC locally (GCC/Clang `-Werror` in CI), CMake, GoogleTest, SQLite store.

**Spec:** `docs/superpowers/specs/2026-12-31-region-relation-design.md`.

## Global Constraints

- Rule name `object.relate`; source `src/workspace/rules/relate.cpp`; `correctnessReference` `"docs/algorithms/relate.md"`.
- Parameters, exactly: `regions` (text, required, non-empty), `label` (text, `""`), `labelledBy` (text, `""`), `classMeasurement` (text, `"class"`), `prefix` (text, `"region"`, non-empty, not ending in a dot), `assignParent` (bool, `true`), `maximumDistancePx` (real, absent; when present finite and > 0). Read with `detail::BagReader`; refusals by name follow `refuse(key, problem)` of `score.cpp`/`neighbours.cpp`; `labelledBy` without `label` refused; with `labelledBy`, `classMeasurement` must be `"class"`.
- Validation refuses: `regions` the workspace lacks or the stage does not declare with `readsLayer`; `regions` equal to the selection's layer; with `assignParent`, `regions` not a proper ancestor of the selection's layer (walk `parentLayer` from the selection's layer to the pixel layer; the message names both layers and says `assignParent` false gives distances alone); the classifier refusals of `object.neighbours` when `labelledBy` is set.
- Membership: a region holds an object when `region.geometry().contains(object.geometry().anchor())` (`Polygon::contains` takes the anchor as a pixel index, the restriction's and `AnchorInside`'s test). Candidates for membership: `ObjectQuery().layer(regions).intersecting(Rect64{a.x, a.y, 1, 1}).visibility(CompletedOnly)` plus the class filter; several holding regions: the smallest ObjectId.
- Class filter: `label` alone → `record.label() == labelId` of `labels().find(label)` (the regions' own label; an invalid id → no region qualifies: every object outside and unattached, no refusal); `label` with `labelledBy` → the asserted bin check of `object.neighbours` (`view(region).assertedMeasurement(classMeasurement, classifier, v)` and `floor(v)` equals the index of `label` in the classifier's `classes`); the query may narrow with `.label(labelId)` in both cases (existential, so the exact check stays).
- Parent: with `assignParent` and a holding region, when `context.parentOf(object.id(), existing)` is false and no stage that is not Complete left the object a parent row (as built: `EdgeWriter::assertParent` only queues; the existing row is found when a batch commits, and the whole batch is then dropped, so a refusal cannot be caught per object; the rule looks first: `prepare` compares the attached counts of the selection's layer at `CompletedOnly` and `IncludeInFlight`, and only when they differ each object about to be attached gets one `AttachedOnly`/`IncludeInFlight` query over its box): `context.edges().assertParent(object.id(), region.id())`; otherwise no edge and no error; the measurements are recorded either way.
- Measurements (names exact): `<prefix>.inside` (Dimensionless, always: 1 or 0); when a boundary is within reach: `<prefix>.distance` and `<prefix>.centroidDistance` (Pixels), signed: positive when inside, negative when outside, 0 when the outline touches or crosses the boundary (the centroid distance keeps the inside flag's sign); `.um` twins (Micrometres, value × pixel size) only when `pixelSizeMicrometres()` is true. Both distances use the same nearest region: inside, the holding region; outside, the nearest qualifying region by outline distance (tie: smaller ObjectId).
- `outlineDistance(const Polygon&, const RegionIndex&)`: the smallest segment-to-segment distance over every ring of both, no containment test. `pointDistance(double x, double y, const RegionIndex&)`: the smallest point-to-segment distance over every ring. The centroid is `detail::centroidOf` (unrounded).
- Outside search: query the regions layer with the object's box grown by `g` for `g = 1, 2, 4, ...` (`floor(g) + 1` semantics as in `neighbours.cpp` are unnecessary since the exact pass follows); stop at the first query with a qualifying candidate; `d0` = min `outlineDistance` over them; final query with the box grown by `static_cast<int64_t>(std::ceil(d0)) + 1`, minimum over candidates with `boxDistance <= d0`. The doubling stops when `g` exceeds `maximumDistancePx` (then no distance) or, without a cap, when `g` exceeds 65536: then one cursor over the whole regions layer (`ObjectQuery().layer(regions)` plus the class filter) with `boxDistance` pruning decides; no qualifying region at all → no distance.
- Cap: with `maximumDistancePx`, when the outline distance (inside or outside) is above it neither distance is recorded; equal to it both are recorded (as built: the outline distance decides for both figures, so with a cap of 10 cell A keeps its centroid distance 15); `inside` is always recorded.
- `RegionIndex`: built from a region's polygon; a uniform grid over the region's bounding box with a cell size that starts at `max(1, perimeter / vertexCount)` rounded up and doubles until the grid has no more cells than the region has segments (at least 4 cells; as built: the plan's first rule gave a 100,000-vertex circle about 625 million cells), each cell listing the segments whose boxes meet it; queries walk the cells a query box touches and widen ring by ring until the lower bound (the distance to the nearest unvisited cell boundary) exceeds the best found. The rule keeps an LRU cache keyed by ObjectId of 8 indices.
- Empty object geometry: skipped (`apply` returns false). Empty region geometry: never a candidate.
- Cancellation: checked once per object and once per widening query.
- Interface: `RuleContext` gains `virtual EdgeSink& edges() = 0;`, `virtual LayerId parentLayer(LayerId layer) const = 0;` (invalid for the pixel layer or an unknown id), `virtual bool parentOf(ObjectId child, ObjectId& out) const = 0;` (a visible edge of any stage, `EdgeStore::parentOf`). `StageRuleContext` holds the stage's `EdgeWriterPtr` (set by `runObjects` from `store.edges().writerForStage(stage)` before `prepare`, flushed right after the annotation writer's flush). The three test fakes (`tests/pipeline/test_object_rule.cpp` `StoreContext`, `tests/workspace/test_object_neighbours.cpp` `MemoryContext`, `tests/workspace/test_object_score.cpp` `CancellingContext`) implement them: `StoreContext` over its store's edge store, the other two with a `NullEdgeSink` (records calls, `flush` no-op) and `parentOf` false, `parentLayer` invalid. `AnnotationSink` and `ObjectRule::apply` unchanged. `public_headers_abi` unaffected.
- Test filters: `'^workspace\.RegionIndex\.'`, `'^workspace\.ObjectRelate\.'`, `'^workspace\.ObjectStage\.'`, `'^pipeline\.ObjectRule'`, `'OperationCatalog|DeclarationsOracle|public_headers'`.
- Build and test: `cmake --build build --config Release --parallel 8` then `./run-tests.sh -R '<regex>'` from the repo root in Git Bash (ctest only; one build or test process at a time; the `slideio_processor_watershed_model_tests` discovery flake: rebuild once). Full suite about 8 minutes. GCC/Clang cleanliness by reading: no unused names, sign comparisons, narrowing.
- Commit by explicit paths only, never `git add -A`; the untracked `build.log`, `tmp/`, `docs/algorithms/tissue-detection.md` are the user's. Requirement lines `// Requirements: UR-SPA-2, UR-STG-14` in the new source and test files (and UR-RES-5 where edges are written).
- Documents: short declarative sentences, no em-dashes, every statement true of the code.

## Review Focus

1. An object another stage already attached (a nucleus `segment.expand_cells` attached to its cell; a restricted segmentation stores no edge): the rule must not fail the stage and must still record its distances (Task 4 `AnEarlierParentSurvives`).
2. An object inside a hole of a region: `inside` 0 and a negative distance to the hole's ring, no parent (Task 3 `CountsAndDistancesByHand`, cell B).
3. A region layer with no qualifying region (an empty layer, or a label nobody carries): every object `inside` 0, no distances, no edge, no error (Task 4 `ALabelNobodyHasGivesOutsideEverywhere`, Task 3 `AnEmptyRegionsLayerGivesOutsideEverywhere`).
4. A huge region: the per-object cost must not scan every segment; the index's answer equals the brute force (Task 2 `AgreesWithBruteForceOnRandomPolygons`, Task 4 timing-free check that the all-pairs test completes in the suite's time).
5. The re-run of a relate stage after the regions' producer re-ran: stale, and the re-run discards the old edges first so no object keeps two parents (Task 4 `StaleWithTheRegionsProducerAndRerunReplacesTheEdges`).

---

### Task 1: The rule interface writes edges

**Files:**
- Modify: `include/slideio/processor/pipeline/object_rule.hpp` (`RuleContext`: three pure virtuals, documented in the file's style with `@par Requirements UR-RES-5, UR-STG-3, UR-STG-14`)
- Modify: `src/workspace/detail/rule_context.hpp/.cpp` (`StageRuleContext`: `edges()`, `parentLayer()`, `parentOf()`, `bindEdges(EdgeWriterPtr)`)
- Modify: `src/workspace/stage_runner.cpp` (`runObjects`: bind the writer before `prepare`, flush it after the annotation flush)
- Modify: `tests/pipeline/test_object_rule.cpp`, `tests/workspace/test_object_neighbours.cpp`, `tests/workspace/test_object_score.cpp` (the fakes)
- Modify: `tests/workspace/test_object_stage.cpp` (`ProbeRule` gains an edge-asserting mode; new tests)

**Interfaces:**
- Produces: `EdgeSink& RuleContext::edges()`, `LayerId RuleContext::parentLayer(LayerId) const`, `bool RuleContext::parentOf(ObjectId, ObjectId&) const`.

- [ ] **Step 1: Write the failing tests** in `tests/workspace/test_object_stage.cpp`: `ObjectStage.ARuleAssertsParentEdges` (a `regions` layer declared at the pixel layer and `cells` beneath it; the probe rule, told a region ObjectId in its parameters, calls `context.edges().assertParent(object.id(), region)` for every selected cell; after the run `store.edges().parentOf(cell, out)` is true for each and `out` is the region), `ObjectStage.RerunDiscardsTheEdgesOfTheStage` (run twice; still exactly one parent per cell; `parentOf` true), `ObjectStage.ParentOfAndParentLayerAnswerFromTheStore` (the probe rule records `context.parentOf` for an attached and an unattached cell and `context.parentLayer(cells) == regions`, `parentLayer(pixelLayer)` invalid).
- [ ] **Step 2: Run them to verify they fail** (build; `./run-tests.sh -R '^workspace\.ObjectStage\.'`). Expected: compile failure on the missing members.
- [ ] **Step 3: Implement** the three pure virtuals; `StageRuleContext::edges()` returns `*edges_` (an `EdgeWriterPtr` set by `bindEdges`; `edges()` throws `InternalError` when unbound); `parentLayer` → `store_.layers().parent(layer)` (invalid for the pixel layer; catch an unknown id → invalid); `parentOf` → `store_.edges().parentOf`. `runObjects`: `context.bindEdges(store.edges().writerForStage(stage))` before `rule.prepare`, `edges->flush()` right after `notes->flush()`. Update the three fakes.
- [ ] **Step 4: Build; run** `'^workspace\.ObjectStage\.|^pipeline\.ObjectRule|^workspace\.ObjectNeighbours\.|^workspace\.ObjectScore|public_headers'`. Expected: PASS.
- [ ] **Step 5: Commit** `feat: object rules write parent edges and read the layer hierarchy through RuleContext`.

---

### Task 2: `RegionIndex`, outline and point distances

**Files:**
- Create: `src/workspace/rules/detail/region_index.hpp/.cpp` (`class RegionIndex { explicit RegionIndex(const Polygon&); const Rect64& boundingBox() const; int64_t segmentCount() const; }`, `double outlineDistance(const Polygon& a, const RegionIndex& b)`, `double pointDistance(double x, double y, const RegionIndex& b)`)
- Modify: `src/workspace/CMakeLists.txt`, `tests/workspace/CMakeLists.txt`
- Create: `tests/workspace/test_region_index.cpp` (suite `RegionIndex`)

**Interfaces:**
- Consumes: `Polygon` ring API; `detail::boxDistance` and the segment distance of `polygon_distance.cpp` (expose `detail::segmentDistance(...)` from `polygon_distance.hpp` if it is file-local today, or duplicate nothing by moving it).
- Produces: the three functions above, in `slideio::processor::detail`.

- [ ] **Step 1: Write the failing tests**: `OutlineOfAnInnerSquareIsTheGap` (square (10,10)-(20,20) against region (0,0)-(100,100): 10); `AHoleRingCounts` (region with hole (40,40)-(60,60): square (45,45)-(55,55) → 5; square (10,10)-(20,20) → 10, the outer ring nearer than the hole at 20); `TouchingAndCrossingGiveZero` (square (94,10)-(104,20) → 0; square (0,0)-(10,10) sharing the corner → 0); `PointDistanceToTheNearestRing` ((15,15) → 15; (50,50) → 10 to the hole; (125,45) → 25); `AgreesWithBruteForceOnRandomPolygons` (200 random polygons of 20 to 2000 vertices as regions, 50 random small squares each: `outlineDistance` and `pointDistance` equal an all-segments minimum within 1e-9); `AThousandQueriesAgainstAHundredThousandSegmentsFinishFast` (a region of 100,000 vertices on a circle of radius 50,000; 1000 squares near the boundary: completes, the figures within 1e-6 of the circle's analytic distance minus the polygon's sagitta tolerance, asserted as `< radius`-based bounds the implementer derives and comments).
- [ ] **Step 2: Run them to verify they fail** (`-R '^workspace\.RegionIndex\.'`).
- [ ] **Step 3: Implement** as the Global Constraints say (grid cell size, cell lists, the ring-by-ring widening with the lower bound).
- [ ] **Step 4: Run** `'^workspace\.RegionIndex\.|^workspace\.PolygonDistance\.'`. Expected: PASS.
- [ ] **Step 5: Commit** `feat: RegionIndex with outline and point distances over a segment grid`.

---

### Task 3: The rule: containment, parent, distances, cap

**Files:**
- Create: `src/workspace/rules/relate.cpp`
- Modify: `src/workspace/rules/builtin_rules.cpp/.hpp`, `src/workspace/CMakeLists.txt`, `tests/workspace/CMakeLists.txt`
- Create: `tests/workspace/test_object_relate.cpp` (suite `ObjectRelate`, fixture modelled on `test_object_neighbours.cpp`: `regions` declared at the pixel layer, `cells` beneath it, both imported from GeoJSON squares, a stage `selectsObjects(ObjectQuery().layer(cells)).readsLayer(regions).objectRule("object.relate", parameters)`)

**Interfaces:**
- Consumes: Task 1's context members; Task 2's `RegionIndex`, `outlineDistance`, `pointDistance`; `detail::centroidOf`; `detail::boxDistance`.
- Produces: the rule, without the class filter (its `label`/`labelledBy` pairing refused in `checkValues`, the filter itself in Task 4).

- [ ] **Step 1: Write the failing tests.** Hand scene: regions R1 (0,0)-(100,100) with hole (40,40)-(60,60), R2 (200,0)-(300,100); cells A (10,10)-(20,20), B (45,45)-(55,55), C (120,40)-(130,50), D (94,10)-(104,20), E (400,400)-(410,410).
  - `CountsAndDistancesByHand`: inside A 1, B 0, C 0, D 1, E 0; distance A 10, B -5, C -20, D 0, E -sqrt(100000) (E's corner (400,400) to R2's corner (300,100)); centroidDistance A 15, B -10, C -25, D 1 (centroid (99,15) to x = 100), E -sqrt(104050) (centroid (405,405) to (300,100)); parents A → R1, D → R1, none for B, C, E (`store.edges().parentOf`).
  - `TheCapDropsFarDistancesOnBothSides` (`maximumDistancePx` 50: E has `inside` and no distance; A, B, C, D unchanged; cap 10: A keeps 10 (equal), C loses its distance).
  - `AssignParentFalseWritesNoEdge` (same measurements, `parentOf` false everywhere).
  - `AnEmptyRegionsLayerGivesOutsideEverywhere` (a `regions` layer with no object: `inside` 0, no distances, no edges).
  - `MicrometreTwinsWhenThePixelSizeIsKnown` (pixel size 0.5: `region.distance.um` = 5 for A; none without a pixel size).
  - `PrefixNamesTheMeasurements`.
  - `Refusals`: `regions` undeclared or unknown; `regions` = the selection's layer; `assignParent` true with a sibling layer (both declared at the pixel layer; message names both and `assignParent`); `maximumDistancePx` 0 and NaN; empty prefix, prefix ending in a dot; `labelledBy` without `label`; `label` with `labelledBy` and a `classMeasurement` other than `class`.
  - `TheCatalogDescribesTheRule` (seven properties, defaults as the constraints say).
  - `ACancelledTokenStopsTheRun`.
- [ ] **Step 2: Run them to verify they fail** (`-R '^workspace\.ObjectRelate\.'`).
- [ ] **Step 3: Implement** `relate.cpp` after `neighbours.cpp`'s shape, the per-object steps of the design §5 and the search of the Global Constraints; register it.
- [ ] **Step 4: Build; run** `'^workspace\.ObjectRelate\.'` and `'OperationCatalog|DeclarationsOracle|public_headers'`. Expected: PASS.
- [ ] **Step 5: Commit** `feat: object.relate attaches objects to holding regions and measures signed boundary distances`.

---

### Task 4: Class filters, earlier parents, staleness, tiling, brute force

**Files:**
- Modify: `src/workspace/rules/relate.cpp`
- Modify: `tests/workspace/test_object_relate.cpp`

**Interfaces:**
- Consumes: the classifier check of `neighbours.cpp` (move `checkClassifier`-like code into `src/workspace/detail/classifier_check.hpp` if it is not shared already; read that header first).

- [ ] **Step 1: Write the failing tests.**
  - `OnlyRegionsOfTheClassifiersClassCount` (regions classified by area through `object.threshold_classes`; `label` + `labelledBy`: a cell inside a region of another class is outside, its distance negative to the nearest region of the class).
  - `TheRegionsOwnLabelCounts` (regions imported from GeoJSON with QuPath-shaped `classification` names "Tumour" and "Stroma" under `ImportPolicy::Permissive`, see `tests/workspace/test_import_stage.cpp` for the property text; `label` "Tumour" alone: only the Tumour region holds and measures; a cell in the Stroma region is outside with a negative distance to the Tumour boundary).
  - `ALabelNobodyHasGivesOutsideEverywhere` (`label` "Necrosis": `inside` 0, no distances, no edges, no error).
  - `AnEarlierParentSurvives` (nuclei attached to cells by `segment.expand_cells`, or a probe edge from another object stage; a restricted segmentation stores no edge: the relate stage runs without error, `parentOf` still gives the earlier parent, the measurements are recorded).
  - `StaleWithTheRegionsProducerAndRerunReplacesTheEdges` (re-run the regions import: the relate stage is stale; run it again: exactly one parent per cell, the edges attributed to the new run).
  - `StaleWithTheClassifier` (as in the neighbours tests).
  - `AgreesWithBruteForce` (30 random regions, no overlaps enforced: 300 random cells; for each cell compute by hand: the holding region by `contains(anchor)` with the smallest ObjectId, the nearest region by the all-pairs `outlineDistance`, the signed figures; compare).
  - `IdenticalAtTwoTileSizes` (tile sizes 64 and 257; cells from a segmentation of the blob slide; regions imported; every figure and parent identical).
- [ ] **Step 2: Run them to verify they fail.**
- [ ] **Step 3: Implement** the two class filters and whatever Task 3 left.
- [ ] **Step 4: Build; run** `'^workspace\.ObjectRelate\.|^workspace\.RegionIndex\.'`; then the full suite `./run-tests.sh`. Expected: all pass.
- [ ] **Step 5: Commit** `feat: object.relate class filters by the regions' own label or a classifier; staleness and tiling tests`.

---

### Task 5: Documents

**Files:**
- Create: `docs/algorithms/relate.md`
- Modify: `docs/superpowers/specs/sds/06-algorithm.md` (§6.11 subsection `object.relate` after `object.neighbours`), `docs/superpowers/specs/sds/05-pipeline.md` (the `RuleContext` listing and prose: `edges`, `parentLayer`, `parentOf`), `docs/superpowers/specs/sds/04-workspace.md` (StageRunner binds the edge writer for object stages, where the object-rule run is described), `docs/requirements.md` (§9c UR-SPA-2 (Must) with acceptance naming the test files; "Changes in 0.35" above 0.34; UR-STG-3's acceptance may gain a sentence), `docs/traceability.md` (UR-SPA-2, UR-STG-14, UR-RES-5 rows for the new test files, in the generated format), `docs/roadmap-mcp.md` (row 2.2 done, "bindings follow"), `README.md` (one sentence beside `object.neighbours`).

- [ ] **Step 1: Write `docs/algorithms/relate.md`** in the voice of `docs/algorithms/neighbours.md`: purpose; containment by the anchor pixel (the same test as the restriction and `regions_of`); the parent edge, first parent wins, how to re-parent; the two signed distances and their sign; holes; the cap; the class filters (own label, classifier bin); the outside search and the region index (cost); staleness; the tests by name.
- [ ] **Step 2: SDS 06 §6.11, SDS 05, SDS 04** as the files say about their neighbours.
- [ ] **Step 3: Requirements, traceability, roadmap, README.**
- [ ] **Step 4: Check every number, name and claim against the code and the tests.** Run nothing unless `relate.cpp` changed (then the catalog filter).
- [ ] **Step 5: Commit** `docs: object.relate: algorithm document, SDS, requirements, traceability, roadmap 2.2`.
