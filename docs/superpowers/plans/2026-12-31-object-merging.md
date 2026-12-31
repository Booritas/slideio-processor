# Object Merging in `segment.refine_objects` Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** An action of `segment.refine_objects` can merge the raw objects its selection names (touching, or within a gap of background pixels) into groups, emit each group as one object or re-split it by its chain, with a derived-from edge to every raw object, identical at every tile size.

**Architecture:** Provenance tags become lists along the existing pipeline path (sink, tile filter, finishing step, seam merger, edge assertion). A new grouping kernel (`src/algorithm/detail/refine_merge.*`) computes gaps, paths, obstruction, continuity and bridges on an object map; `refine_objects.cpp` builds groups per merging action and processes a group's mask where it processed an object. A fourth count (merged objects) is plumbed like the three refinement counts.

**Tech Stack:** C++17, gtest, rapidjson (the `actions` JSON), the existing `detail::exactDistance`, `detail::labelRegions`, `detail::traceRegions`, `detail::emitRegions`.

**Spec:** `docs/superpowers/specs/2026-12-31-object-merging-design.md` (sections cited as §N below). Read it first; this plan argues from it.

**Branch:** `feat/merge-objects` of `D:/Projects/slideio/slideio-processor` (the design is committed there as 771c820). Build: `cmake --build build --config Release --parallel 8`; tests: `./run-tests.sh -R '<regex>'`. One build or test run at a time on the host.

## Global Constraints

- Action keys (§5.1): `mergeDistancePx`, int, absent or −1 means no merging, 0 to `maximumObjectSizePx` merges; `minimumBridgeIntensityFraction`, double, default 0, range 0 to 1, allowed above 0 only with `mergeDistancePx` ≥ 1. Refusals are `InvalidArgumentError` through `failAction(index, ...)` naming `actions` and the action's index: "key 'mergeDistancePx' must be from -1 to maximumObjectSizePx (<S>)", "key 'minimumBridgeIntensityFraction' must be from 0 to 1", "key 'minimumBridgeIntensityFraction' needs 'mergeDistancePx' of at least 1".
- Gap (§4): fewest background pixels on a 4-connected path = |Δx| + |Δy| − 1 for the nearest pixel pair by Manhattan distance. Touching = 4-adjacent = gap 0. Corner-only contact = gap 1. One straight background pixel = gap 1. One diagonal background pixel (offset (2, 2)) = gap 3.
- Nearest pair (§4): smallest Manhattan distance; X is the member with the smaller anchor; ties by row-major smaller x, then y.
- Path (§4): Bresenham from x to y, each diagonal step split as horizontal step then vertical step, end pixels excluded; exactly `gap` pixels.
- Related (§4): both owned by the action; gap ≤ d; every path pixel is background whose nearest raw object (Euclidean centre distance, ties to the smaller anchor) is X or Y; when f > 0 and the path is not empty, min of plane 0 over the path ≥ f × min(shoulder mean of X, shoulder mean of Y), shoulders = the object's pixels within Chebyshev 2 of a path pixel. A non-finite plane value on the path makes the pair not continuous.
- Bridge (§4): path pixels plus lens pixels (background, nearest object X or Y, dX + dY ≤ g + 1 with g the Euclidean centre distance of the nearest pair, exact EDTs from pixel centres) restricted to lens pixels 4-connected to the path or to a member through lens or path pixels. No bridge for gap 0.
- Mask = members ∪ bridges; oversize (§5.3 step 3) when any mask pixel is on the context border inside the level, or the mask's box exceeds S, or any relation or bridge test would read beyond the context. Keep emits each member unchanged under `oversizeKey(anchor)`; Drop emits nothing; Fail throws naming the first member's anchor and the mask's box.
- Join key of a merged object or a piece: packed level-0 corner of the **mask's** first pixel in row-major order.
- Provenance of an emitted region (§5.4): a sorted, duplicate-free list of packed anchors; a piece carries the anchors of the members whose pixels it shares, or every member's when it shares none; a whole merged object every member's.
- Halo (§5.6): `S + h` when no action merges; `S + 2·D + 4 + h` when one does, D the largest `mergeDistancePx` over merging actions.
- Counts (§5.5): merged = Σ(members − 1) over non-oversize groups of two or more, counted by the tile admitting the mask's first pixel; removed and kept-whole once per group; oversize once per member at its raw anchor.
- A producer whose `admitAtTag` is true must carry at most one tag; several is `InternalError`.
- Commit by explicit paths, never `git add -A`; never stage `build.log`, `tmp/`, `docs/algorithms/tissue-detection.md`.
- GCC/Clang build with `-Werror` in CI: no unused variables, no sign-compare warnings, no missing `default` in switches over enums with all cases handled (follow the surrounding code).

## Review Focus

