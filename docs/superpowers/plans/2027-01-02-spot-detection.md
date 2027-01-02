# Spot detection per nucleus (`measure.spots`) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A per-object measuring operation `measure.spots` that counts the blob-response local maxima of each input plane under each object of another layer, with the sum and mean of the plane at those pixels and the count ratios of named plane pairs, exactly the spots the 1.2 chain would emit.

**Architecture:** The LoG scale set of `pixel.blob_response` and the strict sliding detector of `segment.local_maxima` move into two shared detail helpers the three operations call. `measure.spots` follows `measure.texture`'s shape (owned-object walk, annotation sink, pass-through output) with a wider halo and an inner rect for ownership; per plane it computes the response over the tile grown by the object margin and the distance, rounds it as the chain stores it, marks the maxima on the inner rect, and tallies them per owned object by the anchor raster.

**Tech Stack:** C++17, CMake, gtest; MSVC locally, GCC/Clang `-Werror` in CI.

**Spec:** `docs/superpowers/specs/2027-01-02-spot-detection-design.md` (§5 binding; "Calls made" and "Calls made after the builder check" are decisions).

## Global Constraints

- Build `cmake --build build --config Release --parallel 8` from the repository root (Git Bash; minutes; foreground timeout up to 600000 ms). Tests `./run-tests.sh -R '<regex>'`; the full suite `./run-tests.sh` (about 10 minutes, 2520 tests before this plan). One build or test process at a time on this machine. If the watershed model tests' gtest discovery fails after a build, rebuild once.
- Commit by explicit paths on `feat/spot-detection` (from main 5f3455c); never `git add -A`; never stage the user's untracked `build.log`, `tmp/` or `docs/algorithms/tissue-detection.md`.
- GCC/Clang `-Werror` (`-Wall -Wextra -Wpedantic`): no unused variables or parameters, no sign-compare, no shadowing; `-ffp-contract=off` applies to the algorithm module.
- Behaviour of `pixel.blob_response` and `segment.local_maxima` byte for byte unchanged by the refactor; their existing tests (`./run-tests.sh -R 'BlobResponse|LocalMaxima|NucleiChain|WorkingSetPixel|WorkingSetSegment'`) are the guard. `measure.intensity` and `measure.texture` likewise (`-R 'MeasureIntensity|MeasureTexture'`).
- Exact values from the design: parameters and ranges of §5.1; refusal wording `measure.spots: parameter '<key>' <rule>` (construction) and `measure.spots: parameter 'ratios' names plane <p>, but the input has <n> planes` (first tile); figure names `spots.<p>.count`, `spots.<p>.peak.sum`, `spots.<p>.peak.mean`, `spots.ratio.<p>.<q>` after the prefix (`owned::namePrefix`); the halo `maximumObjectSizePx + 1 + minimumDistancePx + reach` with reach the largest scale's `horizontalRadius()`; the inner rect I = tile grown by `maximumObjectSizePx + 1`; R = I grown by `minimumDistancePx`; the response rounded to Float32 unless the input is Float64; no anchor is −1; `requiresUniformTypes()` true; `supportedTypes()` every type but Int64 and UInt64; the catalog count thirty-nine; requirements 0.41, UR-SEG-21 (Should).
- The test harness: `tests/algorithm/support/harness.hpp` (`ts::makeSyntheticScene`, `ts::AnchorSource`, `runEagerAll`, `runEagerObjects`, `applyDirect*`), `tests/algorithm/test_measure_texture.cpp`'s recording annotation sink and scene helpers as the model.

## Review Focus

- A spot on a pixel of an owned object that lies in the outer band of the halo (beyond I): never counted and the object is truncated (Task 3 `AnObjectLeavingTheInnerRectIsTruncated`).
- Two responses equal in Float32 but not in double: the chain's tie rule decides, so the rounding must precede the detector (Task 4's agreement test on a UInt8 scene exercises it).
- A plane index in `ratios` equal to the plane count: refused at the first tile with the exact message (Task 3).
- A dot straddling a tile seam at every tile size: the same object and count (Task 4 `InvariantAtThreeTileSizes`).
- An object with zero spots in one plane and a ratio naming it as denominator: the ratio left out, the reverse ratio 0 asserted (Task 3 `TwoPlanesAndRatios`).

---

### Task 1: Shared helpers by refactor

