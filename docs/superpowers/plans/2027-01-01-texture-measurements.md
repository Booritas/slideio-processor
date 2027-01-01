# Texture Measurements (`measure.texture`) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A catalog operation `measure.texture` that records Haralick, local-binary-pattern, entropy and local-standard-deviation figures per object of an existing layer, in the planes its chain computes, sharing `measure.intensity`'s object walk.

**Architecture:** The per-tile walk of `measure.intensity` (binding check, pass-through, owned-object collection with bounding boxes, truncation marking, the anchor visit) moves into a non-exported helper `src/algorithm/measure/detail/owned_objects.hpp`; `measure.intensity` calls it and keeps its accumulators and assertions. `measure.texture` calls the same helper, then computes its figures object by object over each object's bounding box in fixed buffers, membership tested against the anchor raster.

**Tech Stack:** C++17, CMake, gtest; the library's pipeline (`Operation`, `OperationContext`, `AnnotationSink`), `BuiltinFactory` and `ParameterDescriptor` for the catalog. No new dependency.

**Spec:** `docs/superpowers/specs/2027-01-01-texture-measurements-design.md`

## Global Constraints

- Build `cmake --build build --config Release --parallel 8`; tests `./run-tests.sh -R '<regex>'`; the full suite `./run-tests.sh` (one build or test run at a time on this host). GCC/Clang `-Werror` in CI: no unused variables, no sign-compare, no shadowing.
- Commit by explicit paths, never `git add -A`; never stage `build.log`, `tmp/`, `docs/algorithms/tissue-detection.md`.
- Halo `maximumObjectSizePx + 1` on every side; nothing in the figures reaches outside the object; the output is the input byte for byte.
- A figure that is not finite is left out; a store refuses non-finite values.
- Quantisation: `levels` grey levels over the object's own finite `[lo, hi]`, or over `[rangeMin, rangeMax]` with clipping when the range is set; level `floor((v − lo) / (hi − lo) · levels)` clamped to `levels − 1`; `hi == lo` gives level 0 for every sample. NaN samples are outside the object for every texture figure.
- Haralick: the four offsets (d, 0), (d, d), (0, d), (−d, d), counted symmetrically, both pixels in the object; per statistic the mean over the directions where it is finite; entropies in bits; `differenceVariance` is the variance of the level difference k under p<sub>x−y</sub>; `sumVariance` is centred on `sumAverage`.
- LBP: 8 neighbours at radius 1, bits `neighbour >= centre` counter-clockwise from the right neighbour, the `riu2` mapping (uniform → popcount 0..8, else 9), ten fractions of the counted pixels.
- Names: `texture.<p>.haralick.<d>.<stat>`, `texture.<p>.lbp.<bin>`, `texture.<p>.entropy`, `texture.<p>.localStdDev`, each after `<prefix>.` when a prefix is set; `localStdDev` in `MeasurementUnit::Intensity`, everything else `MeasurementUnit::Dimensionless`.
- Parameter ranges: `levels` 2..64 default 8; `distancesPx` one to eight increasing integers 1..64 default `"1"`; `windowPx` odd 3..31 default 5; `maximumObjectSizePx` 1..4096 default 256; `features` spellings `Haralick`, `LocalBinaryPatterns`, `Entropy`, `LocalStdDev`, default all four; `rangeMin`/`rangeMax` both or neither, finite, `rangeMax > rangeMin`.
- `measure.intensity`'s behaviour and its tests are unchanged by the refactor.
- The v1 catalog becomes thirty-seven operations; requirement UR-SEG-19 (requirements 0.39).

## Review Focus

- A one-pixel object: Entropy 0 (one finite sample, `hi == lo`), nothing from Haralick, LBP or LocalStdDev, no crash (Task 4).
- Integer planes (`UInt8`): the per-object stretch and the reference agree; values read through `detail::sampleAsDouble` (Task 4).
- A distance larger than the object's extent in some directions: those directions have no pair and the others still record (Task 3).
- The range override with samples outside the range: clipped to the ends, so a 0/1 checkerboard under `range(0.25, 0.75)` scores as under per-object quantisation (Task 3).
- A NaN in an LBP neighbour or a window, not only in the centre: the pixel or window is skipped and the rest records (Task 4).