1. **`mergeDistancePx` equal to `maximumObjectSizePx`** must be accepted and one above refused: the bound is inclusive. Test in Task 4.
2. **A group oversize only through a bridge**: two members each inside the size whose mask (with the bridge's lens) exceeds S by one pixel, or whose bridge pixel lies on the context border. Keep must emit the members individually with bit-62 keys at every tile size. Test in Task 7 (whole-image reference against three sizes).
3. **An object named by two actions' selections**, the first not merging, the second merging: the first owns it, the second's group must not include it even when it is within the distance of the group's members. Test in Task 6.
4. **A non-finite plane value on the path** with the continuity criterion on: the pair is not related; with the criterion off it is. Test in Task 5.
5. **A raw object rasterised into several 4-connected parts** (the raw layer at a finer level) joining a group: every part is in the mask, and the group's key is the mask's first pixel at every tile size. Test in Task 7 (reuse `TilingInvariantWhenRawLayerIsFiner`'s scene with a merging action).

---

### Task 1: Provenance tag lists on the whole-object path

**Files:**
- Create: `src/pipeline/detail/provenance_tags.hpp` (header-only)
- Modify: `include/slideio/processor/core/flow.hpp` (`ObjectSink`), `src/core/flow.cpp`
- Modify: `include/slideio/processor/pipeline/operation.hpp` (`ObjectFinishContext`, `OperationContext::emitObject`), `src/pipeline/operation_context.cpp`
- Modify: `src/pipeline/detail/tile_evaluator.hpp/.cpp` (`TileObjectFilter`), `src/pipeline/detail/finishing_sink.hpp/.cpp`
- Modify: `tests/algorithm/support/harness.hpp/.cpp` (`DirectObjectSink`, `CollectingSink`, `runWithRasters`), `tests/pipeline/test_object_finishing.cpp`
- Test: `tests/pipeline/test_object_finishing.cpp`

**Interfaces:**
- Produces: `detail::ProvenanceTags` — in `src/pipeline/detail/provenance_tags.hpp`, namespace `slideio::processor::detail`:
  ```cpp
  class ProvenanceTags {
  public:
      ProvenanceTags() = default;                                   // none
      explicit ProvenanceTags(int64_t tag);                         // none when tag == -1
      ProvenanceTags(const int64_t* tags, int32_t count);           // sorts, drops duplicates and -1
      int32_t count() const noexcept;
      const int64_t* data() const noexcept;                         // count() entries, ascending
      int64_t first() const noexcept;                               // -1 when none
      bool empty() const noexcept { return count() == 0; }
      bool operator==(const ProvenanceTags&) const noexcept;        // by value
      bool operator!=(const ProvenanceTags&) const noexcept;
  private:
      int64_t single_ = -1;        // the one tag when count() == 1
      std::vector<int64_t> many_;  // used when count() >= 2; one tag allocates nothing
  };
  ```
- Produces, public API: `ObjectSink::emitTagged(const ObjectRecord&, const int64_t* provenance, int32_t provenanceCount, int64_t joinKey)` and `emitTaggedOwned(ObjectRecord&&, const int64_t*, int32_t, int64_t)`, both virtual with defaults: count 0 → `emitKept`/`emitOwned`; count 1 → the single-tag form (so a sink overriding only that still sees one tag); count ≥ 2 → `emitKept`/`emitOwned` with the tags ignored, as the single-tag default ignores its tag today. A sink that needs every tag overrides the list forms; the framework's own sinks (`TileObjectFilter`, `FinishingSink`, the test sinks) do, and the storage writer never needs them because the finishing step asserts the edges itself. The single-tag virtuals stay.
- Produces: `ObjectFinishContext` appended fields `const int64_t* provenanceTags = nullptr; int32_t provenanceTagCount = 0;` while `provenance` stays the first tag or −1.
- Produces: `OperationContext::emitObject(const ObjectRecord&, const int64_t* tags, int32_t count)` and the `ObjectRecord&&` form; the `int64_t` forms call them with count 1 (0 for −1).
- Produces: `FinishingSink::emitTagged/emitTaggedOwned` list overrides finishing with the list in the context and tracing one `(id, tag)` pair per tag; the single-tag overrides forward to the list ones. `TileObjectFilter` list overrides admit at the tag only when `admitAtTag_` and count == 1; `admitAtTag_` with count ≥ 2 throws `InternalError("TileObjectFilter: a producer admitting at its tag emitted <n> tags")`.
- Produces, test support: `ts::runWithRasters` gains a trailing optional `std::vector<std::vector<int64_t>>* provenanceLists = nullptr` filled per object in id order (the existing `std::vector<int64_t>* provenance` keeps the first tag or −1); `DirectObjectSink` and `CollectingSink` override the list forms and keep lists.

- [ ] **Step 1: Write the failing tests** in `tests/pipeline/test_object_finishing.cpp`, beside `Provenance.StoredTaggedObjectsGetOneEdgeEach` (line 807), reusing its fixture:

```cpp
TEST(Provenance, ListTaggedObjectGetsOneEdgePerTag) {
    // One object emitted through context.emitObject(record, tags, 3) with
    // tags {anchorC, anchorA, anchorB}: the run asserts exactly three
    // derived-from edges from the stored object, one per tag, and
    // provenanceEdgeCount() is 3.
}
TEST(ObjectFinishing, FinishContextSeesEveryTag) {
    // A producer whose finishObject records context.provenanceTags: given
    // tags {7, 3, 3, -1}, it sees count 2, tags {3, 7}, provenance 3.
}
TEST(ObjectFinishing, AdmitAtTagRefusesSeveralTags) {
    // A producer with provenanceEdge() == Contains (admitAtTag) emitting two
    // tags: InternalError whose message contains "admitting at its tag".
}
TEST(ObjectFinishing, DefaultListFormDegradesToTheSingleTagForm) {
    // A sink overriding only the single-tag emitTagged and emitKept: the list form with one
    // tag reaches the single-tag override with that tag; with zero tags it reaches emitKept;
    // with two tags it reaches emitKept (the record is kept, the tags are not seen).
}
```

- [ ] **Step 2: Run them to verify they fail to compile** (no list overloads yet): `cmake --build build --config Release --parallel 8` fails in `test_object_finishing.cpp`.

- [ ] **Step 3: Implement `ProvenanceTags`, the `ObjectSink` list virtuals and defaults, `ObjectFinishContext` fields, `OperationContext::emitObject` list forms, `TileObjectFilter` and `FinishingSink` list paths**, per the Interfaces block. `FinishingSink::trace(ObjectId, const ProvenanceTags&)` pushes one pair per tag under the mutex. Keep `pass`/`finishAndPass` taking `const ProvenanceTags&`.

- [ ] **Step 4: Update the test sinks** in `tests/algorithm/support/harness.cpp` (lines 338 and 374) and `tests/pipeline/test_object_finishing.cpp` (the sinks at lines 230, 600, 660) to override the list forms and keep lists; add `provenanceLists` to `runWithRasters`.

- [ ] **Step 5: Build and run** `./run-tests.sh -R 'ObjectFinishing|Provenance|OperationContextTest|RefineObjects|ExpandCells|Watershed'`. Expected: all pass, the four new tests included.

- [ ] **Step 6: Commit**

```bash
git add src/pipeline/detail/provenance_tags.hpp include/slideio/processor/core/flow.hpp src/core/flow.cpp include/slideio/processor/pipeline/operation.hpp src/pipeline/operation_context.cpp src/pipeline/detail/tile_evaluator.hpp src/pipeline/detail/tile_evaluator.cpp src/pipeline/detail/finishing_sink.hpp src/pipeline/detail/finishing_sink.cpp tests/algorithm/support/harness.hpp tests/algorithm/support/harness.cpp tests/pipeline/test_object_finishing.cpp
git commit -m "feat: provenance tags as lists through the object sink, tile filter and finishing step"
```

---

### Task 2: Tag lists through seam fragments and region emission

**Files:**
- Modify: `include/slideio/processor/pipeline/operation.hpp` (`emitSeamFragment`), `src/pipeline/operation_context.cpp`, `src/pipeline/detail/operation_context_state.hpp` (`SeamFragmentCallback`)
- Modify: `include/slideio/processor/pipeline/seam_merger.hpp` (`addFragment`), `src/pipeline/seam_merger.cpp`, `src/pipeline/detail/seam_merger_access.hpp` (`SeamFragment`, `SeamComponent`, `ClosedComponent`)
- Modify: `src/pipeline/executor.cpp` (the `seamFragment` lambda, line ~553)
- Modify: `src/algorithm/detail/region_emit.hpp/.cpp` (`emitRegions`, `emitWholeRegions`)
- Test: `tests/pipeline/test_seam_merger.cpp`, `tests/pipeline/test_operation.cpp`

**Interfaces:**
- Consumes: `detail::ProvenanceTags` (Task 1).
- Produces: `OperationContext::emitSeamFragment(const Polygon&, LayerId, const IntensityPartial*, int32_t partialCount, int64_t joinKey, const int64_t* tags, int32_t tagCount)`; the six-argument `int64_t provenance` form calls it with count 1 or 0.
- Produces: `SeamMerger::addFragment(int64_t tileIndex, const Polygon&, LayerId, const IntensityPartial*, int32_t partialCount, int64_t joinKey, const int64_t* tags, int32_t tagCount, bool admitAtTag)`; the existing `int64_t provenance` form forwards. `SeamFragment::provenance`, `SeamComponent::provenance`, `ClosedComponent::provenance` become `detail::ProvenanceTags`; `join` compares with `operator!=` and the `InternalError` message prints both lists as comma-separated anchors; `emit` judges admission at `provenance.first()` when `admitAtTag` (the count is 1 by Task 1's rule) and passes the list to `sink.emitTaggedOwned(..., data(), count(), joinKey)`; the untagged-and-key-0 shortcut uses `empty()`.
- Produces: `SeamFragmentCallback` takes `(const Polygon&, LayerId, const IntensityPartial*, int32_t count, int64_t joinKey, int64_t tileIndex, const detail::ProvenanceTags& tags, bool admitAtTag)`.
- Produces: `detail::emitRegions(..., const std::vector<int64_t>* provenanceLists, ...)` overload: region r is tagged with `provenanceLists[r]` (empty = untagged); the `const int64_t* provenance` form builds one-element lists. Same for `emitWholeRegions`.

- [ ] **Step 1: Write the failing tests** in `tests/pipeline/test_seam_merger.cpp` beside `MergedObjectCarriesItsFragmentsProvenance` (line 889):

```cpp
TEST(SeamMerger, MergedObjectCarriesItsFragmentsTagList) {
    // Two fragments of one key, both added with tags {5, 9}: the merged object
    // reaches the sink's list emitTaggedOwned with count 2 and tags {5, 9}.
}
TEST(SeamMerger, DisagreeingTagListsAreInternalError) {
    // Fragments of one key with tags {5, 9} and {5}: InternalError whose message
    // contains "different provenance" and "5,9".
}
TEST(SeamMerger, SpilledFragmentKeepsItsTagList) {
    // As test_seam_spill.cpp forces spilling (a budget too small for the second
    // fragment): the merged object still carries {5, 9}.
}
```
And in `tests/pipeline/test_operation.cpp` beside `SeamFragmentOverloadsPassProvenanceMinusOne` (line 413): `SeamFragmentListOverloadPassesTheTags` — the callback receives tags {2, 4} for `emitSeamFragment(..., key, tags, 2)` and an empty list for the five-argument form.

- [ ] **Step 2: Run them to verify they fail to compile.**

- [ ] **Step 3: Implement** the signatures of the Interfaces block. Read `seam_merger.cpp` lines 140–180 (join), 345–355 (close), 505–515 (read back), 560–580 (emit), 610–640 (add) before changing them; the spill path writes geometry only, the list stays in memory on the component, as the single tag did.

- [ ] **Step 4: Build and run** `./run-tests.sh -R 'SeamMerger|SeamSpill|FragmentMerge|OperationContextTest|Seg3|RefineObjects|ExpandCells|Watershed|Multiresolution'`. Expected: all pass.

- [ ] **Step 5: Commit**

```bash
git add include/slideio/processor/pipeline/operation.hpp src/pipeline/operation_context.cpp src/pipeline/detail/operation_context_state.hpp include/slideio/processor/pipeline/seam_merger.hpp src/pipeline/seam_merger.cpp src/pipeline/detail/seam_merger_access.hpp src/pipeline/executor.cpp src/algorithm/detail/region_emit.hpp src/algorithm/detail/region_emit.cpp tests/pipeline/test_seam_merger.cpp tests/pipeline/test_operation.cpp
git commit -m "feat: provenance tag lists through seam fragments and region emission"
```

---

### Task 3: The merged-object count

**Files:**
- Modify: `include/slideio/processor/pipeline/operation.hpp` (`countMergedObjects` after `countOversizeObjects`), `src/pipeline/operation_context.cpp`, `src/pipeline/detail/operation_context_state.hpp` (`mergedCounter`), `src/pipeline/detail/tile_evaluator.hpp` (`RunCounters::mergedObjects`, `reset`), `src/pipeline/detail/tile_evaluator.cpp` (line ~294 wiring), `include/slideio/processor/pipeline/pipeline.hpp` + `src/pipeline/pipeline.cpp` (`mergedObjectCount()`)
- Modify: `include/slideio/processor/workspace/stage_runner.hpp` + `src/workspace/stage_runner.cpp` (`mergedObjects()`, the `merged` member, the JSON key `"mergedObjects"` after `"oversizeObjects"`), `include/slideio/processor/run/slide_run_result.hpp` + `src/run/slide_run_result.cpp` + `src/run/slide_run.cpp` (`stageMergedObjects(int32_t)`, `addStage` gains `int64_t mergedObjects` after `oversizeObjects`)
- Modify: `tests/algorithm/support/harness.hpp/.cpp` (`RefinementCounts::merged`, filled from `pipeline.mergedObjectCount()` beside line 471)
- Modify tests pinning the stage JSON: `tests/workspace/test_import_stage.cpp` (lines 320, 597), `tests/workspace/test_object_stage.cpp` (line 376), `tests/workspace/test_stage_runner.cpp` (line 1199): add `"mergedObjects":0` after `"oversizeObjects":0`
- Test: `tests/pipeline/test_operation.cpp` (the test for `countKeptWholeObjects`, found with `grep -n KeptWhole tests/pipeline/test_operation.cpp`), `tests/workspace/test_refine_stage.cpp` (line 180 area), `tests/run/` (the test reading `stageKeptWholeObjects`, found with `grep -rn stageKeptWholeObjects tests/`)

**Interfaces:**
- Produces: `void OperationContext::countMergedObjects(int64_t count)` (same contract as `countKeptWholeObjects`: non-negative, atomic, validated and dropped in an accumulation pass); `int64_t Pipeline::mergedObjectCount() const noexcept`; `int64_t StageRunner::mergedObjects() const noexcept`; `int64_t SlideRunResult::stageMergedObjects(int32_t index) const`; `ts::RefinementCounts::merged`. In `tests/algorithm/test_refine_objects.cpp`, `expectCounts` keeps its signature and a new `void expectMerged(const Tagged& run, int64_t merged, const std::string& label = "")` is added; every existing `expectCounts` call also gets `expectMerged(run, 0)` beside it so the older tests pin that nothing merges without the key.

- [ ] **Step 1: Write the failing tests**: mirror each existing kept-whole test with a merged one (`CountMergedObjectsReachesThePipeline`, the stage JSON pins, `stageMergedObjects` on a run result, `runner.mergedObjects()` 0 after a plain refine stage).
- [ ] **Step 2: Verify they fail** (compile errors on the new names).
- [ ] **Step 3: Implement** every site listed under Files, following the kept-whole plumbing exactly (Doxygen included, citing UR-SEG-18).
- [ ] **Step 4: Build and run** `./run-tests.sh -R 'OperationContextTest|StageRunner|ImportStage|ObjectStage|RefineStage|SlideRun'`. Expected: pass.
- [ ] **Step 5: Commit** with explicit paths: `git commit -m "feat: the merged-object count through OperationContext, Pipeline, StageRunner and SlideRunResult"`.

---

### Task 4: The action keys `mergeDistancePx` and `minimumBridgeIntensityFraction`

**Files:**
- Modify: `src/algorithm/segment/refine_objects.cpp` (`RefineActionValues` line 37, `Action` line 192, `parseActions`, `writeActions`, `checkAction`, `makeFrom`, `RefineAction` setters after line 1049), `include/slideio/processor/algorithm/segment/segment.hpp` (`RefineAction` declarations after `maximumNeckRatio`, line 1336, with Doxygen as the neighbours have; the class comment's key table)
- Test: `tests/algorithm/test_refine_objects.cpp`

**Interfaces:**
- Produces: `RefineAction& RefineAction::mergeDistancePx(int32_t distancePx);` (−1 = none, the default) and `RefineAction& RefineAction::minimumBridgeIntensityFraction(double fraction);`. `Action` gains `int32_t mergeDistancePx = -1; double minimumBridgeIntensityFraction = 0.0; bool merges() const { return mergeDistancePx >= 0; }`. `writeActions` writes `"mergeDistancePx"` only when ≥ 0 and `"minimumBridgeIntensityFraction"` only when > 0, after `"maximumNeckRatio"`. `checkAction(size_t index, const Action&, int32_t maximumObjectSizePx)` applies the three refusals of the Global Constraints.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(RefineObjects, MergeKeysRoundTripByNameAndTyped) {
    // Typed: RefineAction().select("a").mergeDistancePx(3).minimumBridgeIntensityFraction(0.5);
    // the actions JSON contains "mergeDistancePx":3 and "minimumBridgeIntensityFraction":0.5;
    // catalog.create(kName, p)->parameters() JSON equals p's.
    // Typed without merge keys: the JSON holds neither key (unchanged from today).
    // By name with "mergeDistancePx":0 only: round-trips; a fraction of 0 is not written.
    // halo(): S + h without merging, S + 2*3 + 4 + h with mergeDistancePx 3 (h = 0 for no chain,
    // 16 for splitAction's distance transform).
}
TEST(RefineObjects, MergeKeyRefusals) {
    // mergeDistancePx -2 → "must be from -1 to maximumObjectSizePx (64)";
    // mergeDistancePx 65 with maximumObjectSizePx 64 → refused; 64 → accepted;
    // minimumBridgeIntensityFraction 1.5 → "must be from 0 to 1";
    // fraction 0.5 with mergeDistancePx absent → "needs 'mergeDistancePx' of at least 1";
    // fraction 0.5 with mergeDistancePx 0 → the same; each by name and typed, naming the action index.
}
```
- [ ] **Step 2: Verify they fail** (unknown key / no setter).
- [ ] **Step 3: Implement** per Interfaces. The halo in the constructor: `D = max mergeDistancePx over actions with merges()`; `halo_ = S + h` when no action merges, else `S + 2*D + 4 + h`, with the int32 overflow check kept.
- [ ] **Step 4: Run** `./run-tests.sh -R 'RefineObjects'`. Expected: pass, `ParametersRoundTripByNameAndTyped` untouched and green.
- [ ] **Step 5: Commit** `git commit -m "feat: refine action keys mergeDistancePx and minimumBridgeIntensityFraction"`.

---

### Task 5: The grouping kernel

**Files:**
- Create: `src/algorithm/detail/refine_merge.hpp`, `src/algorithm/detail/refine_merge.cpp` (add to the engine library's sources beside `refine_pieces.cpp`: `grep -n refine_pieces src/CMakeLists.txt src/algorithm/CMakeLists.txt`)
- Test: `tests/algorithm/test_refine_merge.cpp` (register beside `test_refine_objects.cpp` in `tests/algorithm/CMakeLists.txt`, line 52)

**Interfaces:**
- Produces, namespace `slideio::processor::detail`:
  ```cpp
  /// The raw objects of one context as the kernel reads them.
  struct ObjectMap {
      const int32_t* objectAt;   // width*height entries: object index, -1 background
      int64_t width, height;
      const int64_t* anchors;    // per object index: the raw anchor
      /// Whether context pixel (x, y) lies inside the level (pixels beyond the
      /// context that lie inside the level are "beyond": unknown).
      std::function<bool(int64_t x, int64_t y)> insideLevel;
  };
  struct NearestPair { Point64 a; Point64 b; int64_t gap; };  // a in X, b in Y; gap = |dx|+|dy|-1
  /// X is the member with the smaller anchor; ties by row-major a then b.
  NearestPair nearestPair(const ObjectMap&, int32_t x, const Rect64& boxX, int32_t y, const Rect64& boxY);
  /// The 4-connected Bresenham segment from a to b without its ends, horizontal step first.
  std::vector<Point64> fourConnectedPath(Point64 a, Point64 b);
  enum class Reach { Known, Beyond };
  /// The nearest object to background pixel p by Euclidean centre distance over the
  /// pixels within Chebyshev `radius`, ties to the smaller anchor; -1 when none within
  /// the radius. Beyond when the square around p leaves the map on a side inside the level.
  int32_t nearestObjectTo(const ObjectMap&, Point64 p, int64_t radius, Reach& reach);
  enum class PathVerdict { Open, Obstructed, Beyond };
  /// Open when every path pixel is background whose nearest object within radius d+1 is x or y.
  PathVerdict pathVerdict(const ObjectMap&, const std::vector<Point64>& path, int32_t x, int32_t y, int64_t d);
  /// The continuity criterion of §4: false for an empty path only when fraction > 0 is
  /// not applicable (callers skip it); a non-finite plane value on the path → false.
  bool pathContinuous(const ObjectMap&, const std::vector<Point64>& path, int32_t x, int32_t y,
                      const std::function<double(int64_t, int64_t)>& plane0, double fraction);
  /// Marks the bridge of pair (x, y) in `bridge` (width*height, 0 none, else groupId):
  /// the path, plus the restricted lens over the block boxX ∪ boxY grown by d + 2,
  /// using exact Euclidean distance transforms from the members' pixel centres.
  /// Reach::Beyond when a nearest-object test around a lens pixel leaves the map.
  Reach markBridge(const ObjectMap&, int32_t x, const Rect64& boxX, int32_t y, const Rect64& boxY,
                   const NearestPair&, const std::vector<Point64>& path, int64_t d, int32_t groupId,
                   std::vector<int32_t>& bridge);
  /// Union-find: group id (the smallest member index) per object, -1 for objects not in `candidates`.
  std::vector<int32_t> groupsOf(int32_t objectCount, const std::vector<int32_t>& candidates,
                                const std::vector<std::pair<int32_t, int32_t>>& related);
  ```

- [ ] **Step 1: Write the failing tests** in `tests/algorithm/test_refine_merge.cpp`, grids spelt as `test_refine_objects.cpp`'s `gridOf` spells them (digits are object index + 1, `0` background), `insideLevel` always true unless the test says:

```cpp
TEST(RefineMerge, GapCountsFourConnectedBackground) {
    // "110022": objects 0 and 1 on one row with two background pixels: gap 2, a=(1,0), b=(4,0).
    // "1100"/"0022": corner contact at (1,0)-(2,1): gap 1.  "12": gap 0 (4-adjacent).
    // "1000"/"0000"/"0002": offset (3,2) → gap 4. Ties: two equally near pairs → the row-major first a.
}
TEST(RefineMerge, PathIsBresenhamHorizontalFirst) {
    // Bresenham from (0,0) to (3,2) visits (0,0),(1,1),(2,1),(3,2) (error term 2dy-dx = 1 steps y
    // first); splitting each diagonal step as horizontal then vertical gives
    // (0,0),(1,0),(1,1),(2,1),(3,1),(3,2); without the ends:
    // fourConnectedPath({0,0},{3,2}) == {(1,0),(1,1),(2,1),(3,1)}, 4 = |dx|+|dy|-1 pixels.
    // ({0,0},{1,1}) == {(1,0)}; ({0,0},{1,0}) == {}; ({0,0},{0,3}) == {(0,1),(0,2)};
    // ({3,2},{0,0}) mirrors: the caller always passes a (in X, the smaller anchor) first, so pin
    // only that direction. Every consecutive pair of the result is 4-adjacent.
}
TEST(RefineMerge, PathVerdicts) {
    // "10002": Open at d=3.  "10302": Obstructed (object 2 on the path).
    // "100002"/"000300" with the path pixel (3,0) nearer to object 2 at (3,1) than to 0 or 1: Obstructed.
    // Path pixel at the map's edge with insideLevel true beyond it: Beyond; with insideLevel false: Known/Open.
}
TEST(RefineMerge, ContinuityUsesTheShoulders) {
    // "11000022" plane0: objects at 1.0, gap pixels 0.8 → continuous at 0.5, not at 0.9;
    // one gap pixel NaN → not continuous at any fraction > 0; shoulders: with X's far pixels at 10.0
    // and its two pixels nearest the gap at 1.0, the shoulder mean is 1.0 (the far pixels, beyond
    // Chebyshev 2 of the path, do not count).
}
TEST(RefineMerge, BridgeIsPathPlusRestrictedLens) {
    // Two 5x5 squares at gap 3 on one row: bridge pixel count = 3 (path) + lens pixels; the lens
    // equals the brute-force set {p background: nearest ∈ {X,Y}, dX+dY ≤ g+1} intersected with its
    // 4-connected component through the path/members; the reviewer's stray pixel case (design §11.3):
    // a lens pixel whose four neighbours are outside the lens is not marked.
    // Gap 0 pairs: markBridge is not called (the caller's rule) — no test here.
    // Two pairs whose lenses overlap: each pixel marked for one group only (the nearest object's).
}
TEST(RefineMerge, GroupsAreTransitiveOverCandidates) {
    // 5 objects, candidates {0,1,2,4}, related {(0,1),(1,2),(3,4)}: groups {0,0,0,-1,4}.
}
```
- [ ] **Step 2: Run to verify they fail** (no header).
- [ ] **Step 3: Implement** `refine_merge.hpp/.cpp`. The EDTs: lay the member's pixels as a mask with a one-pixel background border (as `objectDistance` in `refine_objects.cpp` does) and call `detail::exactDistance` on the *complement* (distance from each block pixel to the nearest member pixel centre); check its argument convention in `src/algorithm/detail/distance.hpp` first. Lens restriction: flood 4-connected from the path pixels and from the members' pixels over lens ∪ path pixels; keep what is reached.
- [ ] **Step 4: Run** `./run-tests.sh -R 'RefineMerge'`. Expected: pass.
- [ ] **Step 5: Commit** `git commit -m "feat: grouping kernel for object merging: gap, path, verdicts, bridge, groups"`.

---

### Task 6: Groups in `segment.refine_objects`

**Files:**
- Modify: `src/algorithm/segment/refine_objects.cpp` (`apply`, `actionOf`, `refine`, `objectDistance`, the `Emitted` struct, the constructor's per-tile scratch)
- Test: `tests/algorithm/test_refine_objects.cpp`

**Interfaces:**
- Consumes: Task 5's kernel; Task 3's `countMergedObjects`; Task 2's `emitRegions` list overload; Task 4's `Action::merges()`.
- Produces: `struct Emitted { int64_t key; std::vector<int64_t> provenance; }`; a `struct Group { std::vector<int32_t> members; int32_t minX, minY, maxX, maxY; bool onBorder, inTile, beyond; int32_t id; }` built per action; the mask predicate `inMask(x, y)` = `objectAt(x, y)` ∈ members or `bridge[y*width+x] == group.id`; `refine(...)` and `objectDistance(...)` take the mask predicate and the group's box instead of an object.

- [ ] **Step 1: Write the failing tests** in `tests/algorithm/test_refine_objects.cpp`. New layouts (keep `standardLayout()` as is):
  - `pairLayout(gap)`: two discs of radius 8 on one row, centres 16 + gap apart (so the nearest pixels have `gap` background pixels between them), at (40, 40) and (56 + gap, 40); a third disc of radius 8 at (120, 40); level 160 × 80.
  - `cornerLayout()`: two 6 × 6 squares meeting at one corner: (20, 20) and (26, 26).
  - `clumpLayout()`: the two-disc clump of `kClump` drawn as two raw objects (each disc its own shape; they overlap, so draw the second disc only where the first is not, giving two touching raw objects).

```cpp
TEST(RefineObjects, MergeTouchingEmitsOneObjectWithEveryEdge) {
    // clumpLayout, action select both, mergeDistancePx 0, no chain: one object whose area equals the
    // two raw areas; provenanceLists[0] == {anchor(0), anchor(1)} sorted; key irrelevant (whole);
    // counts: merged 1, removed 0, keptWhole 0, oversize 0.
}
TEST(RefineObjects, UnifyWithinDistanceBridgesTheGap) {
    // pairLayout(3), mergeDistancePx 3: one object with exactly one outer ring (Polygon::ringCount
    // minus holes == 1) whose area equals the two discs' pixel counts plus the bridge's pixel count,
    // the bridge computed in the test by building the layout's ObjectMap and calling markBridge
    // (the kernel is proven in test_refine_merge.cpp); its tag list is both anchors.
    // mergeDistancePx 2: two objects, each with its own one tag.
    // The third disc, selected but far, stays its own object with one tag in both runs.
}
TEST(RefineObjects, CornerContactIsGapOne) {
    // cornerLayout: mergeDistancePx 0 → two objects; 1 → one object with one outer ring whose area
    // is 72 + 1 (the corner pixel filled).
}
TEST(RefineObjects, GroupOfOneInAMergingActionPassesThrough) {
    // pairLayout(10), mergeDistancePx 3, no chain: three objects, none removed; removed count 0.
    // The same action without mergeDistancePx removes all three (today's rule): removed 3.
}
TEST(RefineObjects, MergeThenSplitRedrawsTheClump) {
    // clumpLayout draws the first disc whole and the second as the remainder, so the raw cut is
    // off-centre; action mergeDistancePx 0 + splitAction's chain, maximumNeckRatio 0.85: two
    // objects whose areas differ by less than 10% (the watershed redraws the cut at the neck).
    // For each emitted object, the set of raw shapes with a pixel centre inside its polygon
    // (Polygon::contains over the layout's pixels) equals its tag list; the two lists together
    // cover both anchors. Counts: merged 1, keptWhole 0, removed 0.
}
TEST(RefineObjects, FirstOwningActionWins) {
    // pairLayout(1): action 0 selects disc 0 only, no merging, empty chain (removes it);
    // action 1 selects discs 0 and 1 with mergeDistancePx 2: disc 1 is a group of one, emitted
    // whole with one tag; disc 0 removed; merged count 0. (Review Focus 3)
}
TEST(RefineObjects, UnselectedNeighbourNeverJoins) {
    // pairLayout(1) with disc 1 unselected: discs 0 and 2 selected with mergeDistancePx 5 → two
    // objects plus disc 1 passed through unchanged; no bridge touches disc 1's pixels.
}
TEST(RefineObjects, ContinuityKeepsADarkGapApart) {
    // pairLayout(2) with the scene's plane 0 at 1.0 inside the discs and 0.1 in the gap:
    // fraction 0.5 → two objects; fraction 0 → one; gap at 0.8 with fraction 0.5 → one.
}
TEST(RefineObjects, GroupOversizePolicies) {
    // pairLayout(3) with maximumObjectSizePx 20 (each disc's box 17 fits, the mask's box 17+3+17 does
    // not): Keep → the two discs emitted unchanged under oversizeKey(anchor) keys (joinKeys show
    // bit 62 when they cross a seam — run at tile 32 to force it), oversize count 2; Drop → neither;
    // Fail → InvalidArgumentError naming the first member's anchor and "x" in the box text.
}
TEST(RefineObjects, MergedCountIsMembersMinusGroups) {
    // A layout with a chain of four touching squares and a pair: merged == (4-1) + (2-1) == 4,
    // identical at tile sizes 64 and 257.
}
```
- [ ] **Step 2: Run to verify they fail** (merging ignored: wrong object counts).
- [ ] **Step 3: Implement** in `apply`:
  1. Ownership: `actionOf` for every object in the context (not only `inTile`); store `ownerOf[o]`.
  2. For each action k with `merges()`: candidates = objects with `ownerOf == k`; pair search over candidates whose boxes grown by `D_k + 1` intersect; `nearestPair`; skip when `gap > D_k`; `fourConnectedPath`; `pathVerdict` (Beyond → both marked `beyond`); `pathContinuous` when the fraction > 0 and the path is not empty; collect `related`. `groupsOf` → groups; for each related pair with gap > 0, `markBridge` (Beyond → the group's `beyond`).
  3. Non-merging actions and unowned objects: groups of one, no bridge.
  4. The loop runs over groups: `inTile` = any member in the tile rect (bridge pixels alone do not qualify a group — but a bridge pixel in the tile rect with no member there must still be *traced*: the mark step marks tile pixels of the mask, so a group is processed when any **mask** pixel is in the tile rect; use that).
  5. Oversize: `onBorder` of any mask pixel, box of the mask > S, or `beyond`. Keep → each member `emitUnchanged(..., oversizeKey(anchor))` with a one-element list; counts per member.
  6. Chain / no chain per §5.2; `refine` on the mask; keys from the mask's first pixel; provenance lists per piece as §5.4 (scan the piece's pixels for member indices).
  7. Counts: `countMergedObjects(Σ members−1)` by `countsHere(firstPixel of mask)`.
  8. `emitRegions` with the list overload.
  Per-tile scratch in the constructor: add `(S + 2)² × 8` (two float EDTs) + `16 × ` the context's pixel count upper bound for the object tables when any action merges; keep the SDS figure to be measured in Task 7.
- [ ] **Step 4: Run** `./run-tests.sh -R 'RefineObjects|RefineMerge|RefinePieces'`. Expected: all pass, every older test unchanged.
- [ ] **Step 5: Commit** `git commit -m "feat: segment.refine_objects merges the objects an action selects, touching or within a gap, and re-splits groups"`.

---

### Task 7: Tiling invariance and the working set

**Files:**
- Modify: `tests/algorithm/test_refine_objects.cpp` (a `mergeSeamScene()` beside `seamScene()`), `tests/algorithm/test_working_set_segment.cpp` (`Refinement::Merge`, `Refinement::MergeSplit` inputs), `src/algorithm/segment/refine_objects.cpp` (the declared per-tile figure, if the meter asks for more)

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(RefineObjects, MergeTilingInvariantAtThreeSizes) {
    // mergeSeamScene(): on the 700x700 level, pairs of discs (radius 10) at gaps 0 (touching,
    // drawn as two raw objects), 1 (corner), 2 and 4, placed so that for each of kTileSizes some
    // pair has its bridge crossing a column seam and some a row seam; chains of three touching
    // squares; one pair whose mask box exceeds S = 48 (oversize); singles; an unselected disc
    // within 2 of a selected one. Action: select all but the unselected disc, mergeDistancePx 4,
    // no chain. Reference at kWholeLevel; at 64, 100, 257: same object count, same anchors, same
    // areas, same sorted provenance lists per anchor, same join results, same counts
    // (merged, removed, keptWhole, oversize); the oversize pair leaves as two objects at every
    // size under Keep. Review Focus 2 and 5: add one pair oversize only through its lens and
    // run the finer-raw-layer variant (TilingInvariantWhenRawLayerIsFiner's scene) with
    // mergeDistancePx 0 on the clumps.
}
TEST(RefineObjects, MergeAndSplitTilingInvariantAtThreeSizes) {
    // The same scene with splitAction's chain added to the merging action and neckRatio 0.85:
    // identical at three sizes against the reference.
}
TEST(RefineObjects, RestrictionAdmitsAGroupWhereItsFirstPixelIs) {
    // An ROI holding the first pixel of a merged pair's mask but not the second disc: the merged
    // object is kept (one object); an ROI holding only the second disc's pixels: not kept.
}
```
And in `test_working_set_segment.cpp`: `RefineObjectsMergeBoundedOnPairs` and `RefineObjectsMergeSplitBoundedOnAdversarialInputs`, with `Refinement::Merge` (mergeDistancePx 4, no chain) and `Refinement::MergeSplit` (plus the split chain), inputs of disc pairs at gap 3 every 60 columns; plus `CatalogMirrorsRefineObjects` still green.

- [ ] **Step 2: Run to verify they fail** (`mergeSeamScene` undefined; the meter may exceed the declaration).
- [ ] **Step 3: Implement the scenes and inputs**; if the meter exceeds the declared per-tile figure, raise the declaration in the constructor to cover the measured peak with the margin the other operations keep, and record both figures for Task 8.
- [ ] **Step 4: Run** `./run-tests.sh -R 'RefineObjects|WorkingSetSegment'`. Expected: pass. Then the whole suite once: `./run-tests.sh` (about 8 minutes). Expected: all pass.
- [ ] **Step 5: Commit** `git commit -m "test: object merging identical at three tile sizes; working set of merging actions bounded"`.

---

### Task 8: Documentation and traceability

**Files:**
- Modify: `docs/requirements.md` (version 0.36 in the header table and date; "Changes in 0.36" before "Changes in 0.35" at line 11; **UR-SEG-18 (Should)** after UR-SEG-17 at line ~1096; UR-SEG-11's note "A merge of two objects into one is not part of this requirement (SDS `06-algorithm.md` §6.10)" → "… is UR-SEG-18's"; the catalog closure row at line ~2023: "Amended 2026-12-31 (0.36): still thirty-six operations; UR-SEG-18 is answered by a setting of `segment.refine_objects`")
- Modify: `docs/superpowers/specs/sds/06-algorithm.md` (§6.2 action table line 259: the two keys; §6.2 memory row line 339: the per-tile figures measured in Task 7; §6.7 `segment.refine_objects` from line 2538: paragraphs **Groups and bridges** (the relation, the bridge, the mask, the owner rule), amend **What one tile does**, **Join keys and provenance** (lists; the mask's first pixel), **Counts** (merged), **Why it is exact at any tile size** (the §6 argument of the design, the halo `S + 2D + 4 + h`), **Validation** (the three refusals in the factory's action check), the **Verified by** paragraph (the new tests), §6.10 "Not in v1: merging objects" at line 3694 → "Merging objects, since 0.36", keeping per-parent and a second selection as still out)
- Modify: `docs/superpowers/specs/sds/05-pipeline.md` (§5.1 around line 461 and 565: the tag is a list, `ObjectFinishContext::provenanceTags`, the list overloads, admit-at-tag producers carry one tag; §5.5 *Derived-from edges*: one edge per tag; §5.7 line ~2412: fragments agree on the list)
- Create: `docs/algorithms/object-merging.md` (the format of `docs/algorithms/relate.md`: title, the table with Rule/Operation name, Implementation, Public API, Requirements; §1 Purpose; the relation and the bridge in user terms with the gap counting examples (touching 0, corner 1, straight 1, diagonal 3); the two workflows: merge-only, and merge touching then re-split with the neck test; the counts; what is not merged (unselected neighbours, per-parent))
- Modify: `docs/traceability.md` (rows for UR-SEG-18: `tests/algorithm/test_refine_objects.cpp` with the new test names, `tests/algorithm/test_refine_merge.cpp`, `tests/pipeline/test_object_finishing.cpp` and `test_seam_merger.cpp` list tests, `tests/algorithm/test_working_set_segment.cpp`; the `tests/algorithm/` module paragraph at line ~323 mentions merging; the pipeline paragraph at line ~202 mentions tag lists)
- Modify: `docs/roadmap-mcp.md` (row 2.3: "*Done (library: a merging setting of `segment.refine_objects`: touching or within a gap, groups emitted whole or re-split, edges to every source; bindings follow).*"; rows 2.1 and 2.2: "bindings follow" → "bindings shipped")
- Modify: `docs/superpowers/specs/2026-12-31-object-merging-design.md` (as built: the `ProvenanceTags` representation, the per-tile figures, §9's README line dropped: the README has no refinement section, so nothing is added there)

- [ ] **Step 1: Write UR-SEG-18** in the form of UR-SEG-17 (statement, *Acceptance*, a note block), citing the acceptance cases of design §8 and the tests of Tasks 5–7 by name.
- [ ] **Step 2: Amend the SDS, the algorithm document, traceability, the roadmap and the design** as listed. Every number (halo, per-tile bytes, gap examples) copied from the design and Task 7's measurements, not invented.
- [ ] **Step 3: Check** `grep -n "UR-SEG-18" docs/requirements.md docs/traceability.md docs/superpowers/specs/sds/06-algorithm.md` finds each; `grep -n "bindings follow" docs/roadmap-mcp.md` finds only row 2.3.
- [ ] **Step 4: Commit** `git commit -m "docs: object merging: UR-SEG-18, SDS 05/06, algorithm document, traceability, roadmap 2.3"` with explicit paths.