**Files:**
- Create: `src/algorithm/detail/blob_scales.hpp`, `src/algorithm/detail/blob_scales.cpp`
- Create: `src/algorithm/detail/strict_maxima.hpp`, `src/algorithm/detail/strict_maxima.cpp`
- Modify: `src/algorithm/pixel/blob_response.cpp`, `src/algorithm/segment/local_maxima.cpp`, `src/algorithm/CMakeLists.txt`
- Modify: `src/algorithm/measure/detail/owned_objects.hpp` (`visiblePixels`, `collectOwned`, `forEachOwned`, `markTruncated` take the rect the anchor view covers and the rect to walk separately)
- Modify: `src/algorithm/measure/measure_intensity.cpp`, `src/algorithm/measure/measure_texture.cpp` (pass the halo rect for both)

**Interfaces:**
- Produces, namespace `slideio::processor::detail`:
  - `struct BlobScale { double sigma; SeparableFilter alongX; SeparableFilter alongY; };`
  - `void checkBlobParameters(const char* operationName, double sigmaMin, double sigmaMax, int32_t scales, BlobPolarity polarity);` — the six refusals of `blob_response.cpp`'s `checkParameters`, messages prefixed with the operation name (`pixel.blob_response` passes its own, so its messages are unchanged).
  - `std::vector<BlobScale> makeBlobScales(double sigmaMin, double sigmaMax, int32_t count);` — `blob_response.cpp`'s `makeScales`, moved.
  - `int32_t blobReach(const std::vector<BlobScale>& scales);` — `scales.back().alongX.horizontalRadius()`.
  - `void blobResponse(const std::vector<BlobScale>& scales, BlobPolarity polarity, const BlockView& input, int32_t plane, const Rect64& haloRectAtLevel, const Rect64& outRectAtLevel, double* best, uint8_t* winner, std::vector<double>& alongX, std::vector<double>& alongY);` — the scale loop of `blob_response.cpp`'s `apply` (the "subtracted from 0" and the NaN-first rule verbatim); `winner` may be null; `best` and `winner` are `outRect.width * outRect.height` long; the two scratch vectors are resized inside.
  - `void markStrictMaxima(const std::vector<double>& values, int64_t width, int64_t height, int32_t distance, double floor, std::vector<int32_t>& rowFirst, std::vector<int32_t>& window, const std::function<void(int64_t x, int64_t y)>& onMaximum);` — `local_maxima.cpp`'s `mark()` from the `precedes` lambda on, over a values plane the caller filled (NaN where beyond the level); calls `onMaximum(x, y)` in halo-local coordinates for each pixel that comes first in its window and exceeds the floor; the scratch vectors are resized inside. Prefer a template on the callback if `std::function` costs measurably; either is acceptable.
  - `owned::visiblePixels(context, viewRect, walkRect)`, `collectOwned(context, anchors, viewRect, walkRect, owned)`, `forEachOwned(anchors, viewRect, walkRect, owned, visit)`, `markTruncated(visible, viewRect, walkRect, anchors, owned)`: `viewRect` is what the anchor `BlockView` covers (rows indexed relative to it), `walkRect` the pixels to walk and to judge truncation against (its sides inside the level); coordinates handed to `visit` and kept in `OwnedBase::box` stay view-local. The two existing callers pass the halo rect for both, so their behaviour is unchanged.

- [ ] **Step 1: Run the guard suites before touching anything**

Run: `./run-tests.sh -R 'BlobResponse|LocalMaxima|NucleiChain|MeasureIntensity|MeasureTexture|WorkingSet'`
Expected: all pass; note the count.

- [ ] **Step 2: Move the scale set and the response loop into `blob_scales.{hpp,cpp}`**; `blob_response.cpp` keeps its class, `kDefaultSigma`, `kMaximumScales`, `kScalesRule` and the catalog text, and calls the helpers. Its `halo()` becomes `Halo::uniform(detail::blobReach(scales_))`.

- [ ] **Step 3: Move the detector core into `strict_maxima.{hpp,cpp}`**; `local_maxima.cpp`'s `mark()` fills `values` (beyond-level NaN, as now) and calls `markStrictMaxima`, writing 1 at each reported maximum into its labels plane as before.

- [ ] **Step 4: Give the owned helpers the view/walk rect split**; update the two callers; header comments updated.

- [ ] **Step 5: Add the two new `.cpp` files to `src/algorithm/CMakeLists.txt`; build**