---

### Task 1: The shared object walk

**Files:**
- Create: `src/algorithm/measure/detail/owned_objects.hpp`, `src/algorithm/measure/detail/owned_objects.cpp`
- Modify: `src/algorithm/measure/measure_intensity.cpp` (the walk at lines 109–330 becomes calls into the helper), `src/algorithm/CMakeLists.txt` (add `measure/detail/owned_objects.cpp`)
- Test: existing `tests/algorithm/test_measure_intensity.cpp`, `tests/algorithm/test_working_set_segment.cpp` (`MeasureIntensity.*`), `tests/workspace/test_measure_stage.cpp`

**Interfaces:**
- Produces, in `namespace slideio::processor::detail::owned` (header-only templates, non-templates in the .cpp):
  - `const BlockView& boundObjects(const OperationContext& context, const std::string& binding, const char* operationName);` — the checks of `MeasureIntensityOperation::boundObjects` with the messages as today, `operationName` prefixed.
  - `void passThrough(const BlockView& in, BlockView& out, const Rect64& tile, const Rect64& halo, const char* operationName);`
  - `int64_t anchorAt(const uint8_t* row, int64_t x);`
  - `struct Visible { Rect64 pixels; bool leftInside, topInside, rightInside, bottomInside; };` and `Visible visiblePixels(const OperationContext& context, const Rect64& halo);` — the halo rect's pixels inside the level in halo-local coordinates (empty when none) and which halo sides lie inside the level.
  - `struct OwnedBase { bool truncated = false; Rect64 box; };` — `box` is the object's seen pixels' bounding box in halo-local coordinates, accumulated by `collectOwned`.
  - `template <typename Object> void collectOwned(const OperationContext&, const BlockView& anchors, const Rect64& pixels, std::unordered_map<int64_t, Object>& owned);` — `Object` derives from `OwnedBase`; as today's `collectOwned`, plus the box.
  - `template <typename Object, typename Visit> void forEachOwned(const BlockView& anchors, const Rect64& pixels, std::unordered_map<int64_t, Object>& owned, const Visit& visit);` — `visit(Object&, x, y)` in row-major order.
  - `template <typename Object> int64_t markTruncated(const Visible&, const Rect64& halo, const BlockView& anchors, std::unordered_map<int64_t, Object>& owned);` — sets `truncated` as today and returns how many.
  - `ObjectId objectOf(LayerId layer, int64_t packedAnchor);`
- `measure_intensity.cpp`: `Accumulator : owned::OwnedBase`; `apply()` reads as the sequence boundObjects → auxiliaryLayer check → passThrough → visiblePixels → collectOwned → markTruncated → countTruncatedObjects → per plane forEachOwned/assertPlane. Nothing else changes; the working-set constants stay (the box adds 32 bytes per node: raise `kBytesPerPixel` only if the meter test says so).

- [ ] **Step 1: Run the guard before changing anything**

Run: `./run-tests.sh -R 'MeasureIntensity|MeasureStage'`
Expected: all pass (record the count).

- [ ] **Step 2: Create the helper with the signatures above, moving the code out of `measure_intensity.cpp`**

The messages stay word for word (`"<operationName>: parameter 'objects': no raster is bound under '...'"` etc.). Header guarded, `// Requirements: UR-SEG-14` first line. Add the .cpp to `src/algorithm/CMakeLists.txt` next to `measure/measure_intensity.cpp`.

- [ ] **Step 3: Rewrite `measure_intensity.cpp` on the helper; build**

Run: `cmake --build build --config Release --parallel 8`
Expected: no warnings in the changed files.

- [ ] **Step 4: Run the guard**

Run: `./run-tests.sh -R 'MeasureIntensity|MeasureStage'`
Expected: the same count, all pass. If `MeasureIntensity.WorkingSetIsDeclared` fails, raise `kBytesPerPixel` by the measured difference (the node grew by the box) and note the new figure in the report for Task 6's SDS row.

- [ ] **Step 5: Commit**

```bash
git add src/algorithm/measure/detail/owned_objects.hpp src/algorithm/measure/detail/owned_objects.cpp src/algorithm/measure/measure_intensity.cpp src/algorithm/CMakeLists.txt
git commit -m "refactor: measure.intensity: the object walk moves to a shared helper"
```

