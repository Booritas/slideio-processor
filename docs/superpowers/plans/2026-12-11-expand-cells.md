# Cell expansion (`segment.expand_cells`) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A producer operation that grows every nucleus of a bound layer into a cell, exact at any tile size, with a parent edge from the nucleus to its cell and nucleus, cytoplasm and whole-cell measurements on the cell.

**Architecture:** Three framework seams first: a producer declares the kind of edge its provenance tags assert (`Operation::provenanceEdge()`, derived-from today, now also parent or none), the tile filter admits a tagged object at its tag's anchor when the producer asks, and the stage runner's provenance gate learns the parent-edge layer rule. Then a labelled exact distance transform in `src/algorithm/detail`, and the operation itself in `src/algorithm/segment/expand_cells.cpp`, built like `segment.refine_objects`: a typed parameters class, a by-name factory, registry entry, halo `maximumNucleusSizePx + 2 * radiusPx`.

**Tech Stack:** C++17, CMake, gtest; `./build.sh --warnings-as-errors` then `./run-tests.sh -R '<regex>'` (never two test runs at once). Branch `feat/expand-cells` from `main`.

**Spec:** `docs/superpowers/specs/2026-12-11-cell-detection-design.md`, sections 4.3, 4.4, 4.5, 5, 8 (cell operation), 9, 11.

## Global Constraints