Run: `cmake --build build --config Release --parallel 8`
Expected: no warnings in the new or changed files.

- [ ] **Step 6: Run the guard suites again**

Run: the Step 1 command.
Expected: the same count, all pass; `./run-tests.sh -R 'WorkingSet'` unchanged (the working sets of the two operations are declared as before; the shared functions allocate the same arrays).

- [ ] **Step 7: Commit**

```bash
git add src/algorithm/detail/blob_scales.hpp src/algorithm/detail/blob_scales.cpp src/algorithm/detail/strict_maxima.hpp src/algorithm/detail/strict_maxima.cpp src/algorithm/pixel/blob_response.cpp src/algorithm/segment/local_maxima.cpp src/algorithm/CMakeLists.txt src/algorithm/measure/detail/owned_objects.hpp src/algorithm/measure/measure_intensity.cpp src/algorithm/measure/measure_texture.cpp docs/superpowers/specs/2027-01-02-spot-detection-design.md docs/superpowers/plans/2027-01-02-spot-detection.md
git commit -m "refactor: the blob scales, the strict maxima detector and the owned walk's view rect as shared helpers; the spot-detection design and plan"
```

### Task 2: The operation: parameters, factory, registry, counts and peak figures

**Files:**
- Create: `include/slideio/processor/algorithm/measure/measure_spots.hpp`, `src/algorithm/measure/measure_spots.cpp`, `tests/algorithm/test_measure_spots.cpp`, `tests/pipeline/header_check/check_algorithm_measure_measure_spots.cpp`
- Modify: `src/algorithm/registry.cpp` (`registerOne("measure.spots", &detail::makeMeasureSpotsFactory)` after `measure.texture`), `src/algorithm/detail/builtin_operations.hpp`, `src/algorithm/CMakeLists.txt`, `tests/algorithm/CMakeLists.txt`, `tests/pipeline/CMakeLists.txt` (the header check after `check_algorithm_measure_measure_texture.cpp`), `tests/algorithm/test_registry.cpp` (the objects binding for `measure.spots` as for the other two measurers, lines ~57-72 and ~121)

**Interfaces:**
- Consumes: Task 1's helpers; `owned::*`; `AnnotationSink` as `measure_texture.cpp` uses it; `detail::floatFilterOutputType` is NOT used (the output is a pass-through).
- Produces: `class MeasureSpotsParameters` with setters `objects(const char*)`, `sigmaMinPx(double)`, `sigmaMaxPx(double)`, `scales(int32_t)`, `polarity(BlobPolarity)`, `minimumDistancePx(int32_t)`, `minimumValue(double)`, `ratios(const char*)`, `maximumObjectSizePx(int32_t)`, `prefix(const char*)` (copy/move as `MeasureTextureParameters`); `OperationPtr makeMeasureSpots(const MeasureSpotsParameters&)`; `detail::makeMeasureSpotsFactory`. The header's `///` table of keys, types, defaults, ranges copies §5.1; requirement tag UR-SEG-21.
- The operation: `ChannelArity::Joint`; `requiresUniformTypes()` true; `supportedTypes()` every type but Int64/UInt64; `outputType(t)` = t; `outputPlaneCount(n)` = n; `Halo::uniform(maximumObjectSizePx + 1 + minimumDistancePx + blobReach(scales))`; working-set declarations provisional (set the constants to the design's per-pixel terms: 8 + 16 + 8 + 4 + 1 + the filter's per-pixel figure + the owned node; Task 4 meters and corrects them).
- `apply()`: checks (input covers the halo rect, the halo contains the tile, the binding, the `ratios` plane indices against `in.planeCount()`, refused at the first tile as `InvalidArgumentError` with the exact message, since it is a parameter fault); `owned::passThrough`; I and R rects in level coordinates, clipped to nothing; `owned::visiblePixels(context, halo, I)`; `collectOwned(context, anchors, halo, visible.pixels, owned)`; `markTruncated(visible, halo, I, anchors, owned)`; `countTruncatedObjects`; per plane: `blobResponse` over R into `best`; round `best` to Float32 unless Float64 input (`static_cast<float>` then back); fill `values` over R with NaN beyond the level (the level rect from `context.levelRectAtLevel()`, empty means unknown); `markStrictMaxima(values, R.width, R.height, distance, floor, ...)` with a callback that, for a maximum inside I, reads the anchor at that pixel (view-local coordinates: halo-local), finds the owned object, and adds the plane's sample (`sampleAt`) to its sum and 1 to its count; then per owned untruncated object put `count`, `peak.sum` (if finite), `peak.mean` (if count > 0 and finite) through the sink; ratios in Task 3.