---

### Task 2: `measure.texture` parameters, registration, entropy and local standard deviation

**Files:**
- Create: `include/slideio/processor/algorithm/measure/measure_texture.hpp`, `src/algorithm/measure/measure_texture.cpp`, `tests/algorithm/test_measure_texture.cpp`
- Modify: `src/algorithm/registry.cpp` (`registerOne("measure.texture", &detail::makeMeasureTextureFactory)` in `registerMeasurementOperations`), `src/algorithm/detail/builtin_operations.hpp` (`/// measure.texture` + `OperationFactoryPtr makeMeasureTextureFactory();`), `src/algorithm/CMakeLists.txt`, `tests/algorithm/CMakeLists.txt` (add `test_measure_texture.cpp` after `test_measure_intensity.cpp`)

**Interfaces:**
- Consumes: Task 1's `detail::owned` helper.
- Produces (public header, `SLIDEIO_PROCESSOR_ENGINE_EXPORTS`, documented as `measure_intensity.hpp` is, with the parameter table of the design §5.1 in the class comment):
  ```cpp
  class MeasureTextureParameters {  // copy/move/assign/dtor as MeasureIntensityParameters
  public:
      MeasureTextureParameters();
      MeasureTextureParameters& objects(const char* bindingName);
      MeasureTextureParameters& features(const char* list);        // "Haralick,LocalBinaryPatterns,Entropy,LocalStdDev"
      MeasureTextureParameters& levels(int32_t levels);             // 8
      MeasureTextureParameters& range(double minimum, double maximum);  // absent by default
      MeasureTextureParameters& distancesPx(const char* list);      // "1"
      MeasureTextureParameters& windowPx(int32_t side);             // 5
      MeasureTextureParameters& maximumObjectSizePx(int32_t size);  // 256
      MeasureTextureParameters& prefix(const char* text);           // ""
  };
  OperationPtr makeMeasureTexture(const MeasureTextureParameters& parameters);
  ```
  Bag keys as the design table; `rangeMin`/`rangeMax` set only when `range()` was called. `detail::MeasureTextureValues` / `MeasureTextureParametersAccess` as the intensity pattern. Refusal messages `measure.texture: parameter '<key>' <problem>`, in the style of `measure.intensity`'s (`must not be empty`, `must be between 2 and 64`, `must be odd and between 3 and 31`, `names an unknown feature '<x>'`, `repeats '<x>'`, `must list one to eight increasing integers between 1 and 64`, `rangeMin and rangeMax are set together`, `rangeMax must be above rangeMin`, `must be finite`).
- The operation in this task computes Entropy and LocalStdDev; Haralick and LBP are selected but record nothing until Tasks 3 and 4 (the tests of this task select only the two).
- Internal structure for Tasks 3–4: `struct Owned : owned::OwnedBase {}`; after the walk, for each plane p and each untruncated owned object, `measureObject(plane p, anchor, box)` quantises into a reusable `std::vector<uint8_t> levelsOfBox` (one byte per box pixel, 255 = not in object or NaN), then calls `entropyOf`, `localStdDevOf`, later `haralickOf`, `lbpOf`, each returning figures into a `std::vector<std::pair<const std::string*, double>>`-like list that one `put()` asserts with the right unit.

- [ ] **Step 1: Write the failing tests (harness copied from `test_measure_intensity.cpp`: `RecordingAnnotationSink` recording the unit per name, `measure()`, `sceneOf()`, `refusal()`; one-worker runs where a `FakeObjectSource` is used)**