- No STL in `include/` (the `public_headers_abi` test); public classes are pimpl with `SLIDEIO_PROCESSOR_ENGINE_EXPORTS`.
- Every source file starts with a `// Requirements: ...` line; the new requirement is UR-SEG-12.
- Warnings are errors on MSVC, GCC and Clang; `-ffp-contract=off` is already set for the algorithm library.
- Error texts: `InvalidArgumentError` for caller faults, prefixed `segment.expand_cells: `; `InternalError` for invariants. Parameter refusals in the factory, binding refusals on the first tile, as `refine_objects` does.
- Exactness: the same objects, measurements and edges at every tile size (spec A1); no pixel outside the limit mask or inside an oversize nucleus is claimed (A4).
- Compartment means are absent, never zero, when the compartment has no pixel (A3).
- Measurement names and units exactly as spec 4.5: `nucleus.area`, `cytoplasm.area` (SquarePixels, level-0 pixels), `nucleus.fraction` (Dimensionless), `nucleus.plane.<i>.mean`, `cytoplasm.plane.<i>.mean`, `cell.plane.<i>.mean` (Intensity).
- Commit after every task; never push or merge without the user's say.
- Three spec details are realised differently, on the grounding of the code: the per-emit `EmitEdge` argument of spec 4.3 is a per-operation declaration `Operation::provenanceEdge()` (a producer emits one kind; `emitObject`'s signatures stay); the tie rule of spec 4.4 is "smaller column, then smaller row of the seed pixel", which the envelope walk gives for free and which is as tile-independent as the anchor rule; the working set of spec 5.4 is declared at 48 B per halo pixel and measured by the meter test, not 29.

## Review Focus

1. A nucleus whose anchor pixel lies in this tile but whose cell's top vertex lies in the tile above: the cell must be emitted once, by this tile (Task 2 test `TaggedObjectIsAdmittedAtItsTag`, Task 8 tiling test with a tile size smaller than a cell).
2. Two nuclei whose cells meet: no pixel is claimed twice and the boundary is identical whatever the tile size (Task 6 `BisectorBetweenTwoDiscs`, Task 8 `TilingInvariantAtThreeSizes`).
3. A nucleus entirely outside the limit mask: its cell is exactly its own pixels, `cytoplasm.area` is 0 and its cytoplasm means are absent (Task 7 `NucleusOutsideTheLimitKeepsItsPixels`).
4. A stage whose nuclei layer is not beneath the cells layer with `containsEdges` true: refused at the gate, naming both layers, before anything is written (Task 3 `ParentEdgeNeedsTheTaggedLayerBeneathTheTarget`).
5. A run without an edge sink (the algorithm harness, a data-only consumer): tags still admit at the tag and no edge is asserted (Task 2 pipeline test runs without an edge sink; Task 6 tests use the harness).

---

### Task 1: The provenance edge kind

**Files:**
- Modify: `include/slideio/processor/pipeline/operation.hpp` (near `provenanceBinding()`, line ~1169)
- Modify: `src/pipeline/detail/run_plan.hpp` (fields after `provenanceLayers`, line ~66), `src/pipeline/detail/run_plan.cpp` (`resolveProvenanceLayers`, lines ~222-247)
- Modify: `src/pipeline/executor.cpp:513-526` (tracing), `src/pipeline/pipeline.cpp:236-249` (`runInto` edge assertion) and the anonymous `provenanceLayerOf` at line 56
- Modify: `tests/pipeline/test_support/test_operations.hpp/.cpp` (the `test.tagging` operation)
- Test: `tests/pipeline/test_bindings.cpp` (where the existing derived-from edge tests live; add beside them)

**Interfaces:**
- Produces: in `operation.hpp`, `enum class EmitEdge : int32_t { DerivedFrom, Contains, NoEdge };` and `virtual EmitEdge provenanceEdge() const;` on `Operation`, default `EmitEdge::DerivedFrom`, read only for producers, constant for the operation's life. Doc: `Contains` asserts `assertParent(child = tagged, parent = stored)`; `NoEdge` asserts nothing but still binds the tag for admission (Task 2).
- Produces: `RunPlan::provenanceEdges` (`std::vector<EmitEdge>`, per operation, `DerivedFrom` for non-producers) and `bool RunPlan::admitAtTag` (true iff the producer's `provenanceEdge() != EmitEdge::DerivedFrom` and its `provenanceBinding()` is non-null).
- Produces: `test.tagging` gains a string parameter `edge` with spellings `DerivedFrom` (default), `Contains`, `NoEdge`, returned by its `provenanceEdge()`.

- [ ] **Step 1: Write the failing tests**

In `tests/pipeline/test_bindings.cpp`, beside the existing derived-from test, with the same scene, layers and `RecordingEdgeSink` (or whatever sink that test uses; read it first):

```cpp
TEST(Bindings, ContainsTagAssertsAParentEdgeFromTheTaggedObject) {
    // test.tagging with edge="Contains", provenance = packed(10, 10), bound layer L
    // expect: sink.parents == {{ObjectId::fromAnchor(L, {10,10}), storedId}} and no derived-from edge
}
TEST(Bindings, NoEdgeTagAssertsNothing) {
    // edge="NoEdge": objects stored, sink.parents and sink.derived both empty,
    // pipeline.provenanceEdgeCount() == 0
}
```

- [ ] **Step 2: Run them to verify they fail**

Run: `./build.sh --warnings-as-errors && ./run-tests.sh -R 'pipeline.Bindings'`
Expected: compile failure on `edge` / `EmitEdge`.

- [ ] **Step 3: Implement**

`operation.hpp`: the enum and the virtual, documented in the style of `provenanceBinding()`. `run_plan.cpp`: fill `provenanceEdges` next to `provenanceLayers`; compute `admitAtTag`. `executor.cpp`: trace a target layer only when its operation's edge kind is not `NoEdge`. `pipeline.cpp`: a sibling `provenanceEdgeOf(plan, layer)`; in `runInto`, `DerivedFrom` calls `assertDerivedFrom(stored, fromAnchor(provLayer, unpack(tag)))` as today, `Contains` calls `assertParent(fromAnchor(provLayer, unpack(tag)), stored)`; `impl.provenanceEdges` counts derived-from edges only (keep `provenanceEdgeCount()`'s meaning; parent edges are counted by the sink's `assertedCount()`). `test_operations`: the `edge` parameter.

- [ ] **Step 4: Run the tests to verify they pass**

Run: `./build.sh --warnings-as-errors && ./run-tests.sh -R 'pipeline\.'`
Expected: all pipeline tests pass, the two new ones included.

- [ ] **Step 5: Commit**

```bash
git add include/slideio/processor/pipeline/operation.hpp src/pipeline tests/pipeline
git commit -m "feat(pipeline): a producer declares the edge its provenance tags assert: derived-from, parent or none"
```

### Task 2: Admission at the tag

**Files:**
- Modify: `src/pipeline/detail/tile_evaluator.hpp:64` (`TileObjectFilter`), `src/pipeline/detail/tile_evaluator.cpp:30-108`, construction at `tile_evaluator.cpp:231`
- Test: `tests/pipeline/test_object_finishing.cpp` (constructs `TileObjectFilter` directly, see `TaggedOwnedRecordsAreNotCopied`), `tests/pipeline/test_bindings.cpp`

**Interfaces:**
- Consumes: `RunPlan::admitAtTag` (Task 1).
- Produces: `TileObjectFilter(ObjectSink* target, const Rect64& tileRect, const RasterMask* mask, const RestrictionFilter* restriction, RunCounters& counters, bool admitAtTag = false);` `emitTagged` and `emitTaggedOwned` judge `unpackAnchor(provenance)` (a level-0 point; the same unpacking as `pipeline.cpp:66`, moved to a shared detail header `src/pipeline/detail/packed_anchor.hpp` with `inline Point64 unpackAnchor(int64_t)` and `inline int64_t packAnchor(Point64)`) instead of `record.geometry().anchor()` when `admitAtTag && provenance != -1`. `emit`, `emitKept`, `emitOwned` are unchanged.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(ObjectFinishing, TaggedObjectIsAdmittedAtItsTag) {
    // filter over Rect64{50,50,100,100}, admitAtTag = true
    // record anchored at (10,10) (squareRecord moved), tag = packAnchor({60,60}) -> admitted
    // same record, tag = packAnchor({10,10}) -> dropped, counters.droppedOutsideTile == 1
    // admitAtTag = false, tag packAnchor({60,60}) -> dropped (today's rule)
}
TEST(ObjectFinishing, TagAdmissionHonoursMaskAndRoi) {
    // mask that rejects level-0 (60,60) -> dropped, counters.droppedByRestriction == 1
}
```

In `test_bindings.cpp`: `TEST(Bindings, TagAdmissionMakesTheTaggingTileTheOwner)`: `test.tagging` with `edge="Contains"` on a two-tile run, a tag whose anchor lies in tile 1 while the emitted square's own anchor lies in tile 0; expect exactly one stored object. (If `test.tagging` cannot place its square freely, give it an `offsetY` int parameter in this task.)

- [ ] **Step 2: Run them to verify they fail**

Run: `./run-tests.sh -R 'pipeline\.(ObjectFinishing|Bindings)'`
Expected: compile failure on the sixth constructor argument.

- [ ] **Step 3: Implement**

The constructor flag; in both tagged emits, `const Point64 point = (admitAtTag_ && provenance != -1) ? detail::unpackAnchor(provenance) : record.geometry().anchor();` then the existing `holds` / `inRoi` / `testLevel0` checks on `point` (factor `admits(const ObjectRecord&)` into `admitsPoint(Point64)`). `tile_evaluator.cpp:231` passes `plan.admitAtTag` (reach it through `bindings_` or the plan reference the evaluator already holds; read how `restriction_` gets there). Replace `pipeline.cpp`'s local `unpackAnchor` with the shared header.

- [ ] **Step 4: Run the tests to verify they pass**

Run: `./build.sh --warnings-as-errors && ./run-tests.sh -R 'pipeline\.'`
Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add src/pipeline tests/pipeline
git commit -m "feat(pipeline): a tagged object is admitted at its tag's anchor when the producer asks"
```

### Task 3: The gate for parent edges

**Files:**
- Modify: `src/workspace/stage_runner.cpp:229-275` (`checkProvenanceLayers`)
- Modify: `include/slideio/processor/workspace/stage_runner.hpp` (doc of `derivedEdges()`: still the derived-from share; parent edges from tags count in `edgesAsserted()`)
- Test: `tests/workspace/test_stage_runner.cpp` (see `TaggedStageMayWriteAPrimitiveLayerThroughAnotherProducer` for the pattern)

**Interfaces:**
- Consumes: `RunPlan::provenanceEdges` (Task 1), `LayerRegistry::isAbove(descendant, ancestor)`, `kind()`, `pixelLayer()`, `isDropped()`.
- Produces: per tagging operation k, by `plan.provenanceEdges[k]`:
  - `DerivedFrom`: today's two checks, texts unchanged.
  - `Contains`: refuse unless `layers.kind(provenance) == Semantic && provenance != pixelLayer && !isDropped(provenance)` with `prefix + "; the tagged layer is not an undropped semantic layer, so its parent edges cannot be stored"`; refuse unless `layers.kind(target) == Semantic && target != pixelLayer` with `prefix + "; layer \"<target>\" is not a semantic layer, so its parent edges cannot be stored"`; refuse unless `layers.isAbove(provenance, target)` with `prefix + "; layer \"<target>\" is not a proper ancestor of layer \"<prov>\", so its parent edges cannot be stored"`.
  - `NoEdge`: only the "is not a layer raster" check (the binding must still be a layer raster, for admission).

- [ ] **Step 1: Write the failing tests**

Fixture: `cells = life.declareSemantic("cells", pixel)`, `nuclei = life.declareSemantic("nuclei", cells)`; a `blobStage` writing `nuclei` (nine discs); then a stage with `test.tagging` `edge="Contains"`, `provenance = rawIds.front().anchorPacked()`, bound `readsLayerAsRaster("nuclei", nuclei, ObjectAnchor)`, `writesLayer(cells)`.

```cpp
TEST(StageRunner, ContainsTagStoresAParentEdge) {
    // run -> Complete; store()->edges().parentEdgeCount() == 1;
    // parentOf(rawIds.front(), out) && out.layer() == cells; derivedFromEdgeCount() == 0
}
TEST(StageRunner, ParentEdgeNeedsTheTaggedLayerBeneathTheTarget) {
    // nuclei declared beside cells (both under pixel): StageError whose cause text contains
    // "is not a proper ancestor of layer \"nuclei\""; nothing written (objectsOf(cells) == 0)
}
TEST(StageRunner, NoEdgeTagStoresNoEdge) {
    // edge="NoEdge" with the beside-layout: Complete, parentEdgeCount() == 0, objects written
}
```

- [ ] **Step 2: Run them to verify they fail**

Run: `./run-tests.sh -R 'workspace.StageRunner'`
Expected: the first and third fail at the gate with today's "not an undropped primitive layer" text; the second passes for the wrong reason or fails on text.

- [ ] **Step 3: Implement the branch in `checkProvenanceLayers`**

- [ ] **Step 4: Run the tests to verify they pass**

Run: `./build.sh --warnings-as-errors && ./run-tests.sh -R 'workspace\.'`
Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add src/workspace include/slideio/processor/workspace tests/workspace
git commit -m "feat(workspace): the provenance gate admits parent-edge tags when the target layer is a proper ancestor of the tagged one"
```

### Task 4: Labelled exact distance

**Files:**
- Create: `src/algorithm/detail/labelled_distance.hpp`, `src/algorithm/detail/labelled_distance.cpp` (listed in `src/algorithm/CMakeLists.txt` beside `detail/exact_distance.cpp`, line 12)
- Test: `tests/algorithm/test_labelled_distance.cpp` (new line in `tests/algorithm/CMakeLists.txt:17-70`; compile `${PROJECT_SOURCE_DIR}/src/algorithm/detail/labelled_distance.cpp` into the test executable as the other detail sources are at lines 63-69)

**Interfaces:**
- Produces:
```cpp
// Requirements: UR-SEG-12
namespace slideio::processor::detail {
/// For every pixel of a width x height raster: the exact Euclidean distance (pixel
/// centres) to the nearest seed pixel and that seed's label, when the distance is at
/// most `maximum`; else `maximum` and -1. A seed pixel is one whose `seeds` entry is
/// not -1; its own distance is 0 and its label its entry. Ties go to the seed pixel
/// with the smaller column, then the smaller row. `maximum` is 1 to 4096.
/// Rows of `seeds` are `seedStride` entries apart; outputs are dense row-major.
void labelledDistance(const char* operationName, const int64_t* seeds, int64_t seedStride, int64_t width,
                      int64_t height, int32_t maximum, float* outDistance, int64_t* outLabel);
}
```

- [ ] **Step 1: Write the failing tests**

A brute-force reference in the test: for each pixel, scan all seeds, keep the minimum squared distance, break ties by (column, row) of the seed pixel.

```cpp
TEST(LabelledDistance, MatchesBruteForceOnRandomSeeds)   // 64x48, 40 random seed pixels with 5 labels, maximum 12; distance within 1e-5, labels equal
TEST(LabelledDistance, BeyondMaximumIsUnlabelled)        // one seed, maximum 3: label -1 and distance 3 at every pixel farther than 3
TEST(LabelledDistance, TiesGoToTheSmallerColumnThenRow)  // two seeds at (2,5) and (8,5): column 5 pixels get the (2,5) seed's label; seeds at (5,2) and (5,8): row 5 gets (5,2)
TEST(LabelledDistance, SeedsKeepTheirOwnLabel)           // adjacent seeds of two labels: each seed pixel keeps its entry
```

- [ ] **Step 2: Run them to verify they fail**

Run: `./run-tests.sh -R 'algorithm.LabelledDistance'`
Expected: compile failure, header missing.

- [ ] **Step 3: Implement**

Follow `exact_distance.cpp` (read it whole first): pass 1 per column keeps, for each pixel, the capped vertical distance to the nearest seed in its column AND that seed's row (two arrays, `uint16_t` and `int32_t`); pass 2 is `transformRow`'s lower envelope, which yields the winning column `v[j]`; the seed pixel is `(v[j], rowOfNearest[v[j]])` and the label is `seeds[row * seedStride + col]`. The tie rule is whatever the envelope walk and the column sweep produce; pin it by making both scans ascending and the comparisons strict so that an equal candidate never replaces an earlier one, then confirm with `TiesGoToTheSmallerColumnThenRow`. Do not share code with `exactDistance` if sharing would slow its callers; duplicating the two passes is acceptable (spec 12).

- [ ] **Step 4: Run the tests to verify they pass**

Run: `./build.sh --warnings-as-errors && ./run-tests.sh -R 'algorithm.LabelledDistance'`
Expected: 4 tests pass.

- [ ] **Step 5: Commit**

```bash
git add src/algorithm/detail/labelled_distance.* src/algorithm/CMakeLists.txt tests/algorithm
git commit -m "feat(algorithm): labelled exact distance transform, nearest seed and its label within a radius"
```

### Task 5: Whole-region emission with provenance and decoration

**Files:**
- Modify: `src/algorithm/detail/region_emit.hpp:62` (`emitWholeRegions`), `src/algorithm/detail/region_emit.cpp:192-197`
- Modify: `src/algorithm/segment/label_image.cpp:188` (the only caller; unchanged behaviour)

**Interfaces:**
- Produces:
```cpp
void emitWholeRegions(OperationContext& context, const int32_t* labels, int64_t stride, const Rect64& area,
                      const TracedRegions& traced, const uint8_t* chosen, const BlockView& input,
                      int32_t firstIntensityPlane, const int64_t* provenance = nullptr,
                      const std::function<void(int32_t region, ObjectRecord& record)>* decorate = nullptr);
```
`provenance[r]`, when given, is the tag of region r and the record goes out through `context.emitObject(std::move(record), provenance[r])`; `decorate`, when given, is called with the finished record just before emission so the caller can add measurements.

- [ ] **Step 1: Implement** (no new test: Task 6 exercises both parameters; `label_image` tests cover the default path)

- [ ] **Step 2: Run the existing tests**

Run: `./build.sh --warnings-as-errors && ./run-tests.sh -R 'algorithm\.'`
Expected: PASS, unchanged counts.

- [ ] **Step 3: Commit**

```bash
git add src/algorithm/detail/region_emit.*
git commit -m "refactor(algorithm): emitWholeRegions takes provenance tags and a per-record decorator"
```

### Task 6: The operation: parameters, growth, ownership

**Files:**
- Create: `src/algorithm/segment/expand_cells.cpp` (add to `src/algorithm/CMakeLists.txt` beside `segment/refine_objects.cpp`, line 43)
- Modify: `include/slideio/processor/algorithm/segment/segment.hpp` (after `makeRefineObjects`, line ~1369): `class ExpandCellsParameters` (pimpl, setters mirroring `RefineObjectsParameters`) and `makeExpandCells`
- Modify: `src/algorithm/detail/builtin_operations.hpp:92` (`makeExpandCellsFactory`), `src/algorithm/registry.cpp:87-94` (`registerOne("segment.expand_cells", &detail::makeExpandCellsFactory)`), `include/slideio/processor/algorithm/registry.hpp:51-53` (list it)
- Modify: `tests/algorithm/test_registry.cpp:61-67` (`parametersFor`: `setString("nuclei", "nuclei").setInt("radiusPx", 4).setInt("maximumNucleusSizePx", 16)`), `:96-108` (`RegisteredAtLoad` list)
- Test: `tests/algorithm/test_expand_cells.cpp` (new line in `tests/algorithm/CMakeLists.txt`)

**Interfaces:**
- Consumes: `labelledDistance` (Task 4), `emitWholeRegions` (Task 5), `Operation::provenanceEdge()` (Task 1), `BagReader` (`src/algorithm/detail/bag.hpp`), `labelRegions` / `traceRegions`, `MeasurementPlan`, `context.auxiliary()`, `countOversizeObjects()`.
- Produces, in `segment.hpp`:
```cpp
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS ExpandCellsParameters {
public:
    ExpandCellsParameters(); ~; copy; move;
    ExpandCellsParameters& nuclei(const char* bindingName);
    ExpandCellsParameters& radiusPx(int32_t radius);
    ExpandCellsParameters& maximumNucleusSizePx(int32_t size);
    ExpandCellsParameters& limit(const char* bindingName);        // "" clears
    ExpandCellsParameters& containsEdges(bool enabled);
    ExpandCellsParameters& measurements(const MeasurementSelection& selection);
    ExpandCellsParameters& targetLayer(const char* name);
    // getters for each, as RefineObjectsParameters has
};
SLIDEIO_PROCESSOR_ENGINE_EXPORTS OperationPtr makeExpandCells(const ExpandCellsParameters& parameters);
```
  Parameter bag keys and defaults exactly spec 5.1: `nuclei` (string, required), `radiusPx` (int, 1 to 4096), `maximumNucleusSizePx` (int, 1 to 4096), `limit` (string, `""`), `containsEdges` (bool, true), `measurements` (string, `MeasurementSelection::standard()`), `targetLayer` (string, absent). Factory refusals, prefixed `segment.expand_cells: `: `parameter 'nuclei' must not be empty`, `parameter 'radiusPx' must be from 1 to 4096`, `parameter 'maximumNucleusSizePx' must be from 1 to 4096`, `parameter 'limit' must differ from 'nuclei'`. `bag.finish()` refuses unknown keys.
- Operation declarations: `name()` `"segment.expand_cells"`; Joint; uniform types; `supportedTypes()` all; `outputType` Int32, one plane (the tile's 1-based emitted-cell index, as the other segmenters write); `outputPlaneCount(n)` refuses outside 1..3 with the refine text pattern; `producesObjects()` true; `objectsAreEightConnected()` false; `halo()` `Halo::uniform(maximumNucleusSizePx + 2 * radiusPx)`; `provenanceBinding()` the `nuclei` name (always, for admission); `provenanceEdge()` `Contains` or `NoEdge` by `containsEdges`; `finishObject` through a `MeasurementPlan(selection, 0.0, 0.0, true)`; `workingSetBytesPerLevelPixel()` returns `kBytesPerPixel = 48` (itemise in a comment: seed copy 8, blocked 1, vertical distance 2, nearest row 4, distance 4, label 8, component labels 4, per-component sums amortised); `workingSetBytesPerTile()` 16384.
- What one tile does, spec 5.2, in `apply()`:
  1. `boundRaster` as refine's (Int64 single plane over the halo rect) for `nuclei`; `limit` when set: any single plane over the halo rect, a pixel blocks when its plane-0 sample is 0 or NaN (reuse `isForegroundSample` from `exact_distance.hpp`).
  2. One pass over the halo rect collecting, per distinct anchor, its bounding box and pixel count (a `std::unordered_map<int64_t, Box>` or a sorted vector).
  3. Oversize: box width or height `> maximumNucleusSizePx`: not a seed; its pixels blocked; counted with `countOversizeObjects` by the tile whose `tileRectAtLevel()` holds `anchorLevelPixel(anchor)` (refine's lambda, lines 609-614) and whose `mask()` admits it.
  4. Seeds plane: eligible anchor or -1. `labelledDistance(kName, seeds, ..., radiusPx, distance, label)`; then set `label = -1` on blocked pixels and `label = seed` on seed pixels (seed pixels own themselves whatever the limit says).
  5. Components: `labelRegions` over the halo rect, foreground `label != -1`, joins `label equal`, 4-connected; a cell is the component holding its nucleus's `anchorLevelPixel`; a component of the same label without that pixel is not chosen.
  6. Ownership: a cell is chosen only when `tileRectAtLevel()` holds its nucleus's `anchorLevelPixel` (the mask and ROI are judged by the filter at the tag, Task 2).
  7. `traceRegions` over the halo rect; `emitWholeRegions(context, components, stride, haloRectAtLevel, traced, chosen, measuredPlanes(context, 0, kName), 0, tags, &decorate)` where `tags[r]` is the nucleus anchor; `decorate` is Task 7's.
  8. Write the output plane: the tile pixels of chosen components get the cell's 1-based emission index, others 0.

- [ ] **Step 1: Write the failing tests**

Reuse `test_refine_objects.cpp`'s `Layout`, `Shape`, `Disc`, `AnchorSource` idioms (copy the small helpers into the new file or move them to `tests/algorithm/support/layout.hpp` in this task; moving is preferred). The scene is Float32 with `Layout::pixel`; `nuclei` raster is `layout.raw()`; run through `ts::runWithRasters(scene, spec, tileSize, {{"nuclei", &raw}}, 4, &provenance)`.

```cpp
TEST(ExpandCells, ParametersRoundTripByNameAndTyped)   // as refine's: catalog create(name, parameters()) equals typed; jsonOf equal
TEST(ExpandCells, ValidationRefusals)                  // the four texts above, plus an unknown key refused by finish()
TEST(ExpandCells, TwoDistantDiscsGrowByTheRadius)      // discs r=10 at (40,50) and (120,50), radiusPx 10: two cells, area of each == brute-force count of pixels within 10 of the disc; provenance == the disc anchors
TEST(ExpandCells, BisectorBetweenTwoDiscs)             // discs r=10 centres 24 apart, radiusPx 10: pixel-for-pixel equal to the brute-force nearest-seed assignment (tie rule of Task 4); no pixel in both cells
TEST(ExpandCells, LimitRasterStopsGrowthAndKeepsTheNucleusPiece) // limit raster 0 on a 3-px gap splitting a cell: no cell pixel in the gap; the piece without the nucleus is dropped
TEST(ExpandCells, OversizeNucleusGetsNoCellAndBlocksNeighbours)  // an 80x6 bar beside a disc, maximumNucleusSizePx 40: no bar cell, counts.oversize == 1, the disc's cell has no pixel inside the bar
```

The brute-force reference: for each pixel, the nearest nucleus pixel over all nucleus pixels of the layout, within radius, tie by (column, row).

- [ ] **Step 2: Run them to verify they fail**

Run: `./run-tests.sh -R 'algorithm.ExpandCells'`
Expected: compile failure on `ExpandCellsParameters`.

- [ ] **Step 3: Implement the parameters class, factory, registry entry and `apply()` steps 1 to 8 (with an empty `decorate`)**

Document the parameter table and behaviour in `segment.hpp` in the style of `RefineObjectsParameters` / `makeRefineObjects` (bullets: Seeds, Growth, One piece per cell, Ownership, Emit, Counters, first-tile checks, @throws, `@par Requirements UR-SEG-12`).

- [ ] **Step 4: Run the tests to verify they pass**

Run: `./build.sh --warnings-as-errors && ./run-tests.sh -R 'algorithm\.(ExpandCells|Registry)'`
Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add include/slideio/processor/algorithm src/algorithm tests/algorithm
git commit -m "feat(segment): segment.expand_cells grows each nucleus by a radius, cut by neighbours, a limit raster and oversize nuclei"
```

### Task 7: Compartment measurements

**Files:**
- Modify: `src/algorithm/segment/expand_cells.cpp` (the `decorate` callback and the sums pass)
- Test: `tests/algorithm/test_expand_cells.cpp`

**Interfaces:**
- Consumes: `MeasurementSet::set(name, value, unit)`, `context.input()` (the chain's planes over the halo rect, up to 3).
- Produces on every emitted cell, spec 4.5: `nucleus.area` and `cytoplasm.area` in level-0 square pixels (`count * levelScale * levelScale`), `nucleus.fraction = nucleus.area / area` where `area` is the record's own, `nucleus.plane.<i>.mean`, `cytoplasm.plane.<i>.mean`, `cell.plane.<i>.mean` for each input plane i, computed as the mean of the plane's samples over the compartment's pixels in row-major order; a `cytoplasm.*` mean is not set when the cytoplasm has no pixel.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(ExpandCells, CompartmentMeasurementsMatchHandSums)   // two-plane synthetic input (plane 0 = x, plane 1 = y as integers); one disc r=6, radiusPx 4: nucleus.area == disc pixel count, cytoplasm.area == cell area - nucleus.area, nucleus.fraction == ratio, each mean == sum/count computed in the test to 1e-9
TEST(ExpandCells, NucleusOutsideTheLimitKeepsItsPixels)    // limit raster 0 everywhere: the cell is the nucleus, cytoplasm.area == 0, find("cytoplasm.plane.0.mean") false, nucleus.fraction == 1
TEST(ExpandCells, MeasurementsAreInLevel0Units)             // run at analysis level 1 on a scene with two levels (makeSyntheticScene with a level of scale 2): nucleus.area is four times the level-1 pixel count
```

- [ ] **Step 2: Run them to verify they fail**

Run: `./run-tests.sh -R 'algorithm.ExpandCells'`
Expected: the three fail on missing measurements.

- [ ] **Step 3: Implement**

One pass over the halo rect after components are chosen: per chosen component, counts and per-plane sums for nucleus pixels (`seeds == anchor`) and for the rest; `decorate` sets the names above from them.

- [ ] **Step 4: Run the tests to verify they pass**

Run: `./build.sh --warnings-as-errors && ./run-tests.sh -R 'algorithm.ExpandCells'`
Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add src/algorithm/segment/expand_cells.cpp tests/algorithm/test_expand_cells.cpp
git commit -m "feat(segment): expand_cells measures nucleus, cytoplasm and whole-cell area and plane means"
```

### Task 8: Exactness, the stage, the working set

**Files:**
- Test: `tests/algorithm/test_expand_cells.cpp` (tiling), `tests/workspace/test_expand_cells_stage.cpp` (new; add to `tests/workspace/CMakeLists.txt`), `tests/algorithm/test_working_set_segment.cpp` (meter)

**Interfaces:**
- Consumes: Tasks 1 to 7; `tests/workspace/test_refine_stage.cpp`'s fixture pattern (`Workspace::create`, `layerLifecycle().declareSemantic`, `StageDefinition ... readsLayerAsRaster(...).writesLayer(...).pipeline(spec)`, `StageRunner(*workspace, id).run()`), `EdgeStore::parentOf`, `parentEdgeCount()`.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(ExpandCells, TilingInvariantAtThreeSizes)   // the seam scene of test_refine_objects (discs across and down the seams of a 700-px scene), radiusPx 12, maximumNucleusSizePx 40: tile sizes {64, 100, 257} and whole-level give the same objects (ts::expectSameObjects), the same provenance per object, the same oversize count; 64 is smaller than a cell
TEST(ExpandCells, RestrictionAdmitsACellWhereItsNucleusIs) // ROI (PipelineSpec roi) whose top edge cuts through a cell above its nucleus: the cell is emitted whole; an ROI excluding the nucleus's anchor but holding the cell's top: not emitted
```

`tests/workspace/test_expand_cells_stage.cpp`:
```cpp
TEST(ExpandCellsStage, CellsCarryParentEdgesFromTheirNuclei)   // layers cells (under pixel), nuclei (under cells); blobStage writes nuclei (9 discs); cell stage: colour_convert Rgb->Grey then segment.expand_cells nuclei="nuclei" radiusPx 10 maximumNucleusSizePx 120 targetLayer "cells", readsLayerAsRaster("nuclei", nuclei, ObjectAnchor), writesLayer(cells): Complete, objectsOf(cells) == 9, parentEdgeCount() == 9, parentOf(each nucleus) is a cell, edgesAsserted() == 9, derivedEdges() == 0
TEST(ExpandCellsStage, ContainsEdgesOffGrowsCellsWithoutEdges)   // nuclei beside cells, containsEdges false: Complete, 9 cells, parentEdgeCount() == 0
TEST(ExpandCellsStage, LimitFromATissueLayer)                     // readsLayerAsRaster("tissue", tissue, Membership) as limit: cells never leave tissue membership (check each cell polygon's pixels against the tissue objects, or use a tissue layer covering half the scene and assert no cell pixel beyond it)
TEST(ExpandCellsStage, StageIsExactAcrossConfigurations)          // two workspaces with tile sizes 100 and 256: same cell polygons and measurements
```

`test_working_set_segment.cpp`: a meter case for `segment.expand_cells` in the style of the refine case (read it first): measured bytes per halo pixel at or below `kBytesPerPixel` on the adversarial input the file uses; lower the constant only if the meter shows slack on all three compilers (it runs in CI).

- [ ] **Step 2: Run them to verify they fail or pass**

Run: `./run-tests.sh -R 'algorithm.ExpandCells|workspace.ExpandCellsStage|ws\.'`
Expected: the stage tests fail to compile until the file is added; the tiling test passes if Tasks 1 to 7 are right (fix the operation, not the test, if not).

- [ ] **Step 3: Make everything pass; add the test files to CMake**

- [ ] **Step 4: Run the full suite**

Run: `./build.sh --warnings-as-errors && ./run-tests.sh`
Expected: 100% tests passed (rerun once on the known Windows gtest-discovery flake).

- [ ] **Step 5: Commit**

```bash
git add tests
git commit -m "test(segment): expand_cells is exact at three tile sizes, stores parent edges and meets its working set"
```

### Task 9: Documentation and traceability

**Files:**
- Modify: `docs/requirements.md` (add UR-SEG-12 after UR-SEG-11 at line ~738, Should: "A stage shall be able to grow every object of a layer into a cell by a radius, stopped by neighbours and a limit raster, with a parent edge and compartment measurements"; change note at the top; catalog amendment near line 1500)
- Modify: `docs/superpowers/specs/sds/05-pipeline.md` (`EmitEdge`, `provenanceEdge()`, admission at the tag, the `runInto` edge rule), `docs/superpowers/specs/sds/04-workspace.md` (4.4 gate paragraph), `docs/superpowers/specs/sds/06-algorithm.md` (a `### segment.expand_cells` section after `segment.refine_objects` at line ~2196 in the same voice; rows in the parameter table near 202 and the working-set table near 286; "The six operations" heading becomes seven), `docs/superpowers/specs/sds/08-class-diagrams.md` (`Operation` and `OperationContext` boxes), `docs/traceability.md` (rows for UR-SEG-12 from the `TEST` names of `test_expand_cells.cpp`, `test_labelled_distance.cpp`, `test_expand_cells_stage.cpp`, and the pipeline/workspace tests of Tasks 1 to 3 under UR-EXT / UR-STG rows as those files' headers say; update the algorithm intro paragraph's operation count)
- Create: `docs/algorithms/cell-expansion.md` in the style of `docs/algorithms/tissue-detection.md` (the folder is untracked; add only this file): what it computes, the halo argument of spec 5.3, the tie rule, the limit and oversize rules, the measurement names.

- [ ] **Step 1: Write the documents**

- [ ] **Step 2: Check nothing else references the old operation count or the two-kind edge rule**

Run: `grep -rn "derived-from edge per tagged\|six operations\|provenanceBinding" docs/superpowers/specs/sds include | grep -v expand_cells`
Expected: every hit either updated or unrelated.

- [ ] **Step 3: Commit**

```bash
git add docs include
git commit -m "docs: segment.expand_cells, EmitEdge and admission at the tag in the SDS, requirements and traceability"
```