- [ ] **Step 1: Write the failing tests** in `tests/algorithm/test_measure_spots.cpp` (harness and sink as `test_measure_texture.cpp`; a scene helper `dotsScene(width, height, background, dots)` with dots `{x, y, height}` as Gaussian bumps of sigma 2 added to the background, sampled at pixel centres so the centre sample is exactly `background + height`; discs through `ts::AnchorSource`):

```cpp
TEST(MeasureSpots, CountsTheDotsInsideEachDisc)       // discs with 0, 2, 5 dots; counts exact; peak.sum/mean exact; the empty disc asserts count 0 and no mean
TEST(MeasureSpots, ADotOutsideEveryObjectIsNotCounted)
TEST(MeasureSpots, ADotOnTheBoundaryBelongsToThePixelsOwner)  // centre on the disc's outermost pixel: counted; one pixel out: not
TEST(MeasureSpots, TheFloorDropsDimDots)              // minimumValue above the dim dot's response
TEST(MeasureSpots, TheDistanceMergesCloseDots)        // two dots 3 px apart, distance 5: one spot, the brighter's sample in the sum
TEST(MeasureSpots, DarkPolarityFindsDarkDots)
TEST(MeasureSpots, TheCatalogDescribesTheOperation)   // describe("measure.spots"): kind, the ten properties in §5.1 order, defaults
TEST(MeasureSpots, RefusesBadParameters)              // every construction rule of §5.1 through the factory and the parameter bag, messages "measure.spots: parameter '<key>' ..."
```

Use `std::ldexp`-free doubles; background 10.0, dot heights 40.0 and 80.0 on Float32 scenes; figures compared with `EXPECT_EQ` after reading back as double (the sums are sums of a few exactly representable values).

- [ ] **Step 2: Run to see them fail to compile / fail**

Run: `cmake --build build --config Release --parallel 8 && ./run-tests.sh -R 'MeasureSpots'`
Expected: compile failure on the missing header, then failures.

- [ ] **Step 3: Implement the header, the operation, the factory, the wiring, the header check**

- [ ] **Step 4: Build and run**