```cpp
// Requirements: UR-SEG-19, UR-SEG-14, UR-ALG-6, UR-QA-2
TEST(MeasureTexture, RefusalsAtCreation)   // one EXPECT per row: objects empty; features "" / "Haralick,Texture" / "Entropy,Entropy";
                                             // levels 1 and 65; windowPx 4 and 33; distancesPx "" / "a" / "0" / "65" / "2,1" / "1,2,3,4,5,6,7,8,9";
                                             // range(1.0, 1.0), range(NaN, 1.0), and a bag with rangeMin alone (through the catalog);
                                             // maximumObjectSizePx 0 and 4097. Each message contains "measure.texture: parameter '<key>'".
TEST(MeasureTexture, TheCatalogDescribesTheOperation)  // OperationCatalog::instance().describe("measure.texture"): nine parameters in the
                                             // design's order, defaults 8 / "1" / 5 / 256 / "" and the four-spelling default of features;
                                             // rangeMin/rangeMax without defaults; halo of the default operation is 257 on every side;
                                             // creating from the described defaults with objects("o") succeeds.
TEST(MeasureTexture, AUniformObjectHasZeroEntropyAndZeroLocalStdDev)  // a 9x9 square of value 3.5 in one plane, features "Entropy,LocalStdDev":
                                             // exactly {"texture.0.entropy": 0, "texture.0.localStdDev": 0}; units Dimensionless / Intensity.
TEST(MeasureTexture, ACheckerboardHasOneBitOfEntropy)   // 16 wide x 15 tall, values 0 and 1 by (x + y) % 2, levels 8: entropy 1.0 ± 1e-12.
TEST(MeasureTexture, LocalStdDevOfAColumnGradient)      // 7x7 object, value = x, windowPx 5: localStdDev = sqrt(2) ± 1e-12 (nine windows, each std sqrt(2));
                                             // with windowPx 9 nothing is recorded.
TEST(MeasureTexture, PrefixAndPlaneIndexNameTheFigures) // two planes, prefix "chromatin.": names "chromatin.texture.1.entropy" etc., no double dot.
TEST(MeasureTexture, TheRangeOverrideChangesTheLevels)  // a 9x9 object with value 10 * x (x = 0..8): per object the levels are floor(v / 10) clamped
                                             // to 7, so levels 0..6 hold one column each and level 7 two → entropy 7 · (1/9) · log2 9 + (2/9) · log2(9/2)
                                             // ± 1e-12; with range(0, 800) every sample falls in level 0 → entropy 0.
```

- [ ] **Step 2: Run them to see them fail**

Run: `cmake --build build --config Release --parallel 8 && ./run-tests.sh -R 'MeasureTexture'`
Expected: compile failure on the missing header (then, after the header alone, failures).

- [ ] **Step 3: Implement the header, the parameters, the factory (`BuiltinDescription` per design §5.10, parameters via `ParameterDescriptor::rasterBinding/text/integer/real`, `rangeMin`/`rangeMax` optional reals), the registration, and the operation with Entropy and LocalStdDev**

