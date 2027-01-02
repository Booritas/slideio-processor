# Texture Planes Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A `Joint` pixel operation `pixel.texture` that turns one intensity plane into full-resolution texture planes (Haralick, LBP, entropy, local standard deviation over a square window at every pixel), tile-invariant, agreeing with `measure.texture`.

**Architecture:** The statistic kernels move out of `measure_texture.cpp` into a shared detail header both operations use. `pixel.texture` quantises the halo'd block once, then slides per-offset co-occurrence matrices, a pattern histogram, a level histogram and shifted sums along each output row; windows clip at the level edge. Planes come out in a canonical order from a `features` list with a compact default.

**Tech Stack:** C++17, CMake, GoogleTest; `cmake --build build --config Release --parallel 8`; `./run-tests.sh -R '<regex>'`; one build or test run at a time.

**Spec:** `docs/superpowers/specs/2027-01-02-texture-planes-design.md` (sections 5–6 are binding; §9 holds two decisions made after the builder check).

## Global Constraints

- Name `pixel.texture`; `ChannelArity::Joint`; exactly one input plane, `outputPlaneCount(n)` throws `InvalidArgumentError` "`pixel.texture: takes one input plane, got <n>`" for n ≠ 1; halo `Halo::uniform(windowPx / 2)`; output type `detail::floatFilterOutputType(input)`.
- `supportedTypes()`: every type but Int64 and UInt64; **without a range also without Float32 and Float64** (spec 5.1).
- Parameters and refusals exactly as spec 5.2: `features` (default `haralick.contrast,haralick.inverseDifferenceMoment,haralick.angularSecondMoment,haralick.entropy,entropy,localStdDev`), `levels` 8 in [2, 64], `rangeMin`/`rangeMax` both or neither, finite, min < max, `distancesPx` "1" (1–8 strictly increasing ints in [1, 64], each < `windowPx`), `windowPx` 15 odd in [3, 63]. Messages `pixel.texture: parameter '<key>' ...`.
- Level formula `floor((v − lo) · levels / span)` clamped to [0, levels − 1], multiply first with the divide-first fallback; samples outside the range clipped, ±inf included; NaN is not a sample (spec 5.3, 9).
- Canonical plane order (spec 5.4): per distance ascending, the selected Haralick statistics in `kStatisticNames` order; then selected LBP bins ascending; then `entropy`; then `localStdDev`. A repeated word or one a named block covers is refused naming it.
- Windows clip to `levelRectAtLevel()`; every level pixel gets a value; LBP centres need all eight neighbours inside the clipped window (spec 5.5, 5.6, 9).
- Haralick: four offsets (d,0), (d,d), (0,d), (−d,d), pairs with both pixels in the clipped window and both samples, counted symmetrically; per-statistic mean over directions where finite; NaN when finite in no direction. LBP: riu2 bins of `measure.texture`; fractions over centres; all NaN without a centre. Entropy: bits; NaN on an empty window. localStdDev: population, shifted sums, NaN when the window is empty or the variance is not finite.
- Working set: **8 bytes per halo'd pixel**; per tile `32·D·L² + 416·D + 8·(L + 10) + 1024` (D distances, L levels), metered by `WorkingSetPixel`.
- GCC/Clang `-Werror`; data-only build unaffected; commit by explicit paths; never stage `build.log`, `tmp/`, `docs/algorithms/tissue-detection.md`.

## Review Focus

- A window with only NaN samples: NaN in every plane, no exception (Task 5, `AnAllNaNWindowIsNaNEverywhere`).
- A level smaller than the window (5×5 scene, `windowPx` 15): every pixel valued from its clipped window (Task 5, `ALevelSmallerThanTheWindowIsStillValued`).
- The same planes at tile sizes 16, 37 and 256 (Task 5, `InvariantAtThreeTileSizes`).
- 12-bit data in UInt16 with the default range: almost everything lands in level 0, by design; the catalog text says to give a range (Task 2, `UInt16QuantisesOverTheTypeRangeByDefault`).
- `distancesPx` equal to `windowPx − 1`: pairs exist only between the window's far columns (Task 3, `TheLargestDistanceStillPairs`).

