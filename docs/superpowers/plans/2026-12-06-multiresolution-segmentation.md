# Multiresolution Segmentation (`segment.multiresolution`) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Ship `segment.multiresolution`, partition-seeded Baatz & Schäpe region merging as a global-context operation at the run's analysis level, with the seed scale derived from the memory ceiling when the caller gives none, and the framework changes that make its memory declarable and its resolved configuration visible.

**Architecture:**
- The operation seeds each tile with a lattice of markers flooded over the gradient magnitude (or with a bound anchor raster), accumulates a region adjacency graph of exact integer aggregates per seed, folds the per-tile graphs into one, grows regions by local mutual best fitting without touching a pixel, then re-seeds each tile in `apply()` and emits the merged regions through the shared tracer and emitter.
- The framework gains one declaration, `Operation::accumulatedStateBytesOver(levelPixels, planeCount)`, so a global-context state that grows with the level is reserved and refused before a run; and one hook, `Operation::resolveForRun(const RunResolution&)`, called by `validate()` once the level and grid are known, through which the operation derives the seed scale and records it in its own bag. The executor builds a run's global-context instances from that bag, never from the spec's, and `Pipeline::resolvedParameters(k)` exposes it.

**Tech Stack:** C++17, GoogleTest, CMake/Conan (`./build.sh`, `./run-tests.sh`).