`LocalStdDev`: running column sums over the box (sum, sum of squares, count of in-object pixels per column over the window's rows), then a horizontal sliding sum; a window counts when its in-object count equals `windowPx²`; population std `sqrt(max(0, E[v²] − E[v]²))`; the figure is the mean over counted windows. `Entropy`: histogram over `levelsOfBox`, `−Σ (n_i/n) log2(n_i/n)`.

- [ ] **Step 4: Run the tests**

Run: `./run-tests.sh -R 'MeasureTexture|Registry'`
Expected: all pass, including `Registry.EveryBuiltinIsConformant` and `Registry.SupportMatrixRowsMatchRuntime` with the new operation.

- [ ] **Step 5: Commit**

```bash
git add include/slideio/processor/algorithm/measure/measure_texture.hpp src/algorithm/measure/measure_texture.cpp src/algorithm/registry.cpp src/algorithm/detail/builtin_operations.hpp src/algorithm/CMakeLists.txt tests/algorithm/CMakeLists.txt tests/algorithm/test_measure_texture.cpp
git commit -m "feat: measure.texture: parameters, catalog entry, entropy and local standard deviation per object"
```

---

### Task 3: Haralick statistics

**Files:**
- Modify: `src/algorithm/measure/measure_texture.cpp`, `tests/algorithm/test_measure_texture.cpp`

**Interfaces:**
- Consumes: Task 2's `levelsOfBox` and `put()`.
- Produces: `haralickOf(levelsOfBox, box, distance)` → for each of the 13 statistics the mean over directions where it is finite, or absent. Names in the order of the design table: `angularSecondMoment, contrast, correlation, variance, inverseDifferenceMoment, sumAverage, sumVariance, sumEntropy, entropy, differenceVariance, differenceEntropy, informationMeasure1, informationMeasure2`.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(MeasureTexture, ACheckerboardAveragesTheFourDirections)
// 16 wide x 15 tall, values 0/1, levels 8, distancesPx "1", features "Haralick": contrast 24.5 (axial 49, diagonal 0), correlation 0.0 ± 1e-12
// (−1 axially, +1 diagonally), angularSecondMoment 0.5, entropy 1.0, inverseDifferenceMoment (0.02 + 0.02 + 1 + 1) / 4 = 0.51, sumAverage 7.0;
// exactly 13 names, all "texture.0.haralick.1.<stat>", all Dimensionless.
TEST(MeasureTexture, AUniformObjectLeavesTheUndefinedStatisticsOut)
// 9x9 of value 2: angularSecondMoment 1, contrast 0, inverseDifferenceMoment 1, entropy 0, informationMeasure2 0; no correlation, no informationMeasure1.
TEST(MeasureTexture, EachStatisticAveragesTheDirectionsWhereItIsFinite)
// The T: bar x 20..28 at y 20 of value 0, stem x 24, y 21..26 of value 1; levels 8 (levels 0 and 7).
// Horizontal: 8 pairs (0,0): σ = 0, correlation undefined, contrast 0. Vertical: 6 pairs, one (0,7) and five (7,7): contrast 49/6,
// correlation −1/11. Each diagonal: one pair (0,7): contrast 49, correlation −1.
// Expect contrast (0 + 49/6 + 49 + 49) / 4 = 637/24 and correlation (−1/11 − 1 − 1) / 3 = −23/33, both ± 1e-12.
TEST(MeasureTexture, TwoDistancesRecordTwoNameSets)   // discs, distancesPx "1,3": 26 haralick names per plane per object, "...haralick.1.*" and "...haralick.3.*".
TEST(MeasureTexture, APairThatLeavesTheObjectIsNotCounted)
// A 2 wide x 10 tall object with value = y, distancesPx "2": the horizontal and both diagonal directions have no pair (width 2 < 3); the vertical
// has 16 pairs; the figures equal a vertical-only brute force in the test (contrast = mean (i−j)² over those pairs after quantisation).
// With distancesPx "12" (taller than the object) nothing is recorded.
TEST(MeasureTexture, PerObjectQuantisationIsContrastInvariant)
// Two 9x9 objects, B's values half of A's (A: (x*37 + y*101) % 251): all 13 figures equal between A and B ± 1e-12; with range(0, 255) contrast differs.
TEST(MeasureTexture, TheRangeClipsSamplesOutsideIt)
// The checkerboard under range(0.25, 0.75): every figure equals the per-object run's ± 1e-12 (0 clips to level 0, 1 clips to level 7).
```

- [ ] **Step 2: Run them to see them fail**

Run: `cmake --build build --config Release --parallel 8 && ./run-tests.sh -R 'MeasureTexture'`
Expected: the new tests fail (no haralick names).

- [ ] **Step 3: Implement `haralickOf`**

Four `std::vector<double>` matrices of `levels²` (reused), counts accumulated as integers then normalised; per direction with pairs: the marginal p<sub>x</sub>, μ, σ, p<sub>x+y</sub> (2·levels − 1 bins), p<sub>x−y</sub> (levels bins), HX, HXY1 = −Σ p(i,j) log2(p<sub>x</sub>(i) p<sub>x</sub>(j)), HXY2 = −Σ p<sub>x</sub>(i) p<sub>x</sub>(j) log2(p<sub>x</sub>(i) p<sub>x</sub>(j)); the 13 statistics as the design table; per statistic a running sum and count over directions where `std::isfinite`; the figure is sum / count when count > 0.

- [ ] **Step 4: Run the tests**

Run: `./run-tests.sh -R 'MeasureTexture'`
Expected: all pass.

- [ ] **Step 5: Commit**

```bash
git add src/algorithm/measure/measure_texture.cpp tests/algorithm/test_measure_texture.cpp
git commit -m "feat: measure.texture: the thirteen Haralick statistics per distance, averaged per statistic over the directions"
```

---

### Task 4: Local binary patterns, the brute-force reference, tiling and the walk's cases

**Files:**
- Modify: `src/algorithm/measure/measure_texture.cpp`, `tests/algorithm/test_measure_texture.cpp`

**Interfaces:**
- Produces: `lbpOf(plane samples, membership, box)` → ten fractions or absent.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(MeasureTexture, AVerticalEdgeHasAKnownPatternHistogram)
// 8x8 object, value 0 for x < 4 and 1 otherwise; counted pixels x, y in 1..6 (36): columns 1, 2, 3, 5, 6 give pattern 11111111 → bin 8 (30 pixels);
// column 4 has its three left neighbours below the centre → uniform with 5 set bits → bin 5 (6 pixels). Expect lbp.8 = 30/36, lbp.5 = 6/36, other bins 0.
TEST(MeasureTexture, AUniformObjectIsAllBinEight)   // lbp.8 = 1, the other nine 0.
TEST(MeasureTexture, MatchesAPerObjectBruteForceReference)
// The discs() of test_measure_intensity.cpp (six, radii 9..15) in three Float32 planes of texture(), disc 1 with NaN at x % 3 == 0, disc 2 all NaN in
// plane 1; features all, levels 8, distancesPx "1,3", windowPx 3, maximumObjectSizePx 32; tile 64. The reference in the test enumerates, per object,
// its pixel set from discRaster(), quantises by the rule (per object), counts every pair of every direction by brute force, computes the 13 statistics
// from the normalised matrices with the same formulas written plainly, the riu2 code of every interior pixel by its eight neighbours, the entropy from
// a histogram, and the std of every window by a fresh two-pass sum. Every asserted figure matches within 1e-9 relative (1e-12 absolute near 0), the
// name sets are equal, and a figure the reference leaves out is not asserted.
TEST(MeasureTexture, InvariantAtThreeTileSizes)    // the same run at tiles 16, 37 and 256: equal assertion maps and truncated 0.
TEST(MeasureTexture, IntegerPlanesStretchPerObject) // the discs in two UInt8 planes of (x*37 + y*101 + c*53) % 251: equals the brute force reference.
TEST(MeasureTexture, AOnePixelObjectRecordsEntropyOnly)  // entropy 0 and nothing else; no crash with all features selected.
TEST(MeasureTexture, NaNInANeighbourOrAWindowSkipsIt)    // 9x9 of value x with one NaN at (4,4): LBP counts 49 − 9 pixels (the NaN and its eight
//   neighbours), windows of side 3 touching (4,4) are skipped (the reference test's rule applied by hand: 49 − 9 windows), Haralick pairs with it skipped.
TEST(MeasureTexture, FeaturesRestrictWhatIsRecorded)     // features "LocalBinaryPatterns": ten names per plane per object and nothing else.
TEST(MeasureTexture, TruncatedSizedAndEdgeObjectsAsIntensity)
// In brief, each as the MeasureIntensity test of the same name: an 80-wide object with maximumObjectSizePx 16 is skipped and counted; an object of exactly
// the declared size anchored at its right apex is measured; an object anchored on the level's right edge is measured; the restriction admits by anchor
// (RestrictionAdmitsByAnchor's setup); the binding refusals on the first tile (no raster, no layer, two planes, Float64 plane).
```

- [ ] **Step 2: Run them to see them fail**

Run: `cmake --build build --config Release --parallel 8 && ./run-tests.sh -R 'MeasureTexture'`
Expected: the new tests fail (no lbp names; reference mismatch on lbp).

- [ ] **Step 3: Implement `lbpOf`; make the reference test pass; fix anything the cases reveal**

The 256-entry `riu2` table built once (constexpr or a static local): transitions counted around the circular byte; uniform when ≤ 2.

- [ ] **Step 4: Run the tests**

Run: `./run-tests.sh -R 'MeasureTexture|MeasureIntensity'`
Expected: all pass.

- [ ] **Step 5: Commit**

```bash
git add src/algorithm/measure/measure_texture.cpp tests/algorithm/test_measure_texture.cpp
git commit -m "feat: measure.texture: local binary patterns, the brute-force reference, tile invariance and the walk's cases"
```

---

### Task 5: Working set and the workspace stage test

**Files:**
- Modify: `src/algorithm/measure/measure_texture.cpp` (the declared constants), `tests/algorithm/test_working_set_segment.cpp` (after `MeasureIntensity.WorkingSetIsDeclared`), `tests/workspace/test_measure_stage.cpp`

**Interfaces:**
- Consumes: `ts::measureWorkingSetPeakOn`, `ts::declaredWorkingSet`, `anchorsOf`, `valuePlanesOf` as `MeasureIntensity.WorkingSetIsDeclared` uses them.

- [ ] **Step 1: Write the failing tests**

```cpp
// test_working_set_segment.cpp
TEST(MeasureTexture, WorkingSetIsDeclared)
// The three inputs of the intensity test, tiles {1, kWorkingSetTileSizes[0], kWorkingSetTileSizes[1]}, prefixes "" and 1000 'p', extra planes {0, 2},
// levels {8, 64}, distancesPx "1,2,4,8,16,32,48,64", windowPx 31, maximumObjectSizePx 1 (the walk's worst case) and a second family with one object
// covering the whole halo'd tile and maximumObjectSizePx = tile (the buffers' worst case): peak <= declared for every combination;
// catalog.workingSetBytesPerLevelPixel/PerTile("measure.texture") equal the operation's.

// test_measure_stage.cpp
TEST(MeasureStage, ImportedObjectsGetTextureInADeconvolvedPlane)
// The setup of ImportedObjectsMeasuredInADeconvolvedPlane; the chain: pixel.stain_deconvolution then measure.texture with objects("objects"),
// maximumObjectSizePx(100), features("Entropy,LocalStdDev"), windowPx(3), prefix("stain"). Each of the 3 objects has 4 asserted measurements:
// stain.texture.<p>.entropy (Dimensionless, in [0, 3]) and stain.texture.<p>.localStdDev (Intensity) for p in 0, 1; the localStdDev equals a fresh
// brute force over the rectangle's interior 3x3 windows from the reference planes within 1e-9; measurementAssertedBy is the stage.
```

- [ ] **Step 2: Run them to see them fail**

Run: `cmake --build build --config Release --parallel 8 && ./run-tests.sh -R 'MeasureTexture.WorkingSetIsDeclared|MeasureStage'`
Expected: the working-set test fails on the placeholder constants (or passes by luck: then tighten nothing, but record the measured peaks), the stage test fails until the chain runs.

- [ ] **Step 3: Set the constants from the meter**

`workingSetBytesPerLevelPixel`: the map node with the box (intensity's 120 plus the box's 32 rounded as the meter shows) plus the byte of `levelsOfBox` per box pixel plus the three column sums (24 per column, within the per-pixel term); `workingSetBytesPerTile`: `4 · 64 · 64 · 8` for the matrices at the cap (declare for the operation's own `levels`), the histograms, the names (13 · 8 + 10 + 2 per plane, built once per plane as intensity builds its seven). Write the rationale comment as `measure_intensity.cpp` has.

- [ ] **Step 4: Run the tests**

Run: `./run-tests.sh -R 'MeasureTexture|MeasureStage|WorkingSet'`
Expected: all pass.

- [ ] **Step 5: Commit**

```bash
git add src/algorithm/measure/measure_texture.cpp tests/algorithm/test_working_set_segment.cpp tests/workspace/test_measure_stage.cpp
git commit -m "test: measure.texture: the working set declared and metered; imported objects get texture in a stage"
```

---

### Task 6: Documents

**Files:**
- Modify: `docs/requirements.md`, `docs/superpowers/specs/sds/06-algorithm.md`, `docs/superpowers/specs/sds/08-class-diagrams.md` (line ~2586), `docs/superpowers/specs/sds/04-workspace.md` (line ~1421, only if it names `measure.intensity` as the only measuring operation), `docs/traceability.md`, `README.md` (line ~128), `docs/project.md` (the known-limit bullet at ~613 names both operations), `docs/roadmap-mcp.md`
- Create: `docs/algorithms/texture.md`

- [ ] **Step 1: Requirements 0.39**

Header version 0.39; a "Changes in 0.39" paragraph above 0.38's: **UR-SEG-19 added**, texture under the objects of another layer, `measure.texture`, the catalog becomes thirty-seven operations, design path, no renumbering. Add after UR-SEG-18:

> **UR-SEG-19 (Should)** — A stage shall be able to **measure texture under the objects of another layer** (UR-SEG-14's mechanism): per plane of its chain and per object, the Haralick co-occurrence statistics at chosen offset distances with the four directions averaged, the rotation-invariant uniform local-binary-pattern histogram, the grey-level entropy and the mean local standard deviation, counting only pixel pairs, neighbourhoods and windows that lie wholly inside the object, so the figures do not depend on the tiling. Grey levels shall be quantised per object over its own range unless the caller gives a fixed range. *Acceptance:* the figures equal a per-object double-precision brute-force reference and are the same at three tile sizes; analytic values of a checkerboard, a uniform object and a two-tone edge; a half-contrast copy scores the same under per-object quantisation and differently under a fixed range (`tests/algorithm/test_measure_texture.cpp`, `tests/workspace/test_measure_stage.cpp`).

The catalog list at line ~127 gains `measure.texture`; the open-question row "The v1 algorithm catalog" gets "**Amended 2027-01-01 (0.39):** thirty-seven operations; UR-SEG-19 is answered by `measure.texture`."

- [ ] **Step 2: SDS 06**

§6.2 parameter table: nine rows for `measure.texture` after `measure.intensity`'s. Working-set table: a row with the Task 5 constants and their rationale. §6.8: a `### measure.texture — algorithm/measure/measure_texture.hpp` entry after `measure.intensity`'s with the signature block, **Requirements:** UR-SEG-19, what it stores (names, units), quantisation, the per-statistic direction mean, the shared walk (`measure/detail/owned_objects.hpp`) and the same known limit. §6.9 correctness table: a row (reference: Haralick et al. 1973; Ojala et al. 2002; brute force per object). §6.10: the count text gains "Requirements 0.39 added UR-SEG-19 and with it `measure.texture`, which makes it thirty-seven", the bold first sentence says thirty-seven, and the table gets `| measure.texture | 6.8 | Joint, uniform types; the objects are an auxiliary raster | maximumObjectSizePx + 1 |`. 08: the sentence at ~2586 says two measure operations share the walk.

- [ ] **Step 3: The algorithm page `docs/algorithms/texture.md`**

Sections: purpose; the stage (how it is declared, as SDS §6.8's snippet); quantisation (per object, the range override, NaN); Haralick (the table of thirteen formulas, directions, distances, what is left out); LBP (the code, `riu2`, the bins); entropy; local standard deviation; names and units; limits (the declared size as `measure.intensity`; thin objects have few pairs and windows; figures are in analysis-level pixels); references (Haralick, Shanmugam, Dinstein 1973; Ojala, Pietikäinen, Mäenpää 2002).

- [ ] **Step 4: Traceability, README, project.md, roadmap**

`docs/traceability.md`: rows for UR-SEG-19 (the new test file, the registry tests, the working-set test, the stage test) in the algorithm and workspace sections, and UR-SEG-14/UR-ALG-6/UR-QA-2 rows gain `test_measure_texture.cpp` where the file declares them; the module sentence at ~325 mentions the second measure operation. README ~128: "...and texture (`measure.texture`)". project.md ~613: the known limit names both operations. Roadmap row 3.1: `*Done in part (library: `measure.texture`, Haralick at chosen distances, LBP, entropy and local standard deviation per object of an existing layer; the texture planes for tile-level maps follow as their own design; bindings follow).*` Row 2.5: "bindings follow" → "bindings shipped".

- [ ] **Step 5: Check the documents build nothing and the suite is green**

Run: `./run-tests.sh`
Expected: 100% tests passed (the count grows by this plan's tests).

- [ ] **Step 6: Commit**

```bash
git add docs/requirements.md docs/superpowers/specs/sds/06-algorithm.md docs/superpowers/specs/sds/08-class-diagrams.md docs/superpowers/specs/sds/04-workspace.md docs/traceability.md README.md docs/project.md docs/roadmap-mcp.md docs/algorithms/texture.md
git commit -m "docs: measure.texture: algorithm page, SDS, requirements 0.39 UR-SEG-19, traceability, roadmap 3.1"
```