---

### Task 1: Shared texture kernels

**Files:**
- Create: `src/algorithm/detail/texture_kernels.hpp`, `src/algorithm/detail/texture_kernels.cpp`
- Modify: `src/algorithm/measure/measure_texture.cpp`, `src/algorithm/CMakeLists.txt`

**Interfaces:**
- Produces, namespace `slideio::processor::detail::texture`: `constexpr std::array<const char*, 13> kStatisticNames` (the order of `measure_texture.cpp:94`); `using Statistics = std::array<double, 13>`; `struct Direction { int32_t dx, dy; }`; `constexpr std::array<Direction, 4> kDirections`; `constexpr std::array<Direction, 8> kNeighbours`; `constexpr size_t kPatternBins = 10`; `constexpr std::array<uint8_t, 256> kBinOfPattern`; `constexpr uint8_t kNoLevel = 255`; `struct StatisticsScratch` (the per-level arrays `statisticsOf` needs, sized by `levels`); `Statistics statisticsOf(const double* p, int32_t levels, StatisticsScratch& scratch)` (p = levels×levels probabilities, row-major, already normalised; as `measure_texture.cpp:291`); `double entropyTerm(double probability)`; `uint8_t levelOf(double v, double lo, double span, int32_t levels)` (the spec 5.3 formula; callers handle NaN and `lo == hi`); `std::vector<int32_t> parseDistances(const std::string& list, const char* operationName)` (the 1–8 increasing ints in [1, 64] rule, messages prefixed by the operation's name).

- [ ] **Step 1: Move the definitions** out of `measure_texture.cpp` into the new files (declarations in the header, `statisticsOf`, `parseDistances` and the pattern table's generator in the .cpp), and make `measure_texture.cpp` use them through `namespace tk = detail::texture;`. Add the .cpp to `src/algorithm/CMakeLists.txt` beside `measure/measure_texture.cpp`. No behaviour change: `measure.texture`'s messages keep their text (pass `"measure.texture"` to `parseDistances`).
- [ ] **Step 2: Build and run** `./run-tests.sh -R 'MeasureTexture|MeasureIntensity|WorkingSetSegment.MeasureTexture'`. Expected: all pass, unchanged count.
- [ ] **Step 3: Commit** `git add src/algorithm/detail/texture_kernels.hpp src/algorithm/detail/texture_kernels.cpp src/algorithm/measure/measure_texture.cpp src/algorithm/CMakeLists.txt` — "refactor: texture kernels shared between measure.texture and the coming pixel.texture".

---

### Task 2: `pixel.texture` with parameters, plane order, entropy and local standard deviation

**Files:**
- Create: `include/slideio/processor/algorithm/pixel/texture.hpp`, `src/algorithm/pixel/texture.cpp`, `tests/algorithm/test_pixel_texture.cpp`, `tests/pipeline/header_check/check_algorithm_pixel_texture.cpp`
- Modify: `src/algorithm/CMakeLists.txt`, `src/algorithm/registry.cpp` (`registerOne("pixel.texture", &detail::makePixelTextureFactory)` after `pixel.canny`), `src/algorithm/detail/builtin_operations.hpp`, `tests/algorithm/CMakeLists.txt`, `tests/pipeline/CMakeLists.txt`, `tests/algorithm/test_registry.cpp` (the operation is Joint and binds nothing; adjust the list the test walks if it enumerates names), `include/slideio/processor/algorithm/registry.hpp` comment (thirty-eight operations).

**Interfaces:**
- Produces: `class PixelTextureParameters` (copyable, pimpl as `MeasureTextureParameters`) with setters `features(const char*)`, `levels(int32_t)`, `range(double, double)`, `distancesPx(const char*)`, `windowPx(int32_t)`; `OperationPtr makePixelTexture(const PixelTextureParameters&)`; `OperationFactoryPtr detail::makePixelTextureFactory()`; the catalog entry (description states the canonical plane order, the default six planes, the fixed-range rule and the cost note "O(n · distances · (windowPx + levels²)) in the halo'd pixels; the window side enters linearly").
- The operation's internal plane plan: a `std::vector<PlaneSpec>` in canonical order, each `{Family, distanceIndex, statisticIndex or bin}`; `outputPlaneCount(1)` returns its size.
- Consumes: Task 1's kernels.

- [ ] **Step 1: Write the failing tests** in `tests/algorithm/test_pixel_texture.cpp` (fixtures as `test_measure_texture.cpp`'s `sceneOf`, runs through `ts::runEager(scene, spec, tileSize, workers)` and `Image::at(plane, x, y)`):
  - `PixelTexture.TheCatalogDescribesTheOperation`: `describe`/catalog entry has the five parameter keys with the defaults above, `outputPlaneCount(1) == 6` for defaults, `outputPlaneCount(3)` throws naming 3.
  - `PixelTexture.RefusalsAtCreation`: each bound of spec 5.2, `rangeMin` alone, `rangeMax ≤ rangeMin`, `distancesPx("15")` with `windowPx(15)`, `features("")`, `features("entropy,entropy")`, `features("haralick,haralick.contrast")`, `features("lbp.10")`, `features("texture")`; every message names `pixel.texture` and the key.
  - `PixelTexture.PlanesComeInCanonicalOrder`: `features("localStdDev,lbp.8,haralick.contrast,entropy")`, `distancesPx("1,3")` → 5 planes; on a flat UInt8 scene of value 100 the planes read (0, 0, 1, 0, 0) at every pixel (contrast d1, contrast d3, lbp.8, entropy, localStdDev). `features("haralick,lbp,entropy,localStdDev")` with two distances → 38 planes.
  - `PixelTexture.FloatInputNeedsARange`: Float32 scene without a range → the run's validation throws the framework's unsupported-type error naming Float32; with `range(0, 1)` it runs.
  - `PixelTexture.UInt16QuantisesOverTheTypeRangeByDefault`: a UInt16 ramp 0..4095 by x, `features("entropy")`, `windowPx(15)` → entropy 0 everywhere (all level 0); with `range(0, 4095)` entropy > 0 in the interior.
  - `PixelTexture.ARampHasAKnownLocalStdDev`: Float32 value x, `range(0, 1000)`, `features("localStdDev")`, `windowPx(15)`: `sqrt(224.0 / 12)` (1e-9 relative) where the window is whole; at x = 0 the clipped window has 8 columns: `sqrt(63.0 / 12)`.
  - `PixelTexture.ACheckerboardHasAKnownEntropy`: values `(x + y) % 2` as Float32, `range(0, 1)`, `windowPx(15)`: entropy `−(113/225)·log2(113/225) − (112/225)·log2(112/225)` bits where whole (1e-12 absolute); localStdDev `sqrt(p·(1 − p))` with p = 113/225 where the centre pixel is a one (its parity has 113 cells of the 225) and p = 112/225 where it is a zero; assert both.
  - `PixelTexture.NaNIsNotASample`: Float32 flat 5 with a NaN at one pixel, `range(0, 10)`: entropy 0 and localStdDev 0 in every window (the NaN is left out); a 3×3 scene entirely NaN, `windowPx(3)`: both planes NaN at every pixel.
- [ ] **Step 2: Run** `./run-tests.sh -R 'PixelTexture'` — expected: the test binary fails to build (no header) or every test fails.
- [ ] **Step 3: Implement** the header, the parameter class, parsing (`features` words to the canonical plan; share `splitList`-style parsing), the factory and catalog entry, registry wiring, the header check; `apply()` for the entropy and localStdDev families only (the Haralick and LBP planes may be written as NaN in this task): per tile, quantise the halo'd block into a level byte per pixel (`kNoLevel` for NaN; type range or the given range), compute the per-tile shift (mean of the non-NaN samples of the block, 0 when none), and per output row slide a level histogram and shifted sums across the clipped window (enter a column, leave a column), writing Float through `detail::writeFloatResult` or direct Float32/Float64 stores.
- [ ] **Step 4: Run** `./run-tests.sh -R 'PixelTexture|Registry'` — expected: all pass.
- [ ] **Step 5: Commit** by the listed paths — "feat: pixel.texture: parameters, canonical planes, entropy and local standard deviation planes".

---

### Task 3: Haralick planes

**Files:**
- Modify: `src/algorithm/pixel/texture.cpp`, `tests/algorithm/test_pixel_texture.cpp`

- [ ] **Step 1: Write the failing tests:**
  - `PixelTexture.ACheckerboardAveragesTheFourDirections`: `(x + y) % 2` Float32, `range(0, 1)`, `levels(8)`, `features("haralick")`, `windowPx(15)`, at a pixel whose window is whole: contrast 24.5, angularSecondMoment 0.5, entropy 1, inverseDifferenceMoment 0.51, correlation 0, sumAverage 7, variance 12.25, sumVariance 24.5, sumEntropy 0.5, differenceVariance 0, differenceEntropy 0, informationMeasure1 −1, informationMeasure2 `sqrt(1 − exp(−2))` (1e-12 absolute; the same figures as `MeasureTexture.ACheckerboardAveragesTheFourDirections`, because every direction's matrix is the same as on the object).
  - `PixelTexture.AFlatWindowLeavesTheUndefinedStatisticsNaN`: flat UInt8, `features("haralick")`: contrast 0, inverseDifferenceMoment 1, angularSecondMoment 1, entropy 0, correlation NaN, informationMeasure1 NaN (the set `MeasureTexture.AUniformObjectLeavesTheUndefinedStatisticsOut` leaves out).
  - `PixelTexture.TwoDistancesGiveTwoPlaneSets`: `distancesPx("1,2")` on the checkerboard: contrast at d2 is 0 for the axial offsets and 0 on the diagonals too (same parity) → plane `haralick.2.contrast` 0, `haralick.1.contrast` 24.5.
  - `PixelTexture.TheLargestDistanceStillPairs`: `windowPx(5)`, `distancesPx("4")`, `features("haralick.contrast")` on a Float32 scene of value `x % 8` with `range(0, 8)`, `levels(8)` (so the level is `x % 8` exactly): in a whole window the (4,0) offset pairs column 0 with column 4 (five pairs, level difference 4 even across the wrap), (0,4) pairs equal levels (five pairs, difference 0), (4,4) and (−4,4) one corner pair each (difference 4): contrast = (16 + 0 + 16 + 16) / 4 = 12 at every pixel whose window is whole.
  - `PixelTexture.APairWithANaNEndIsNotCounted`: a NaN column in a flat scene: contrast stays 0 and the matrices still sum to 1 where any pair remains.
- [ ] **Step 2: Run** `./run-tests.sh -R 'PixelTexture'` — expected: the new tests fail (NaN planes).
- [ ] **Step 3: Implement** the sliding co-occurrence: per offset a `levels²` count matrix over the current window; entering column adds every pair that has one end in it and the other inside the window, leaving column removes them (careful with pairs whose two ends are both in the entering or leaving column for the vertical offset: count each pair once per (p, q) unordered and add both orders); normalise into the probability buffer and call `tk::statisticsOf`; average per statistic over directions where finite. Respect the clipped window at the level edge.
- [ ] **Step 4: Run** `./run-tests.sh -R 'PixelTexture'` — expected: all pass.
- [ ] **Step 5: Commit** — "feat: pixel.texture: the Haralick planes from sliding co-occurrence matrices".

---

### Task 4: LBP planes and agreement with `measure.texture`

**Files:**
- Modify: `src/algorithm/pixel/texture.cpp`, `tests/algorithm/test_pixel_texture.cpp`

- [ ] **Step 1: Write the failing tests:**
  - `PixelTexture.AFlatWindowIsAllBinEight`: flat, `features("lbp")`: lbp.8 = 1, others 0.
  - `PixelTexture.ABrightPixelMakesOneBinZeroCentre`: flat 0 with one pixel 1 (Float32, `range(0, 1)`), `windowPx(5)`: at the bright pixel, lbp.0 = 1/9 and lbp.8 = 8/9; at a pixel three columns away (the bright one is in the window but outside the inner 3×3 centres) lbp.8 = 1.
  - `PixelTexture.AgreesWithMeasureTextureOnASquareObject`: Float32 pattern `((x · 7 + y · 3) % 5)` with `range(0, 4)`, `levels(8)`, `distancesPx("1,2")`, `windowPx(9)`, all families on both operations; a 9×9 object at (10, 12) measured by `measure.texture` (`objects` bound as in `test_measure_texture.cpp`'s `measure` helper, `rangeMin`/`rangeMax` the same); the plane value at the object's centre (14, 16) equals each recorded figure (1e-9 relative, 1e-12 absolute; localStdDev 1e-7·range) and is NaN exactly where the measurement is left out.
- [ ] **Step 2: Run** — expected: the new tests fail.
- [ ] **Step 3: Implement** the per-tile pattern bin byte (255 when any of the eight neighbours is outside the halo'd block's level part or NaN, else `tk::kBinOfPattern[pattern]`), and the sliding ten-bin histogram over the window's inner `(windowPx − 2)²` centres, clipped at the level edge: a centre counts only when its eight neighbours lie inside the clipped window (so at the edge the inner square shrinks with the window). Fractions over counted centres; all NaN when none.
- [ ] **Step 4: Run** `./run-tests.sh -R 'PixelTexture|MeasureTexture'` — expected: all pass.
- [ ] **Step 5: Commit** — "feat: pixel.texture: the LBP planes; the planes agree with measure.texture on a square object".

---

### Task 5: Reference, invariance, edges, infinities, working set

**Files:**
- Modify: `tests/algorithm/test_pixel_texture.cpp`, `tests/algorithm/test_working_set_pixel.cpp`, `src/algorithm/pixel/texture.cpp` (the working-set constants only)

- [ ] **Step 1: Write the failing tests:**
  - `PixelTexture.MatchesAPerPixelBruteForceReference`: a 48×40 Float32 scene, value `sin(x · 0.37) · 3 + cos(y · 0.21) · 2 + (x · y) % 7` with a 6×5 NaN patch at (20, 8); `range(−5, 12)`; all families; for each of `{levels 8, windowPx 5, distancesPx "1,2"}` and `{levels 22, windowPx 9, distancesPx "1,3,5"}`: a test-local reference that, per pixel, gathers the clipped window by brute force, builds each offset's matrix by enumerating pairs, the centres' patterns, the level histogram and the exact two-pass standard deviation, and uses `tk::statisticsOf` only for the matrix → statistics step (the formulas are already proven against a brute force in `test_measure_texture.cpp`; this test proves the windowing and sliding). Tolerances 1e-9 relative / 1e-12 absolute; localStdDev 1e-7 · 17; NaN must match NaN. Also a UInt8 version of the same pattern scaled into 0..255 with the default range.
  - `PixelTexture.InvariantAtThreeTileSizes`: the Float32 scene above at tile sizes 16, 37, 256 with 4 workers: every plane bit-identical across sizes except localStdDev within 1e-7 relative (the shift differs per tile).
  - `PixelTexture.ALevelSmallerThanTheWindowIsStillValued`: a 5×5 ramp, `windowPx(15)`: every pixel has the whole level as its window: entropy and localStdDev identical at all 25 pixels and equal to the whole-image figures; LBP centres are the inner 3×3.
  - `PixelTexture.AnAllNaNWindowIsNaNEverywhere` (move the 3×3 case here from Task 2 if written there).
  - `PixelTexture.InfinityIsASample`: Float32 flat 1 with one +inf, `range(0, 2)`, `windowPx(5)`: windows holding the inf have entropy > 0 (the inf lands in level 7), lbp sees it (the inf pixel is bin 0), localStdDev NaN; windows without it unchanged.
  - In `test_working_set_pixel.cpp`: `WorkingSetPixel.TextureBoundedOnThePattern` — `expectApplyBounded` for defaults on UInt8, and for `{levels 64, windowPx 63, distancesPx "1,2,4,8,16,32,62"}`, `features("haralick,lbp,entropy,localStdDev")` on Float32 with a range.
- [ ] **Step 2: Run** — expected: the working-set test fails (constants 0) and any sliding bug shows against the reference.
- [ ] **Step 3: Set** `workingSetBytesPerLevelPixel()` to 8 and `workingSetBytesPerTile()` to `32·D·L² + 416·D + 8·(L + 10) + 1024`; fix what the reference finds.
- [ ] **Step 4: Run** `./run-tests.sh -R 'PixelTexture|WorkingSetPixel'` — expected: all pass.
- [ ] **Step 5: Commit** — "test: pixel.texture: per-pixel reference, tile invariance, edges and infinities; working set declared and metered".

---

### Task 6: Workspace stage test and documents

**Files:**
- Modify: `tests/workspace/test_measure_stage.cpp` (or a new `tests/workspace/test_texture_stage.cpp` listed in `tests/workspace/CMakeLists.txt`), `docs/requirements.md`, `docs/superpowers/specs/sds/06-algorithm.md`, `docs/superpowers/specs/sds/08-class-diagrams.md`, `docs/traceability.md`, `README.md`, `docs/project.md`, `docs/roadmap-mcp.md`, `docs/algorithms/texture.md`, the design (`## As built`)
- Create: `docs/algorithms/texture-planes.md`

- [ ] **Step 1: Write the failing test** `TextureStage.ADefaultTextureRasterIsStoredAndReadBack`: over the nucleus fixture the existing measure-stage tests use, a tile stage whose pipeline is `pixel.colour_convert` (Rgb → Grey) then `pixel.texture` with defaults, `writesRaster` a raster declared `RasterDeclaration("texture", DataType::Float32, 6)`; run it; `writtenAtLevel` is 0; fill a tile through `sourceFor(raster)->fillTile(view)` as `test_object_density.cpp:510-515` does and check at a background pixel far from any disc: plane 0 (contrast) 0, plane 1 (IDM) 1, plane 2 (ASM) 1, planes 3 and 4 (entropies) 0, plane 5 (std) 0; at a disc's edge pixel contrast > 0.
- [ ] **Step 2: Run** the workspace test — expected: fails (no raster / wrong values) until the stage is wired as written; pass once it is (no code change expected: this proves the existing store path carries six planes).
- [ ] **Step 3: Documents.** `docs/algorithms/texture-planes.md` (purpose; the stage with a C++ and a JSON example; quantisation and the fixed-range rule; the four families at a pixel, with the clipped window and the inner centres; the canonical order table; cost and limits incl. the levels² term and large windows; the tests table). `texture.md` gains a "See also" line. Requirements → 0.40: "Changes in 0.40 — UR-SEG-20 added, texture planes ..."; UR-SEG-20 (Should) after UR-SEG-19: "A stage shall be able to compute texture planes ... at every pixel of the analysis level, tile-invariant, over a fixed quantisation range ..."; the catalog open-question row amended ("thirty-eight operations; UR-SEG-20 is answered by `pixel.texture`"). SDS 06: §6.2 rows for `pixel.texture`'s parameters, the working-set table row (8 per halo'd pixel; the per-tile formula), an entry beside `measure.texture`'s with the header comment, §6.10 thirty-eight. SDS 08: the class in the pixel diagram. Traceability: UR-SEG-20 rows for `test_pixel_texture.cpp`, `test_working_set_pixel.cpp`, the workspace test. README: the texture line mentions the planes. project.md: the catalog count. Roadmap 3.1: "Done (library; bindings follow)". Design As built: anything that differed.
- [ ] **Step 4: Run** `./run-tests.sh -R 'TextureStage|MeasureStage|PixelTexture'` — expected: all pass.
- [ ] **Step 5: Commit** by paths — "docs: pixel.texture: algorithm page, SDS, requirements 0.40 UR-SEG-20, traceability, roadmap 3.1; the stored-raster stage test".