Run: `cmake --build build --config Release --parallel 8 && ./run-tests.sh -R 'MeasureSpots|Registry|HeaderCheck|header_check'`
Expected: all pass (the registry test's catalog count moves to thirty-nine if it counts; the support matrix gives `measure.spots` its objects binding).

- [ ] **Step 5: Commit**

```bash
git add include/slideio/processor/algorithm/measure/measure_spots.hpp src/algorithm/measure/measure_spots.cpp tests/algorithm/test_measure_spots.cpp tests/pipeline/header_check/check_algorithm_measure_measure_spots.cpp src/algorithm/registry.cpp src/algorithm/detail/builtin_operations.hpp src/algorithm/CMakeLists.txt tests/algorithm/CMakeLists.txt tests/pipeline/CMakeLists.txt tests/algorithm/test_registry.cpp
git commit -m "feat: measure.spots: blob-response maxima counted per object with peak sum and mean"
```

### Task 3: Ratios, first-tile refusals, truncation and edges

**Files:**
- Modify: `src/algorithm/measure/measure_spots.cpp`, `include/slideio/processor/algorithm/measure/measure_spots.hpp` (docs), `tests/algorithm/test_measure_spots.cpp`

**Interfaces:**
- `ratios` parsed at construction into pairs `(p, q)`: `p/q` with non-negative integers, `p != q`, no pair twice, separated by commas without spaces; refusals `measure.spots: parameter 'ratios' <rule>` ("must list pairs p/q of plane indices", "must not name a plane with itself", "must not list a pair twice"). Counts of the planes named in any pair kept per owned object across planes (an `std::vector<int64_t>` indexed by the position of the plane in the sorted set of named planes); after the last plane, `spots.ratio.<p>.<q>` = count_p / count_q put when count_q > 0.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(MeasureSpots, TwoPlanesAndRatios)                    // ratios("0/1,1/0"): 2 and 4 dots → 0.5 and 2; an object with spots.1.count 0 leaves spots.ratio.0.1 out and asserts spots.ratio.1.0 0
TEST(MeasureSpots, ARatioPlaneBeyondTheInputIsRefusedAtTheFirstTile)  // ratios("0/2") on a two-plane scene: InvalidArgumentError "measure.spots: parameter 'ratios' names plane 2, but the input has 2 planes"; nothing asserted
TEST(MeasureSpots, RefusesBadRatios)                      // "0/0", "0/1,0/1", "a/b", "0-1"
TEST(MeasureSpots, ATruncatedObjectRecordsNothing)        // an object wider than the cap: truncated count 1, no figures
TEST(MeasureSpots, AnObjectLeavingTheInnerRectIsTruncated) // cap 16, distance 5, sigma 2 (reach 6): a bar 20 px wide crossing I's side but not the halo's, with a dot in the outer band; truncated, nothing asserted, counted; run at a tile size that puts the seam there
TEST(MeasureSpots, AnAnchorBeyondTheLevelEdgeIsJudgedAtTheEdge) // as measure.intensity's test
TEST(MeasureSpots, ADotAtTheLevelEdge)                    // a dot 1 px from the level's edge: counted (the beyond-level pixels are NaN, never first)
TEST(MeasureSpots, NaNSamplesHostNoSpot)                  // a NaN at a dot's centre: no spot there
TEST(MeasureSpots, AnInfiniteSampleIsNoSpotItself)        // +inf at a pixel inside a disc, Bright: the pixel is not a spot; the figures equal those of the chain on the same scene (use Task 4's agreement helper if already written; else assert count equals the number of chain maxima computed with runEagerObjects)
```

- [ ] **Step 2: Implement; build; run**

Run: `cmake --build build --config Release --parallel 8 && ./run-tests.sh -R 'MeasureSpots'`
Expected: all pass.

- [ ] **Step 3: Commit**

```bash
git add src/algorithm/measure/measure_spots.cpp include/slideio/processor/algorithm/measure/measure_spots.hpp tests/algorithm/test_measure_spots.cpp
git commit -m "feat: measure.spots: count ratios, first-tile ratio refusal, inner-rect truncation, level edge, NaN and infinity"
```

### Task 4: Agreement with the seeding chain, tile invariance, working set

**Files:**
- Modify: `tests/algorithm/test_measure_spots.cpp`, `tests/algorithm/test_working_set_segment.cpp`, `src/algorithm/measure/measure_spots.cpp` (working-set constants and their comment)

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(MeasureSpots, AgreesWithTheSeedingChain)
// A 300×220 scene from a seeded std::mt19937: 40 random discs (radius 8..20, overlaps allowed, anchors by AnchorSource), 300 random dots (height 20..120, sigma 1.5..2.5), Float32 background 10 with ±2 uniform noise; two parameter sets: (sigma 2, 1 scale, distance 5, floor 0) and (sigma 1.5..3, 3 scales, distance 3, floor 50). Also a UInt8 rendering of the same scene (rounded) to exercise the Float32 rounding of the response.
// Reference: runEagerObjects(pixel.blob_response → segment.local_maxima with the same parameters); for each one-pixel object, the anchor at its pixel (from the same AnchorSource at level 0) → group by anchor; count and sum of the scene's sample at those pixels. Expect spots.0.count and spots.0.peak.sum per object equal (EXPECT_EQ on the count, EXPECT_DOUBLE_EQ on the sum), and no figures on objects the chain gives no spot beyond count 0.

TEST(MeasureSpots, InvariantAtThreeTileSizes)   // the random scene at tiles 32, 64, 256: every asserted figure bit-identical (compare the recorded maps)

// tests/algorithm/test_working_set_segment.cpp
TEST(WorkingSetSegment, MeasureSpotsIsDeclared)  // as MeasureTexture's: meter at maximumObjectSizePx 256, distance 16, sigma 8 (3 scales), three Float32 planes, ratios "0/1,2/1", a scene dense with small objects; the declaration covers the measured peak
```

- [ ] **Step 2: Run; set the working-set constants from the meter** (the comment in `measure_spots.cpp` lists the terms as `local_maxima.cpp`'s does, with the measured peak and compiler).

Run: `cmake --build build --config Release --parallel 8 && ./run-tests.sh -R 'MeasureSpots|WorkingSetSegment'`
Expected: all pass.

- [ ] **Step 3: Seed three faults and watch the agreement test catch them** (skip the rounding; count a maximum in the outer band; use the response instead of the sample for the sum); remove the faults.

- [ ] **Step 4: Full suite**

Run: `./run-tests.sh`
Expected: all pass (2520 plus the new tests).

- [ ] **Step 5: Commit**

```bash
git add tests/algorithm/test_measure_spots.cpp tests/algorithm/test_working_set_segment.cpp src/algorithm/measure/measure_spots.cpp
git commit -m "test: measure.spots agrees with the seeding chain, tile-invariant; working set declared and metered"
```

### Task 5: Documents and the stage test

**Files:**
- Create: `docs/algorithms/spots.md`
- Modify: `docs/algorithms/nucleus-seeding.md` (see-also), `docs/requirements.md` (0.41, changes line, UR-SEG-21 after UR-SEG-20 in its style, the open-question row: thirty-nine), `docs/superpowers/specs/sds/02-config.md`, `06-algorithm.md` (§6.2 rows, working-set row, §6.8 entry with the header comment, §6.9 reference row, §6.10), `08-class-diagrams.md`, `sds/README.md`, `docs/traceability.md` (UR-SEG-21 rows with the exact TEST names: `grep -n "^TEST(" tests/algorithm/test_measure_spots.cpp tests/algorithm/test_working_set_segment.cpp tests/workspace/test_measure_stage.cpp | grep -i spots`), `README.md`, `docs/project.md`, `docs/roadmap-mcp.md` (row 3.2 "*Done (library; bindings follow).*", row 3.1 "*Done (library and bindings).*"), the design's `## As built`, `src/algorithm/measure/measure_spots.cpp` catalog validation text naming the tests
- Modify: `tests/workspace/test_measure_stage.cpp` (`SpotsStage.CountsAreStoredOnTheLayer`)
- Test tags: `// Requirements: UR-SEG-21` in the new files.

- [ ] **Step 1: Write the failing stage test**: a slide from a new writer `writeDottedBlobSlide` (the blob slide with three bright 3-px dots drawn inside each of the first two discs and none in the third, on the grey-inverted convention the nuclei chain uses), the nuclei layer from the existing chain in that file, a stage `measure.spots` over the grey plane (`pixel.colour_convert` Rgb → Grey then `measure.spots` with `objects("nuclei")`, `polarity` matching the dots, sigma 1.5, distance 3, `prefix("sp")`), run; read `sp.spots.0.count` per object: 3, 3, 0 in the layer's order (map by centroid).

- [ ] **Step 2: Run to see it fail; implement; run the file**

Run: `./run-tests.sh -R 'MeasureStage|SpotsStage'`
Expected: pass.

- [ ] **Step 3: Write the documents** in the neighbours' register: `spots.md` (purpose; response and detector by reference to nucleus-seeding.md with the rounding and the inner rect stated; figures table; assignment; edges; sizing: sigma = dot radius / √2 at the analysis level, distance below the smallest spacing, floor from a negative control; ratios; limits: clustered dots within the distance count once, a dot on the boundary goes by its pixel's owner, an object crossing the inner rect's side records nothing and is counted truncated, infinite samples as the chain; validation summary naming the tests; complexity). Requirements UR-SEG-21 in UR-SEG-20's style with an acceptance naming the agreement, invariance, truncation and stage tests.

- [ ] **Step 4: Full suite; commit**

Run: `./run-tests.sh`
Expected: all pass.

```bash
git add docs/algorithms/spots.md docs/algorithms/nucleus-seeding.md docs/requirements.md docs/superpowers/specs/sds/02-config.md docs/superpowers/specs/sds/06-algorithm.md docs/superpowers/specs/sds/08-class-diagrams.md docs/superpowers/specs/sds/README.md docs/traceability.md README.md docs/project.md docs/roadmap-mcp.md docs/superpowers/specs/2027-01-02-spot-detection-design.md src/algorithm/measure/measure_spots.cpp tests/workspace/test_measure_stage.cpp tests/algorithm/test_measure_spots.cpp tests/algorithm/test_working_set_segment.cpp
git commit -m "docs: measure.spots: algorithm page, SDS, requirements 0.41 UR-SEG-21, traceability, roadmap 3.2 (3.1 reworded); the stage test"
```