**Spec:** `docs/superpowers/specs/2026-10-12-multiresolution-segmentation-design.md` (the design) with `docs/superpowers/specs/2026-10-11-multiresolution-segmentation.md` (the feasibility note, §2 holds the fusion-factor formulas). Decisions taken on 2026-12-06 that amend the design (recorded in Task 10's amendment section):
1. The automatic seed scale is resolved by `validate()` through `resolveForRun`; tile instances are created from the run instance's bag; the spec's bag is never written. Persisting the resolved bag on the stage record is a follow-up, not part of this plan.
2. The internal seeder uses **lattice markers** (every level pixel whose x and y are multiples of `seedScalePx`), not local maxima: a flat area has no local maximum inside a tile and would fail the reach check.
3. The design's `workingSetBytesPerLevelPixel` now means per-call working set; the graph is declared through the new `accumulatedStateBytesOver` instead.

## Global Constraints

- **Branch:** `feat/multiresolution-segmentation` from `main` (b1caf2d) in `D:/Projects/slideio/slideio-processor`. Leave the untracked `build.log`, `docs/algorithms/` and `tmp/` alone. Nothing is pushed or merged to `main` by this plan.
- **Build and test:** `./build.sh` then `./run-tests.sh -R '<regex>'` for a task's tests, `./run-tests.sh` for the suite. Never run two `./run-tests.sh` at once.
- **Header lines:** every new source and test file starts with `// Requirements: UR-SEG-9, UR-SEG-3, UR-SEG-4, UR-SEG-5, UR-SEG-7, UR-EXE-2, UR-QA-3, UR-ALG-6, UR-ALG-8` (tests list the ones they cover). An existing file keeps its line and adds a requirement only if it gains one.
- **Messages name parameters, never values**, except where the design says otherwise: the seed-scale/minimum-region rejection names both values; the budget rejection names the seed scale, the implied bytes and the ceiling; the partition-density rejection names the declared and realised seed counts (design §6).
- **Catalog name:** `segment.multiresolution`. The catalog becomes twenty-seven operations.
- **Types:** `supportedTypes()` is `{Byte, Int8, UInt16, Int16}`; `arity()` Joint; `requiresUniformTypes()` true; one to four input planes (the bands); one `Int32` output plane holding each pixel's 1-based region index local to the tile, 0 elsewhere.
- **Exact arithmetic:** every accumulated aggregate (`n`, `Σ_c`, `Σ²_c`, perimeter, bbox, shared boundary) is `int64_t`; doubles appear only when a fusion factor is evaluated from them. `combine()` is then exactly associative (design §4).
- **Parameter bag** (keys, types, defaults, ranges; checked by the factory, messages name the key):

| Key | Type | Default | Range |
|---|---|---|---|
| `scale` | double | 50 | finite, > 0 |
| `colourWeight` | double | 0.9 | 0 to 1 |
| `compactnessWeight` | double | 0.5 | 0 to 1 |
| `bandWeights` | double array | absent (equal weights) | each finite and ≥ 0, sum > 0; one per input plane, checked by `outputPlaneCount` |
| `partitionSource` | string | `"InternalWatershed"` | `"InternalWatershed"` or `"AuxiliaryRaster"` |
| `auxiliaryName` | string | `""` | not empty with `AuxiliaryRaster` |
| `seedScalePx` | int | 0 (derive from the ceiling) | 0 (`InternalWatershed` only) or 1 to `maximumMarkerSpacingPx` |
| `maximumMarkerSpacingPx` | int | 64 | 1 to 536870911 (halo 2·spacing + 2 fits an `int32_t`) |
| `minimumRegionSizePx` | int | 0 (no check) | ≥ 0; when > 0, ≥ the resolved `seedScalePx` |
| `measurements` | string | every MeasurementKind | as `segment.watershed` |
| `targetLayer` | string | absent | a bound layer's name |

  Every key but `targetLayer` (absent when empty) and `bandWeights` (absent when not given) is always recorded, so the typed factory and the name path give byte-identical bags.
- **Seed identity:** `InternalWatershed`: the lattice point `(lx, ly)` in level coordinates, key `(ly << 32) | lx`. `AuxiliaryRaster`: the bound `Int64` raster's value (`-1` is no seed). A region's key is the smallest seed key it holds. Join keys are region keys.
- **Halo:** `InternalWatershed`: `Halo::uniform(2 * maximumMarkerSpacingPx + 2)`; `AuxiliaryRaster`: `Halo::uniform(1)`.

## Review Focus

1. **A restricted run** (polygon) whose seeds straddle the region's edge: seeds owning no pixel inside the region are dropped before growth and the run completes with the objects the restriction admits. Pinned by `Multiresolution.RestrictedRunDropsSeedsOutsideTheRegion` (Task 6).
2. **A level smaller than the seed scale** (one lattice point, no edges): one region, and the zero-merge rejection does not fire. Pinned by `Multiresolution.SingleSeedLevelIsOneRegion` (Task 6).
3. **Signed input** (`Int16` with negative samples): the gradient and the sums are exact; the partition equals the `Byte` mosaic's shifted by a constant. Pinned by `Multiresolution.SignedTypesGiveTheBytePartition` (Task 6).
4. **A zero band weight:** that band is ignored, so two blocks differing only in it merge. Pinned by `Multiresolution.ZeroBandWeightIgnoresTheBand` (Task 6).
5. **A level size that is not a multiple of the seed scale**, with tile sizes that are not either: partial lattice cells at the right and bottom edges, perimeter counting the level's edge, identical objects at every tile size. Pinned by `Multiresolution.TilingInvariantAtThreeSizes` (Task 6), whose scene is 237 × 203.

---

### Task 1: `accumulatedStateBytesOver`: state that grows with the level

**Files:**
- Modify: `include/slideio/processor/pipeline/operation.hpp` (after `accumulatedStateBytes`), `src/pipeline/operation.cpp`
- Modify: `include/slideio/processor/pipeline/operation_catalog.hpp` (`OperationFactory`, and `OperationCatalog::accumulatedStateBytesOver(name, levelPixels, planeCount)` beside the existing `accumulatedStateBytes(name, planeCount)`), `src/pipeline/operation_catalog.cpp`, `src/algorithm/detail/builtin_factory.hpp/.cpp`
- Modify: `src/pipeline/detail/run_plan.hpp` (`RunPlan`), `src/pipeline/detail/run_plan.cpp:515-545`
- Modify: `src/pipeline/executor.cpp:655-690`
- Test: `tests/pipeline/test_accumulated_state_over.cpp` (add to `tests/pipeline/CMakeLists.txt`)

**Interfaces:**
- Produces: `virtual int64_t Operation::accumulatedStateBytesOver(int64_t levelPixels, int32_t planeCount) const;` default 0. The bytes an instance's state grows by after accumulating `levelPixels` level pixels (in any number of tiles, halos included) and combining any instances covering together that many, beyond `accumulatedStateBytes(planeCount)`. Must be monotone in `levelPixels`. Negative counts as 0.
- Produces: `OperationFactory::accumulatedStateBytesOver(int64_t, int32_t)` default 0; `BuiltinFactory` forwards to its prototype.
- Produces in `RunPlan`: `std::vector<int64_t> accumulatedStateBytes` keeps its meaning for **one tile instance**: `accumulatedStateBytes(planes) + accumulatedStateBytesOver(largest halo'd tile area, planes)`; new `std::vector<int64_t> runInstanceStateBytes`, parallel: `accumulatedStateBytes(planes) + accumulatedStateBytesOver(Σ over the grid's tiles of the halo'd tile area, planes)`. The halo'd area of a tile is `(w + chainHalo.left + chainHalo.right) × (h + top + bottom)` with saturating arithmetic.
- The validate check becomes `tileBytes + Σ runInstanceStateBytes + max accumulatedStateBytes ≤ ceiling`; the executor reserves `Σ runInstanceStateBytes + largestPass` where each pass's cap is computed from the tile-instance figure as today, and its own re-check uses the same sums.

- [ ] **Step 1: Write the failing tests** in `tests/pipeline/test_accumulated_state_over.cpp`, using a probe operation (model it on the probes in `tests/pipeline/test_support/test_operations.hpp`) that is Joint, global-context, declares `accumulatedStateBytes(planes) = 1000` and `accumulatedStateBytesOver(pixels, planes) = pixels`, with `halo()` `Halo::uniform(2)`, and does nothing in accumulate/combine/finalize/apply:
  - `AccumulatedStateOver.PlanChargesTheRunInstanceOverTheHaloedTiles`: a 100 × 60 synthetic scene (`sceneWith`-style helper from `pipeline/test_support/synthetic_scene.hpp`), tile size 32 (`Configuration::tileSize`): after `validate()`, `detail::PipelineAccess::plan(pipeline)` has `runInstanceStateBytes[0] == 1000 + Σ_tiles (w_t + 4)(h_t + 4)` over the 4 × 2 grid's actual tile rects, and `accumulatedStateBytes[0] == 1000 + 36 * 36`.
  - `AccumulatedStateOver.ValidateRefusesAStateAboveTheCeiling`: with a `makeMemoryBudget(ceiling)` whose ceiling is `plan.tileBytes + runInstanceStateBytes[0] + accumulatedStateBytes[0] - 1` (read the figures from a first validation at a generous ceiling), `validate()` throws `InvalidArgumentError` whose message contains the probe's name and "accumulated state"; at exactly that sum it passes.
  - `AccumulatedStateOver.DefaultIsZero`: `Operation`'s default returns 0; `OperationCatalog::instance().accumulatedStateBytesOver("pixel.threshold_otsu", 1 << 20, 1) == 0`.

- [ ] **Step 2: Run them to verify they fail to compile**

Run: `./build.sh`
Expected: errors naming `accumulatedStateBytesOver` and `runInstanceStateBytes`.

- [ ] **Step 3: Implement the declarations and the plan's two figures.** In `buildRunPlan`, compute both vectors in the loop at lines 515-530 (iterate `grid.tileCount()` tiles for the sum; `grid.tileRectAtLevel(i)`), replace the state check with the one in Interfaces, and name the operation with the largest run-instance figure. In `TileExecutor::run` (lines 662-690) take `plan.runInstanceStateBytes` for `stateSum`, keep `plan.accumulatedStateBytes` for `largestState` and the caps, reserve `stateSum + largestPass`.

- [ ] **Step 4: Run the new tests and the pipeline suite**

Run: `./build.sh && ./run-tests.sh -R 'AccumulatedStateOver|Pipeline|Executor|GlobalContext|Otsu'`
Expected: all pass (the existing figures are unchanged for every built-in: the default `Over` is 0).

- [ ] **Step 5: Commit**

```bash
git add include/slideio/processor/pipeline/operation.hpp src/pipeline/operation.cpp include/slideio/processor/pipeline/operation_catalog.hpp src/pipeline/operation_catalog.cpp src/algorithm/detail/builtin_factory.hpp src/algorithm/detail/builtin_factory.cpp src/pipeline/detail/run_plan.hpp src/pipeline/detail/run_plan.cpp src/pipeline/executor.cpp tests/pipeline/test_accumulated_state_over.cpp tests/pipeline/CMakeLists.txt
git commit -m "feat(pipeline): accumulatedStateBytesOver declares global-context state that grows with the level"
```

---

### Task 2: `resolveForRun` and `Pipeline::resolvedParameters`

**Files:**
- Modify: `include/slideio/processor/pipeline/operation.hpp` (a `RunResolution` struct before `Operation`, the hook after `finalizeAccumulation`), `src/pipeline/operation.cpp`
- Modify: `src/pipeline/detail/run_plan.cpp` (call the hook after the grid and `tileBytes` are known, at line ~512, before the state accounting of Task 1)
- Modify: `src/pipeline/executor.cpp:462-473` and `:685-700` (instances from the plan operation's bag)
- Modify: `include/slideio/processor/pipeline/pipeline.hpp` (after `analysisLevel()`), `src/pipeline/pipeline.cpp`
- Test: `tests/pipeline/test_resolve_for_run.cpp` (add to `tests/pipeline/CMakeLists.txt`)

**Interfaces:**
- Produces:
```cpp
/// What validate() has resolved when it gives an operation its one chance to
/// resolve a parameter of its own (seedScalePx of segment.multiresolution).
struct SLIDEIO_PROCESSOR_ENGINE_EXPORTS RunResolution {
    int32_t level;             ///< The analysis level.
    int64_t levelPixels;       ///< The run's region at that level, in pixels.
    int64_t tileWidth;         ///< The grid's largest tile, in level pixels.
    int64_t tileHeight;
    int64_t stateBudgetBytes;  ///< ceilingBytes() less one tile's bytes: what accumulated state may take.
};
virtual void Operation::resolveForRun(const RunResolution& resolution);  // default: nothing
```
  Documented contract: called once per `validate()` on the plan's instance, after the level and grid are laid out and before any declaration used by the budget checks is read; it is the only call that may change what `parameters()`, `halo()` and the state declarations return, and a value it resolves must be written into the bag so that `create(name(), parameters())` yields an operation that resolves nothing further. Throws `InvalidArgumentError` to refuse the run.
- Produces: `const OperationParameters& Pipeline::resolvedParameters(int32_t index) const;` the plan operation's `parameters()` after `validate()`; `InvalidArgumentError` when not validated or `index` is out of `[0, spec().operationCount())`.
- Executor: the run's fresh global-context instance and every tile instance are created with `catalog.create(plan.operations[g]->name(), plan.operations[g]->parameters())`.

- [ ] **Step 1: Write the failing tests** in `tests/pipeline/test_resolve_for_run.cpp` with a probe global-context operation whose `resolveForRun` sets bag key `resolvedPixels` to `resolution.levelPixels` (unless the key is already present, in which case it records nothing), whose constructor-from-bag reads that key, and whose `accumulate` appends the instance's `resolvedPixels` value to a static vector guarded by a mutex:
  - `ResolveForRun.ValidateResolvesAndExposesTheBag`: 100 × 60 scene, tile 32: after `validate()`, `pipeline.resolvedParameters(0)` has `resolvedPixels == 6000`; `pipeline.spec().operationParameters(0)` does not have the key.
  - `ResolveForRun.TileInstancesAreCreatedFromTheResolvedBag`: after `runInto`, every recorded value is 6000 and there are 8 of them (one per tile).
  - `ResolveForRun.ResolutionSeesTheGridAndTheBudget`: the probe records the `RunResolution` it got: `level == 0`, `tileWidth == 32`, `tileHeight == 32`, `stateBudgetBytes == ceiling - plan.tileBytes`.
  - `ResolveForRun.RefusalFailsValidate`: a probe that throws `InvalidArgumentError("probe: refused")` makes `validate()` throw with that cause; `analysisLevel()` then throws (no plan).
  - `ResolveForRun.ResolvedParametersNeedsAPlan`: before `validate()` and for index 1 on a one-operation spec, `InvalidArgumentError`.

- [ ] **Step 2: Run to verify they fail to compile**

Run: `./build.sh`
Expected: errors naming `RunResolution`, `resolveForRun`, `resolvedParameters`.

- [ ] **Step 3: Implement.** In `buildRunPlan`, after `tileBytes` is computed, build the `RunResolution` (the largest tile: iterate the grid's rects) and call `resolveForRun` on every operation in chain order; re-read `chainHalo`-independent declarations only (the halo is read before the grid, so document on the hook that `halo()` may not change in a way that affects the grid; `segment.multiresolution`'s halo depends only on the spacing, never on the seed scale). Then the state accounting of Task 1. In the executor, replace the two `catalog.create(name, state.spec.operationParameters(k))` calls as the Interfaces say.

- [ ] **Step 4: Run the tests and the pipeline suite**

Run: `./build.sh && ./run-tests.sh -R 'ResolveForRun|AccumulatedStateOver|Pipeline|Executor|GlobalContext|Otsu|Workspace'`
Expected: all pass.

- [ ] **Step 5: Commit**

```bash
git add include/slideio/processor/pipeline/operation.hpp src/pipeline/operation.cpp src/pipeline/detail/run_plan.cpp src/pipeline/executor.cpp include/slideio/processor/pipeline/pipeline.hpp src/pipeline/pipeline.cpp tests/pipeline/test_resolve_for_run.cpp tests/pipeline/CMakeLists.txt
git commit -m "feat(pipeline): resolveForRun lets validate() resolve an operation parameter; Pipeline::resolvedParameters"
```

---

### Task 3: Share the flood

**Files:**
- Create: `src/algorithm/detail/flood.hpp` (the `Flood` class of `src/algorithm/segment/watershed.cpp:166-336` and the `kUnreached`/`kQueued` constants, moved verbatim into `namespace slideio::processor::detail`, header-only)
- Modify: `src/algorithm/segment/watershed.cpp` (include the header, delete the moved code)

- [ ] **Step 1: Move the code.** Keep `Flood`'s interface: `Flood(const std::vector<double>& values, std::vector<int32_t>& seeds, int64_t width, int64_t height)`, `precedes`, `isForeground`, `detectMaxima(int64_t, const std::optional<double>&)`, `run(std::optional<int64_t> bound = std::nullopt)`. Foreground stays "value is neither 0 nor NaN".

- [ ] **Step 2: Run the watershed tests**

Run: `./build.sh && ./run-tests.sh -R 'Watershed|NucleiChain|WorkingSetSegment'`
Expected: all pass, unchanged.

- [ ] **Step 3: Commit**

```bash
git add src/algorithm/detail/flood.hpp src/algorithm/segment/watershed.cpp
git commit -m "refactor(algorithm): the watershed flood moves to detail/flood.hpp for reuse"
```

---

### Task 4: `MultiresolutionParameters`, the factory and the declarations

**Files:**
- Modify: `include/slideio/processor/algorithm/segment/segment.hpp` (append `PartitionSource`, `MultiresolutionParameters`, `makeMultiresolutionSegmentation`, documented like `WatershedParameters`/`makeWatershed`, the bag table of Global Constraints in the class comment)
- Create: `src/algorithm/segment/multiresolution.cpp` (the parameters pimpl, `detail::MultiresolutionValues`, the `MultiresolutionOperation` class with its declarations and empty algorithm methods that throw `InternalError("segment.multiresolution: not implemented")`, `multiresolutionFromParameters`, `makeMultiresolutionFactory`)
- Modify: `src/algorithm/detail/builtin_operations.hpp`, `src/algorithm/registry.cpp` (register in `registerSegmentationOperations`), `src/algorithm/CMakeLists.txt`, `include/slideio/processor/algorithm/registry.hpp` (the doc list of segmentation operations)
- Test: `tests/algorithm/test_multiresolution.cpp` (add to `tests/algorithm/CMakeLists.txt`); `tests/algorithm/test_registry.cpp` if it enumerates names

**Interfaces:**
- Produces (public):
```cpp
enum class PartitionSource : int32_t { InternalWatershed, AuxiliaryRaster };
class MultiresolutionParameters {  // pimpl, full copy/move set, moved-from refused as WatershedParameters
public:
    MultiresolutionParameters& scale(double);
    MultiresolutionParameters& colourWeight(double);
    MultiresolutionParameters& compactnessWeight(double);
    MultiresolutionParameters& bandWeights(const double* weights, int32_t count); // count 0 clears
    MultiresolutionParameters& partitionSource(PartitionSource);
    MultiresolutionParameters& auxiliaryName(const char*);
    MultiresolutionParameters& seedScalePx(int32_t);
    MultiresolutionParameters& maximumMarkerSpacingPx(int32_t);
    MultiresolutionParameters& minimumRegionSizePx(int64_t);
    MultiresolutionParameters& measurements(const MeasurementSelection&);
    MultiresolutionParameters& targetLayer(const char*);
};
OperationPtr makeMultiresolutionSegmentation(const MultiresolutionParameters&);
```
- Produces (internal, for Tasks 6-8): `detail::MultiresolutionValues` holding one member per key (`std::vector<double> bandWeights`, `PartitionSource partition`, `int32_t seedScalePx`, `int32_t maximumMarkerSpacingPx`, `int64_t minimumRegionSizePx`, …) and `detail::MultiresolutionParametersAccess::values()`.
- Declarations: `name()` `"segment.multiresolution"`; `arity()` Joint; `requiresUniformTypes()` true; `supportedTypes()` the four types; `halo()` per Global Constraints; `outputType` Int32; `outputPlaneCount(n)`: throws `InvalidArgumentError("segment.multiresolution: takes one to four planes")` outside 1..4 and `"... parameter 'bandWeights' must have one weight per input plane"` when weights are given and `count != n`; returns 1; `producesObjects()` true; `objectsAreEightConnected()` false; `needsGlobalContext()` true; `finishObject` through a `detail::MeasurementPlan(measurements, minimumRegionSizePx as the area floor? NO: 0, 0, true)` (the minimum region size is a seed-scale check, not an area filter); `workingSetBytesPerLevelPixel()` 320 and `workingSetBytesPerTile()` 16384 as placeholders Task 9 tunes.
- Factory rejections (messages `"segment.multiresolution: parameter '<key>' <problem>"`): `scale` not finite or ≤ 0; `colourWeight`/`compactnessWeight` outside 0..1; a band weight not finite or negative, or weights summing to 0; `partitionSource` not an enumerator; `auxiliaryName` empty with `AuxiliaryRaster`; `seedScalePx` negative, or 0 with `AuxiliaryRaster` ("must be given with AuxiliaryRaster: nothing derives it before the partition is read"), or above `maximumMarkerSpacingPx`; `maximumMarkerSpacingPx` outside 1..536870911; `minimumRegionSizePx` negative; `minimumRegionSizePx` > 0 and below an explicit `seedScalePx` (message names both values: `"minimumRegionSizePx 5 is below seedScalePx 10: the seed scale bounds the finest region"`).

- [ ] **Step 1: Write the failing tests** in `tests/algorithm/test_multiresolution.cpp`:
  - `Multiresolution.DefaultsAndDeclarations`: `makeMultiresolutionSegmentation(MultiresolutionParameters())`: name, Joint, uniform types, `supportedTypes()` contains exactly Byte, Int8, UInt16, Int16, `halo() == Halo::uniform(130)`, `outputType(DataType::Byte) == DataType::Int32`, `outputPlaneCount(3) == 1`, `producesObjects()`, `needsGlobalContext()`, `!objectsAreEightConnected()`; with `AuxiliaryRaster` and `auxiliaryName("anchors")`, `halo() == Halo::uniform(1)`.
  - `Multiresolution.TypedAndNamedBagsAreEqual`: a fully set typed bag (every setter, band weights {0.5, 0.25, 0.25}) equals `OperationCatalog::instance().create(kName, typedOp->parameters())->parameters()` by `toJson` text (see `jsonOf` in `test_watershed.cpp`), and the default bag records every key but `targetLayer` and `bandWeights`.
  - `Multiresolution.Rejections`: one `EXPECT_THROW(..., InvalidArgumentError)` per factory rejection listed in Interfaces, and `EXPECT_THROW` for `outputPlaneCount(0)`, `(5)`, and `(2)` with three band weights; the seed-scale/minimum-region message contains both numbers.
  - `Multiresolution.NamedBagRejectsUnknownKeyAndWrongType`: `create(kName, bag)` with key `scal` and with `seedScalePx` as a string throw `InvalidArgumentError` naming the key.
  - `Multiresolution.Registered`: `OperationCatalog::instance().find("segment.multiresolution")` is not null and `correctnessReference()` is non-empty.

- [ ] **Step 2: Run to verify they fail**

Run: `./build.sh && ./run-tests.sh -R 'Multiresolution'`
Expected: compile errors (no `MultiresolutionParameters`).

- [ ] **Step 3: Implement the header, the parameters, the factory and the registration.** Model the file on `watershed.cpp` (pimpl, `BagReader`, `BuiltinFactory` with a correctness reference "Baatz M, Schäpe A. Multiresolution segmentation: an optimization approach for high quality multi-scale image segmentation. Angewandte Geographische Informationsverarbeitung XII, 2000:12–23; the published fusion factor applied to a supplied partition on a synthetic mosaic of known regions, region count and per-region area exact" and a complexity note "two streaming passes at the analysis level, O(n log n) per halo'd tile for the flood; growth O(E log E) per iteration over the seed graph's E edges, the node count falling geometrically"). `bandWeights` goes through `OperationParameters::setDoubleArray`/`BagReader::getDoubleArray`.

- [ ] **Step 4: Run the tests and the registry tests**

Run: `./build.sh && ./run-tests.sh -R 'Multiresolution|Registry|Catalog'`
Expected: pass; fix `test_registry.cpp` if it counts or lists the segmentation operations.

- [ ] **Step 5: Commit**

```bash
git add include/slideio/processor/algorithm/segment/segment.hpp include/slideio/processor/algorithm/registry.hpp src/algorithm/segment/multiresolution.cpp src/algorithm/detail/builtin_operations.hpp src/algorithm/registry.cpp src/algorithm/CMakeLists.txt tests/algorithm/test_multiresolution.cpp tests/algorithm/CMakeLists.txt tests/algorithm/test_registry.cpp
git commit -m "feat(algorithm): segment.multiresolution parameters, factory and declarations"
```

---

### Task 5: The region graph and its growth

**Files:**
- Create: `src/algorithm/segment/detail/region_graph.hpp`, `src/algorithm/segment/detail/region_graph.cpp` (add to `src/algorithm/CMakeLists.txt`)
- Test: `tests/algorithm/test_region_graph.cpp` (add to `tests/algorithm/CMakeLists.txt`)

**Interfaces:**
- Produces, in `namespace slideio::processor::detail`:
```cpp
constexpr int32_t kMaxBands = 4;
struct RegionNode {            // exact aggregates of one seed or merged region
    int64_t key;               // seed key; after growth, the region's smallest seed key
    int64_t pixels = 0;        // n
    int64_t sum[kMaxBands] = {};        // Σ_c
    int64_t sumOfSquares[kMaxBands] = {}; // Σ²_c
    int64_t perimeter = 0;     // pixel edges facing another seed or the level's edge
    int64_t minX, minY, maxX, maxY;      // bbox in level pixels, inclusive; minX > maxX means empty
};
struct GrowthWeights { double scale; double colourWeight; double compactnessWeight; double bandWeights[kMaxBands]; int32_t bands; };
/// The fusion factor of merging a and b that share `shared` pixel edges (feasibility note §2):
/// h_color = Σ_c w_c (n3 σ3c − n1 σ1c − n2 σ2c), σ = sqrt(max(0, Σ²/n − (Σ/n)²)); h_cmpct and h_smooth
/// with l3 = l1 + l2 − 2·shared and b the bbox perimeter 2(w + h); f = w_colour·h_color +
/// (1 − w_colour)(w_cmpct·h_cmpct + (1 − w_cmpct)·h_smooth). Band weights are normalised to sum 1.
double fusionFactor(const RegionNode& a, const RegionNode& b, int64_t shared, const GrowthWeights& w);

class RegionGraph {
public:
    /// Adds pixels to the node of `key`, creating it (empty) first.
    RegionNode& node(int64_t key);
    /// Adds `shared` to the edge between a and b (a != b; unordered).
    void addShared(int64_t a, int64_t b, int64_t shared);
    void combine(const RegionGraph& other);       // nodes add, edges add, bboxes unite
    int64_t nodeCount() const; int64_t edgeCount() const;
    /// Drops nodes with no pixels and their edges.
    void dropEmptyNodes();
    struct Growth { int64_t merges = 0; int64_t regions = 0; };
    /// Local mutual best fitting to a fixed point: in each iteration every node's best partner is its
    /// neighbour of least fusion factor (ties: the smaller key); the pairs whose members are each
    /// other's best and whose factor is below scale² merge, the merged node keeping the smaller key;
    /// edges are rebuilt on the roots, parallel edges summed. Order-independent by construction.
    Growth grow(const GrowthWeights& w);
    /// After grow(): every original key with its region's key, sorted by original key.
    std::vector<std::pair<int64_t, int64_t>> mapping() const;
    const RegionNode& region(int64_t regionKey) const;
    int64_t bytesHeld() const;   // what the containers hold, for the state test of Task 9
};
```
  Storage: nodes in a `std::vector<RegionNode>` with an `std::unordered_map<int64_t, int32_t>` index; edges in an `std::unordered_map<uint64_t /*packed (indexA, indexB), A < B*/, int64_t>` while accumulating and combining, converted to a sorted `std::vector<Edge{int32 a, b; int64 shared}>` for growth; a union-find over node indices.

- [ ] **Step 1: Write the failing tests** in `tests/algorithm/test_region_graph.cpp`:
  - `RegionGraph.FusionFactorByHand`: two 10 × 10 constant single-band nodes (sum 100·50, Σ² 100·2500) sharing 10 edges, weights scale 20, colour 0.9, compactness 0.5, one band weight 1: `h_color == 0`, `h_cmpct == 200·60/√200 − 2·(100·40/10)` (48.528…), `h_smooth == 0`, so `fusionFactor == 0.1 · 0.5 · h_cmpct` within 1e-9; the same two nodes with values 200 and 30: `fusionFactor > 400` (`n3σ3` = 200 · 85).
  - `RegionGraph.CombineAddsAndUnites`: two graphs with an overlapping node key and a shared edge: pixels, sums, perimeter add; bbox unites; the edge's shared length adds; `nodeCount`/`edgeCount` right.
  - `RegionGraph.GrowMergesMutualBestPairsOnly`: a path A–B–C with f(A,B) = f(B,C) < scale² and f(B,C) smallest for B: after one `grow()` B merges with C (its best), A stays (its best B prefers C), then A merges with the BC region in the next iteration if below scale²; assert `merges == 2`, `regions == 1`, and the mapping sends A, B, C to A's key (the smallest).
  - `RegionGraph.GrowIsOrderIndependent`: build the same 6-node graph inserting nodes and edges in three different orders: identical `mapping()`.
  - `RegionGraph.GrowStopsAtScale`: two nodes whose factor is ≥ scale² do not merge: `merges == 0`, `regions == 2`.
  - `RegionGraph.BruteForceReference`: a random 5 × 5 lattice of single-band nodes (values from a fixed seed), 4-adjacent edges of shared length 10: the test's own naive implementation of mutual best fitting (recompute every factor from scratch each iteration, merge mutual pairs below scale², repeat) gives the same partition for scales 5, 20 and 1000.

- [ ] **Step 2: Run to verify they fail to compile**

Run: `./build.sh`

- [ ] **Step 3: Implement `region_graph.hpp/.cpp`** as the Interfaces describe. Merged attributes: `perimeter = l1 + l2 − 2·shared`.

- [ ] **Step 4: Run the tests**

Run: `./build.sh && ./run-tests.sh -R 'RegionGraph'`
Expected: pass.

- [ ] **Step 5: Commit**

```bash
git add src/algorithm/segment/detail/region_graph.hpp src/algorithm/segment/detail/region_graph.cpp src/algorithm/CMakeLists.txt tests/algorithm/test_region_graph.cpp tests/algorithm/CMakeLists.txt
git commit -m "feat(algorithm): region adjacency graph with exact aggregates and mutual-best-fitting growth"
```

---

### Task 6: The operation with the internal lattice seeder

**Files:**
- Modify: `src/algorithm/segment/multiresolution.cpp` (replace the `InternalError` stubs)
- Test: `tests/algorithm/test_multiresolution.cpp`

**Interfaces:**
- Consumes: `detail::Flood` (Task 3), `detail::RegionGraph`, `fusionFactor` (Task 5), `detail::labelRegions`, `traceRegions`, `emitRegions`, `measuredPlanes` (existing).
- Produces, inside the operation (private, but the names the tests of Tasks 7-9 rely on through behaviour):
  - `struct Seeding { std::vector<int32_t> seedOfPixel; std::vector<int64_t> keyOfSeed; }` over the halo'd rect: for each pixel the index of its seed or -1, and each seed's key. `seedTile(const OperationContext&) const` builds it:
    - **Gradient surface** over the halo'd rect: for each pixel whose four side neighbours lie in the halo'd rect, `g = Σ_c (|v(x+1) − v(x−1)| + |v(y+1) − v(y−1)|)` in `int64_t` over the input planes (samples beyond the level read 0, as the input shows); `d` = the Chebyshev distance from the pixel's level coordinates to the nearest lattice point (`min(x mod s, s − x mod s)` per axis, max of the two); the surface value is `−g − 1 − d / (s + 1)` (a double, always < 0: foreground for `Flood`), and `NaN` (background) for the outer ring of the halo'd rect and for pixels outside `levelRectAtLevel()`.
    - **Markers**: every pixel inside the level whose level x and y are both multiples of `s` seeds itself (`seeds[i] = i`).
    - `Flood::run()` unbounded; then the **reach check** over the tile rect's pixels inside the level: a pixel with no seed, or whose seed's pixel is further than `maximumMarkerSpacingPx` (Chebyshev) from it, throws `InvalidArgumentError("segment.multiresolution: the pixel at level pixel (x, y) is flooded from a seed further than maximumMarkerSpacingPx away; set maximumMarkerSpacingPx to at least twice seedScalePx, or seedScalePx lower")` naming the first such pixel in row order.
  - `accumulate(ctx)`: seed; for every pixel of `tileRectAtLevel()` inside the level with a seed: `node(key).pixels++`, sums and squares per plane from `input()` (not `sourceInput()`), bbox; `perimeter += 1` for each of its four sides whose neighbour lies outside the level or has a different seed; for the right and the lower neighbour inside the level with a different seed, `addShared(key, neighbourKey, 1)`. Halo-only seeds appear only as edge endpoints (empty nodes).
  - `combine(other)`: `graph_.combine(other.graph_)`.
  - `finalizeAccumulation()`: `dropEmptyNodes()`; if the partition source is `InternalWatershed` and `edgeCount() > 0` and `grow()` reports `merges == 0`: `InvalidArgumentError("segment.multiresolution: no seeds merged: scale is finer than seedScalePx can express; raise scale or lower seedScalePx")`; keep `mapping()` in `mapping_` (sorted vector) and free the graph.
  - `apply(ctx)`: seed again; map each tile pixel's seed key to its region key by binary search in `mapping_` (a key absent from the mapping, a seed that owned no pixel of the region, is background); `labelRegions` over the tile rect (4-connected, `joins` = equal region key, `maximumLabels` = tile pixels); `traceRegions(..., false)`; `emitRegions(context, labels, stride, traced, measuredPlanes(context, 0, kName), 0, keys)` with each traced region's key = the region key of its first pixel.
  - `accumulatedStateBytes(planes)` = 4096; `accumulatedStateBytesOver(pixels, planes)` = `seedsIn(pixels) * kBytesPerSeed` with `seedsIn(A) = (q / s + 2)²`, `q = ⌈√A⌉`, `s = max(1, seedScalePx)`, `kBytesPerSeed = 384` (Task 9 tunes; `AuxiliaryRaster` declares twice that, its density check allowing up to 2× the lattice count).

- [ ] **Step 1: Write the failing tests** in `tests/algorithm/test_multiresolution.cpp`. Shared helpers: `mosaicScene(width, height, types)`: four constant blocks, the quadrants split at x = width/2 and y = height/2, colours (200,30,30), (30,200,30), (30,30,200), (180,180,40) across three planes (one plane: 200, 30, 120, 180); `parametersFor(seedScale, scale)`: `seedScalePx(seedScale).maximumMarkerSpacingPx(32).scale(scale)`; objects through `ts::runEagerObjects(scene, spec, tileSize, workers)`; `area` of an object from its `area` measurement.
  - `Multiresolution.MosaicGivesOneRegionPerBlock`: 240 × 200 Byte mosaic, seed scale 10, scale 100, tile 64, 4 workers: exactly 4 objects, areas {12000, 12000, 12000, 12000} (level 0 pixels), `intensity.0.mean` of each within 1e-9 of its block's red value; the output raster (`ts::runEagerAll`) is 0 nowhere inside the level.
  - `Multiresolution.TilingInvariantAtThreeSizes`: a 237 × 203 mosaic (blocks split at 118 and 101), seed scale 10: objects at tiles 64, 100 and 257 identical (`ts::expectSameObjects`) and 4 in number.
  - `Multiresolution.WorkerCountDoesNotChangeTheResult`: tile 64 at workers 1, 4 and 8 identical.
  - `Multiresolution.ScaleIsMonotone`: a 200 × 200 single-plane image of value `(x / 20 + y / 20) * 10` (a staircase of 100 steps), seed scale 10: region counts at scales 2, 8, 30, 120 and 1000 are non-increasing, the first above the last.
  - `Multiresolution.NoMergeIsRejected`: the staircase with scale 1e-6: `runEagerObjects` throws `InvalidArgumentError` whose message contains "no seeds merged" and names `scale` and `seedScalePx`.
  - `Multiresolution.ReachExceededThrows`: a 128 × 128 single-plane `Byte` image of value 128 everywhere except on the square rings at Chebyshev distance exactly 3 around the four lattice points (32,32), (64,32), (32,64) and (64,64), where the value is 0 at even `x + y` and 255 at odd. Every flat pixel (value above −2 on the surface) floods before any ring pixel (gradient ≥ 127), so the four walled seeds stay confined until the flat area is claimed, and pixel (48, 48) is claimed by a front from an unwalled lattice point, the nearest of which, (0,0) or (96,96) and the like, is 48 away. With seed scale 32 and `maximumMarkerSpacingPx` 32, `runEagerObjects` at tile 64 throws `InvalidArgumentError` whose message starts with `"segment.multiresolution: the pixel at level pixel ("` and contains `maximumMarkerSpacingPx`; with spacing 64 the same image runs and gives at least one object.
  - `Multiresolution.RestrictedRunDropsSeedsOutsideTheRegion`: the 240 × 200 mosaic with `spec.restrictToPolygon` (see `tests/pipeline` for the setter's name) over the rectangle (20, 20)–(140, 120): the run completes; every object's bounding box lies within the rectangle widened by one seed scale; the objects cover both blocks the rectangle meets.
  - `Multiresolution.SingleSeedLevelIsOneRegion`: an 8 × 6 constant image with seed scale 10, spacing 10: one object of area 48, no exception.
  - `Multiresolution.SignedTypesGiveTheBytePartition`: the mosaic as `Int16` with every value minus 100 (so some are negative) and as `Int8` with values divided by 2 minus 60: 4 objects with the same areas and rings as the `Byte` run.
  - `Multiresolution.ZeroBandWeightIgnoresTheBand`: two blocks equal in planes 0 and 1 and different in plane 2, band weights {1, 1, 0}: one region; with {1, 1, 1}: two.
  - `Multiresolution.FloatInputIsRefusedByValidation`: a `Float32` scene: `Pipeline::validate` throws `UnsupportedDataTypeError` (UR-IMG-11's error) naming the operation.

- [ ] **Step 2: Run to verify they fail**

Run: `./build.sh && ./run-tests.sh -R 'Multiresolution'`
Expected: the new tests fail with the `InternalError` stubs.

- [ ] **Step 3: Implement the algorithm methods** as the Interfaces describe. Keep `seedTile` one function used by both passes so the two seedings are the same code.

- [ ] **Step 4: Run the tests**

Run: `./build.sh && ./run-tests.sh -R 'Multiresolution|RegionGraph'`
Expected: pass.

- [ ] **Step 5: Commit**

```bash
git add src/algorithm/segment/multiresolution.cpp tests/algorithm/test_multiresolution.cpp
git commit -m "feat(algorithm): segment.multiresolution accumulates, grows and emits regions from lattice seeds"
```

---

### Task 7: The `AuxiliaryRaster` partition and the published-definition reference

**Files:**
- Modify: `src/algorithm/segment/multiresolution.cpp`
- Test: `tests/algorithm/test_multiresolution.cpp`

**Interfaces:**
- `seedTile` with `AuxiliaryRaster`: `context.auxiliary(auxiliaryName)` must be one `Int64` plane over the halo rect (else `InvalidArgumentError` "parameter 'auxiliaryName' names no bound raster" / "... is not one Int64 plane", as `segment.watershed`); a pixel's seed key is its value, `-1` is background; `keyOfSeed` lists the distinct keys met in row order. No flood, no reach check.
- **Density check** in `accumulate`: when the distinct seeds in the halo'd rect exceed `2 * seedsIn(haloWidth * haloHeight)`, `InvalidArgumentError("segment.multiresolution: the partition is finer than seedScalePx declares: <realised> seeds where at most <declared> were declared in one tile")`.

- [ ] **Step 1: Write the failing tests:**
  - `Multiresolution.SuppliedPartitionMatchesThePublishedDefinition` (UR-ALG-6): a 120 × 80 three-plane image with four blocks (as the mosaic) plus a 20 × 20 patch of (120, 120, 120) inside block 0; the partition is the 10-pixel lattice cells, supplied through a `ts::AnchorSource` whose value at (x, y) is `(y / 10) * 1000 + x / 10`; the test's **reference**: compute every cell's exact aggregates from the image by brute force, build the adjacency with shared lengths, run the naive mutual-best-fitting of `RegionGraph.BruteForceReference` using `detail::fusionFactor` from `region_graph.hpp` (the operation and the reference share only the factor formula, which `RegionGraph.FusionFactorByHand` pins) at scales 30 and 300, and compare: the operation's objects (`ts::runWithAnchors` at tile 64) have the same count, and the multiset of areas equals the reference's multiset of region pixel counts, exactly.
  - `Multiresolution.SuppliedPartitionWithNoMergeIsLegal`: cells of four different colours in a 2 × 2 arrangement supplied as the partition, scale 1: 4 objects, no rejection (the zero-merge check is `InternalWatershed` only).
  - `Multiresolution.FinerPartitionThanDeclaredIsRejected`: the per-pixel partition (value `y * 4096 + x`) with `seedScalePx(10)`: `runWithAnchors` throws `InvalidArgumentError` containing "finer than seedScalePx" and two numbers.
  - `Multiresolution.MissingAuxiliaryThrows`: `AuxiliaryRaster` with no raster bound: `InvalidArgumentError` naming `auxiliaryName`.
  - `Multiresolution.SuppliedPartitionTilingInvariant`: the reference image's objects at tiles 64, 100 and 257 identical.

- [ ] **Step 2: Run to verify they fail**

Run: `./build.sh && ./run-tests.sh -R 'Multiresolution.Supplied|Multiresolution.Finer|Multiresolution.MissingAux'`

- [ ] **Step 3: Implement** the auxiliary branch of `seedTile` and the density check.

- [ ] **Step 4: Run the tests**

Run: `./build.sh && ./run-tests.sh -R 'Multiresolution'`
Expected: pass.

- [ ] **Step 5: Commit**

```bash
git add src/algorithm/segment/multiresolution.cpp tests/algorithm/test_multiresolution.cpp
git commit -m "feat(algorithm): segment.multiresolution seeds from a bound anchor raster; published-definition reference test"
```

---

### Task 8: The automatic seed scale

**Files:**
- Modify: `src/algorithm/segment/multiresolution.cpp` (`resolveForRun`)
- Test: `tests/algorithm/test_multiresolution.cpp`

**Interfaces:**
- `resolveForRun(const RunResolution& r)` on `InternalWatershed`:
  - `duplicated = r.levelPixels × ((tileWidth + 2h)(tileHeight + 2h)) / (tileWidth × tileHeight)` with `h` the halo width, in integer arithmetic rounding up: the level pixels counted once per halo'd tile that sees them (design §5's `D(s)` made exact for this grid).
  - With `seedScalePx == 0`: the smallest `s` in `[1, maximumMarkerSpacingPx]` with `accumulatedStateBytesOver(duplicated at s) ≤ r.stateBudgetBytes` by bisection (the figure is monotone decreasing in `s`); none: `InvalidArgumentError("segment.multiresolution: no seedScalePx up to maximumMarkerSpacingPx fits the accumulated-state budget of <bytes> bytes; raise the memory ceiling or maximumMarkerSpacingPx")`. The resolved `s` is stored in the member and written to the bag as `seedScalePx`, so `parameters()` now holds it and `create(name(), parameters())` resolves nothing.
  - With an explicit `seedScalePx`: never changed; `accumulatedStateBytesOver(duplicated) > r.stateBudgetBytes` throws `InvalidArgumentError("segment.multiresolution: seedScalePx <s> needs <bytes> bytes of accumulated state, above the budget of <budget> bytes left by the memory ceiling")`.
  - Then, in both cases: `minimumRegionSizePx > 0 && minimumRegionSizePx < s` throws the two-value message of Task 4.
  - `AuxiliaryRaster`: only the budget check for the explicit scale.
- The default (prototype, unresolved) declarations use `s = 1`.

- [ ] **Step 1: Write the failing tests:**
  - `Multiresolution.AutomaticSeedScaleIsResolvedAndExposed`: the 240 × 200 mosaic, default `seedScalePx` (0), spacing 32, a `makeMemoryBudget` of 64 MiB: `validate()` succeeds; `pipeline.resolvedParameters(0)` has an int `seedScalePx` in `[1, 32]`; `pipeline.spec().operationParameters(0)` still holds 0; the run gives 4 objects.
  - `Multiresolution.AutomaticSeedScaleFollowsTheCeiling`: the same scene at ceilings 8 MiB and 2 GiB: the resolved scale at 8 MiB is ≥ the one at 2 GiB, and `accumulatedStateBytesOver` of the resolved operation (created from the resolved bag) over the duplicated pixel count is ≤ the budget the test computes as `ceiling − plan.tileBytes`.
  - `Multiresolution.ResolvedBagRoundTrips`: `OperationCatalog::instance().create(kName, pipeline.resolvedParameters(0))` run as a second spec over the same scene gives objects identical to the first run (`expectSameObjects`).
  - `Multiresolution.NoFittingSeedScaleIsRefused`: a 4096 × 4096 scene (synthetic, cheap: validate only) with spacing 4 and a ceiling just above `plan.tileBytes` (read from a generous validation first): `validate()` throws `InvalidArgumentError` containing "no seedScalePx up to maximumMarkerSpacingPx".
  - `Multiresolution.ExplicitSeedScaleAboveTheBudgetIsRefused`: the same scene with `seedScalePx(1)`: `validate()` throws naming `seedScalePx 1` and two byte figures.
  - `Multiresolution.MinimumRegionBelowResolvedSeedScaleIsRefused`: automatic seed scale with `minimumRegionSizePx(1)` at a ceiling that resolves `s ≥ 2`: `validate()` throws the two-value message.

- [ ] **Step 2: Run to verify they fail**

Run: `./build.sh && ./run-tests.sh -R 'Multiresolution.Automatic|Multiresolution.Resolved|Multiresolution.NoFitting|Multiresolution.Explicit|Multiresolution.MinimumRegion'`

- [ ] **Step 3: Implement `resolveForRun`.**

- [ ] **Step 4: Run the tests**

Run: `./build.sh && ./run-tests.sh -R 'Multiresolution|ResolveForRun'`
Expected: pass.

- [ ] **Step 5: Commit**

```bash
git add src/algorithm/segment/multiresolution.cpp tests/algorithm/test_multiresolution.cpp
git commit -m "feat(algorithm): segment.multiresolution derives seedScalePx from the memory ceiling in validate()"
```

---

### Task 9: Working set and accumulated state measured

**Files:**
- Modify: `src/algorithm/segment/multiresolution.cpp` (the three constants)
- Test: `tests/algorithm/test_working_set_segment.cpp`

**Interfaces:**
- Consumes: `ts::measureWorkingSetPeakOn`, `ts::expectApplyBounded`, `ts::expectGlobalBounded`, `ts::declaredWorkingSet`, `testing_support::AllocationMeter` (see `tests/algorithm/support/allocation_meter.hpp`), `RegionGraph::bytesHeld()`.

- [ ] **Step 1: Write the failing tests:**
  - `WorkingSetSegment.MultiresolutionBoundedOnTheMosaic`: `expectGlobalBounded("segment.multiresolution", make, {Byte, Byte, Byte})` with `seedScalePx(8)`, spacing 8, for `accumulate()` and the finalised `apply()`; and on the four types.
  - `WorkingSetSegment.MultiresolutionBoundedOnAdversarialInputs`: `measureWorkingSetPeakOn` for `apply()` after a finalisation that merged nothing (every seed its own region: the most rings and fragments) on a checkerboard-of-cells image, seed scale 2, at both `kWorkingSetTileSizes`: the peak is within `declaredWorkingSet`.
  - `WorkingSetSegment.MultiresolutionStateBoundsTheGraph`: accumulate a tile of `kWorkingSetTileSizes[1]` square at seed scales 2, 8 and 32 and measure, with the meter around `accumulate()` and around a `combine()` of two such instances, the bytes retained after the call: within `accumulatedStateBytes(3) + accumulatedStateBytesOver(halo'd area, 3)`; and `RegionGraph::bytesHeld()` after combining 16 tile instances within `accumulatedStateBytesOver(16 × halo'd area)`.
  - `WorkingSetSegment.CatalogMirrorsMultiresolution`: the factory's `workingSetBytesPerLevelPixel`, `workingSetBytesPerTile`, `accumulatedStateBytes(3)` and `accumulatedStateBytesOver(1 << 20, 3)` equal the default instance's.

- [ ] **Step 2: Run and record the measured peaks**

Run: `./build.sh && ./run-tests.sh -R 'WorkingSetSegment.Multiresolution|WorkingSetSegment.CatalogMirrorsMulti'`
Expected: failures reporting the measured bytes.

- [ ] **Step 3: Set the constants** from the measurements, as `watershed.cpp:85-118` documents its figures: `kBytesPerPixel` (per halo'd pixel: the surface doubles 8, seeds 4, queue 4, then labelling and tracing as the watershed's 288 bound), `kBytesPerTile`, `kBytesPerSeed`, each with a comment stating the measured maximum and the bound chosen.

- [ ] **Step 4: Run the tests**

Run: `./build.sh && ./run-tests.sh -R 'WorkingSetSegment|Multiresolution'`
Expected: pass.

- [ ] **Step 5: Commit**

```bash
git add src/algorithm/segment/multiresolution.cpp tests/algorithm/test_working_set_segment.cpp
git commit -m "test(algorithm): segment.multiresolution working set and accumulated state measured and declared"
```

---

### Task 10: Documents

**Files:**
- Modify: `docs/requirements.md` (version 0.21, dated 2026-12-06; the "Changes in 0.21" paragraph; UR-SEG-9's "declared by the caller" clause amended to "declared by the caller, or derived from the memory ceiling and reported with the result"; the question-7 row of the §17 table: twenty-seven operations, UR-SEG-9 answered; the line "first Should with no entry in the v1 catalog" in the 0.11 changelog stays as written)
- Modify: `docs/superpowers/specs/sds/05-pipeline.md` (§5.1: `accumulatedStateBytesOver`, `RunResolution`, `resolveForRun`, the rule that a global-context accumulator must be exactly associative under `combine` or restrict `supportedTypes()`; §5.5: the run-instance/tile-instance state split and the resolve step in the validation order; §5.7: a global-context segmentation sends nearly every region through the merger; §5.4/`Pipeline`: `resolvedParameters`)
- Modify: `docs/superpowers/specs/sds/06-algorithm.md` (§6.7: `PartitionSource`, `MultiresolutionParameters`, `makeMultiresolutionSegmentation` in the interface block and a subsection "`segment.multiresolution`" specifying the seeding, the ownership rules, the growth, the two passes, the rejections and the raster output as built; §6.9: the row and the tolerance row; §6.10: twenty-seven, the table row `segment.multiresolution | 6.7 | Joint, uniform types, one to four planes, global context | 2 · maximumMarkerSpacingPx + 2; 1 with AuxiliaryRaster`, the mapping row `UR-SEG-9 | segment.multiresolution`, the "One row no longer holds" paragraph and the "Not in v1" subsection replaced by one paragraph recording that it shipped)
- Modify: `docs/superpowers/specs/sds/08-class-diagrams.md` (D.6.1: the two members on `Operation` and `OperationFactory`, `RunResolution`, `Pipeline::resolvedParameters`)
- Modify: `docs/superpowers/specs/sds/README.md` (the catalog count line)
- Modify: `docs/superpowers/specs/2026-10-12-multiresolution-segmentation-design.md` (status: implemented 2026-12-06; a closing section "Amendments, 2026-12-06" recording the three decisions of this plan's Spec paragraph and the settled thresholds: the zero-merge rejection is exact and `InternalWatershed` only; the density rejection is twice the lattice count per tile; band weights default to equal)
- Modify: `docs/superpowers/specs/2026-10-11-multiresolution-segmentation.md` (status: decided, see the design), `docs/superpowers/specs/2026-10-11-whole-level-operations.md` (§3.2's role taken by `accumulatedStateBytesOver`), `docs/superpowers/specs/2026-10-13-analysis-resolution.md` (§5: the resolved bag exists on `Pipeline`; persisting it is open)
- Modify: `docs/project.md` (link the design beside the feasibility note; status)
- Modify: `docs/traceability.md` (regenerate if a script exists under `scripts/`; otherwise add the UR-SEG-9, UR-ALG-6, UR-EXE-2 and UR-QA-3 rows for the new test files by hand in the file's format)

- [ ] **Step 1: Make the edits.** Copy figures and names from the code and tests of Tasks 1-9, not from the design where they differ.

- [ ] **Step 2: Check the cross-references**

Run: `grep -rn "twenty-six\|nothing in v1\|Not in v1: scale-controlled" docs/requirements.md docs/superpowers/specs/sds/`
Expected: no live occurrence outside changelog paragraphs that record history.

- [ ] **Step 3: Commit**

```bash
git add docs/requirements.md docs/superpowers/specs docs/project.md docs/traceability.md
git commit -m "docs: segment.multiresolution in requirements 0.21, SDS 05/06/08 and the design's amendments"
```

---

### Task 11: Whole-branch verification

- [ ] **Step 1: Run the full suite once**

Run: `./build.sh && ./run-tests.sh`
Expected: every test passes.

- [ ] **Step 2: Run the debug configuration's algorithm and pipeline tests** (the allocation meter and the state figures differ under debug checks)

Run: `./build.sh --debug && ./run-tests.sh -c debug -R 'Multiresolution|RegionGraph|WorkingSetSegment|ResolveForRun|AccumulatedStateOver'`
Expected: pass. (Check `./build.sh --help` for the debug flag's spelling.)

- [ ] **Step 3: Report** the branch's commit list and the measured working-set figures to the owner; stop for the merge decision.

---

## Follow-ups (not in this plan)

- Persist the resolved bag on the stage record (analysis-resolution spec §5) and record the resolved analysis level there too.
- A Python bindings example (`examples/region_segmentation.py`) and the submodule re-pin, once this branch is on `main`.
- Replace the `D(s)` duplication estimate and the 384-bytes-per-seed figure with the measured ones the Task 9 tests report, if they leave the budget loose by more than 2×.
