# Blob seeding Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Two catalog operations, `pixel.blob_response` (scale-normalised Laplacian of Gaussian over scales, the maximum and its scale) and `segment.local_maxima` (one one-pixel object per suppressed local maximum above a floor), exact at any tile size, so that nucleus seeds can come from intensity structure and reach `segment.watershed` through a seed layer bound as an `ObjectAnchor` raster.

**Architecture:** Task 1 gives `detail::SeparableFilter` a centre-subtracting pass so a zero-sum derivative kernel yields exactly 0 on a constant row. Task 2 builds the response operation on it: per scale two separable passes summed, the running maximum and its sigma kept per pixel, two output planes. Task 3 builds the local-maxima segmenter with its own strict detector (the watershed's rule, zeros included) emitting whole one-pixel objects and an Int32 label plane. Task 4 proves the chain: a seed stage's objects bound as anchors drive the watershed and separate what distance seeding merges; it also closes the documentation.

**Tech Stack:** C++17, MSVC Release via `./build.sh`, GoogleTest via `./run-tests.sh [-R <regex>]` (Git Bash), the module's own separable filter (no OpenCV on the new paths).

**Spec:** `docs/superpowers/specs/2026-12-29-blob-seeding-design.md` (approved 2026-12-29, builder-check calls in its §10). SDS 05 §5.1 (operation contract), SDS 06 §6.2 (naming and parameter conventions), §6.7 (segmenters), "Watershed, exactly" (the marker rule).

## Global Constraints

- Branch `feat/blob-seeding` from `main` (1c384e9 + this plan's commit). Public API is added, never renamed or reordered. Public headers carry no `std::string`/`std::optional` in signatures; parameter structs are pimpl with a `detail::...ParametersAccess` friend, as `ConnectedComponentsParameters` (segment.hpp). Every new public declaration has a Doxygen comment with `@par Requirements` naming its UR.
- Build `./build.sh` (Release); tests `./run-tests.sh -R <regex>` for a subset, `./run-tests.sh` for the suite (2151 tests on a118b18, 100 %). The working-set meters are a separate executable, `slideio_processor_working_set_tests` (`build/bin/Release/`); run it after adding a meter test. One build or test run at a time on the host. CI compiles GCC/Clang with `-Werror`: no unused parameters, sign comparisons, shadowing or partly initialised aggregates.
- Catalog conventions (SDS 06 §6.2): name `category.operation`; the typed factory fills the same complete bag as the name path; an unknown key or wrong type throws `InvalidArgumentError` naming the operation and the key, never the value; enumerations stored as spellings. Register in `src/algorithm/registry.cpp` with a factory in `src/algorithm/detail/builtin_operations.hpp` / `builtin_factory.cpp`, declared with `ParameterDescriptor`s so the declarations oracle and `Registry.EveryBuiltinIsConformant` pass without changes to them.
- Tile invariance is a requirement, not a goal: every pixel's result depends only on the halo'd context; every operation test runs tiled against one tile at three tile sizes.
- Documentation moves with the code in the same task (SDS 06 table rows and sections, `docs/requirements.md`, `docs/traceability.md`, the algorithm note, the roadmap), as each task lists.
- Commit by explicit paths; never stage `build.log`, `tmp/`, `docs/algorithms/tissue-detection.md` or anything else untracked that is not the task's; never push or merge.

## Review Focus

1. A constant plane gives exactly 0.0f at every interior pixel of the response, whatever the constant and the input type (Task 2 `ConstantPlaneIsExactlyZero`).
2. A maximum lying on a tile boundary is emitted once, by the tile owning the pixel, and never reaches the seam merger (Task 3 `TilingInvariantAtThreeSizes` with a seed at x = 64).
3. A seed outside the watershed's foreground is ignored; a foreground object with no seed is dropped under `"Drop"` and counted, and fails the run under `"Fail"` (Task 4 `UnseededAreaDroppedAndCounted`).
4. `scales` 1 with unequal sigmas, `sigmaMaxPx` below `sigmaMinPx`, and a kernel over 1025 samples are refused naming the key (Task 2 `Refusals`).
5. An `Int64` or `UInt64` input is refused by `supportedTypes()` before any arithmetic (Task 2 `Refusals`, through the pipeline's type check).

---

### Task 1: A centre-subtracting pass in `detail::SeparableFilter`

**Files:**
- Modify: `src/algorithm/detail/separable.hpp`, `src/algorithm/detail/separable.cpp`.
- Test: `tests/algorithm/test_separable.cpp` (new; add to `tests/algorithm/CMakeLists.txt` beside `test_gaussian_blur.cpp`).

**Interfaces:**
- Produces: `enum class PassMode { Plain, CentreSubtracting };` in `detail`, and the constructor `SeparableFilter(std::vector<double> horizontal, std::vector<double> vertical, PassMode horizontalMode = PassMode::Plain, PassMode verticalMode = PassMode::Plain)`. A `CentreSubtracting` pass computes `Σ_i k_i (v_{i} − v_centre)` instead of `Σ_i k_i v_i`: with a kernel summing to zero on paper it is the same sum on paper, but a row (or column) of equal values gives exactly 0.0 in floating point. The existing two-argument constructor keeps its meaning. `workingSetBytesPerPixel()` and `kWorkingSetBlocks` are unchanged (the mode changes arithmetic, not storage).

- [ ] **Step 1: Write the failing tests** in `tests/algorithm/test_separable.cpp`:

```cpp
TEST(SeparableFilter, CentreSubtractingPassIsExactlyZeroOnAConstant)   // kernel {1, -2, 1} horizontal CentreSubtracting, {0.25, 0.5, 0.25} vertical Plain; a 40 x 30 Float32 plane of 123.456f: every output double == 0.0 exactly; then the modes swapped (vertical subtracting over a Plain horizontal Gaussian of a constant): also exactly 0.0
TEST(SeparableFilter, CentreSubtractingEqualsPlainUpToRounding)        // a pseudo-random plane; the two modes agree within 1e-9 relative at every pixel for the kernel {1, -2, 1} (which sums to zero)
TEST(SeparableFilter, DefaultModeIsPlain)                               // the two-argument constructor equals the four-argument one with Plain, bit for bit
```
Build the input with `ts::makeSyntheticScene` and a `BlockView` as `test_gaussian_blur.cpp` does for direct `apply` calls (copy its helper).

- [ ] **Step 2: Run them to verify they fail** — `./build.sh && ./run-tests.sh -R SeparableFilter`. Expected: compile error on `PassMode`.
- [ ] **Step 3: Implement** the mode in both passes of `apply` (the horizontal pass over the row of samples, the vertical pass over the ring of row sums), subtracting the centre sample before weighting. Keep the plain path's arithmetic bit-identical.
- [ ] **Step 4: Build and run** — `./build.sh && ./run-tests.sh -R "SeparableFilter|GaussianBlur|Derivatives"`. Expected: all pass (the existing filters are untouched).
- [ ] **Step 5: Commit**

```bash
git add src/algorithm/detail/separable.hpp src/algorithm/detail/separable.cpp tests/algorithm/test_separable.cpp tests/algorithm/CMakeLists.txt
git commit -m "feat(algorithm): SeparableFilter gains a centre-subtracting pass, exactly zero on a constant"
```

### Task 2: `pixel.blob_response`

**Files:**
- Create: `src/algorithm/pixel/blob_response.cpp`, `tests/algorithm/test_blob_response.cpp`.
- Modify: `include/slideio/processor/algorithm/pixel/filter.hpp` (after `makeLaplacian` ~377), `src/algorithm/detail/builtin_operations.hpp` (~45), `src/algorithm/detail/builtin_factory.cpp`, `src/algorithm/registry.cpp` (~73), `src/algorithm/CMakeLists.txt` (~34), `tests/algorithm/CMakeLists.txt`, `tests/algorithm/test_working_set_filter.cpp` (new TEST), `tests/algorithm/support/builtin_names.hpp` (if it lists names), `docs/superpowers/specs/sds/06-algorithm.md` (§6.2 rows after `pixel.laplacian`'s; §6.4 new section "Blob response" after "Distance weight" ~833; the working-set table ~306 row), `docs/requirements.md` (a **Changes in 0.31** paragraph at the top naming UR-PIX-13 and UR-SEG-15 and the design; **UR-PIX-13 (Must)** after UR-PIX-12 ~693 in the UR-SEG-14 style with *Acceptance* naming the tests), `docs/traceability.md` (a `UR-PIX-13` row and the algorithm paragraph's filter list).

**Interfaces:**
- Consumes: Task 1's `SeparableFilter(h, v, hMode, vMode)`; `detail::floatFilterTypes()`, `detail::floatFilterOutputType()`, `detail::writeDoubles` (separable.hpp, as `gaussian_blur.cpp` uses them); the Gaussian kernel builder in `gaussian_blur.cpp` (move `gaussianKernel` and `checkedKernelSize` to a shared detail header if they are file-local; the builder's choice).
- Produces, in `filter.hpp`:

```cpp
enum class BlobPolarity : int32_t { Bright, Dark };   // spellings "Bright", "Dark"
/// pixel.blob_response — Joint; reads plane 0; two output planes (the response, the
/// scale); halo ceil(3 * sigmaMaxPx); types floatFilterTypes(); Float32 out, Float64 for Float64 in.
SLIDEIO_PROCESSOR_ENGINE_EXPORTS OperationPtr makeBlobResponse(double sigmaMinPx, double sigmaMaxPx, int32_t scales, BlobPolarity polarity);
```
  Keys and ranges exactly as the design §4.1 table: `sigmaMinPx` double 2.0 (finite, ≥ 0.5), `sigmaMaxPx` double 2.0 (finite, ≥ `sigmaMinPx`, equal when `scales` is 1), `scales` int 1 (1..16), `polarity` string `"Bright"`. Kernel per σ: `2 ceil(3σ) + 1` samples, refused over 1025; Gaussian `exp(-d²/2σ²)` normalised to sum 1; second derivative: the sampled analytic `(d² − σ²)/σ⁴ · exp(-d²/2σ²)` scaled by the same normaliser, then its sum subtracted from the centre tap; the derivative pass `CentreSubtracting`. Per σ: `σ² · (g'' ⊗ g + g ⊗ g'')`, `"Bright"` negates. Output plane 0: max over σ (the running maximum in double, written as the output type); plane 1: the σ attaining it, the smallest on a tie. Both output planes carry plane 0's source channel. Working set: declared per halo'd pixel as the filter's figure plus 12 (the running maximum and its scale), per tile as the filters do; the meter bounds it.

- [ ] **Step 1: Write the failing tests** in `tests/algorithm/test_blob_response.cpp`:

```cpp
TEST(BlobResponse, FactoryEqualsNamePath)        // makeBlobResponse(2.0, 4.0, 3, BlobPolarity::Bright) vs catalog create with the same bag; parameters() complete with defaults for a partial bag
TEST(BlobResponse, Refusals)                     // sigmaMinPx 0.4; sigmaMaxPx 1.9 below min 2.0; scales 0 and 17; scales 1 with 2.0/3.0; sigma 171 (kernel > 1025); polarity "Up"; each InvalidArgumentError whose message names "pixel.blob_response" and the key; Int64 input refused through the pipeline's type check
TEST(BlobResponse, ConstantPlaneIsExactlyZero)   // 200 x 150 planes of 77.0 as UInt8, UInt16, Float32; scales {2, 4}: every interior pixel (at least ceil(3*4) = 12 from the edge) of plane 0 is exactly 0.0f; plane 1 is 2.0f there (the smallest scale wins a tie)
TEST(BlobResponse, GaussianBlobPeaksAtItsOwnScale) // I = 100 exp(-r²/18) (s = 3) on 0 background, 128 x 128, scales 1.5, 2.12, 3, 4.24, 6 (sigmaMin 1.5, sigmaMax 6, scales 5): plane 0 at the centre within 3 % of 50 (= A/2), plane 1 == 3 there; with Dark polarity the centre is within 3 % of -50
TEST(BlobResponse, DiscPeaksNearRadiusOverRootTwo) // a disc of radius 8, value 100: scales 3, 4.24, 6, 8.49 (sigmaMin 3, sigmaMax 8.49, scales 4): plane 1 at the centre == 6 (R/√2 = 5.66, nearest 6); plane 0 there positive and the largest of the disc
TEST(BlobResponse, TiledEqualsSingleTile)        // the Derivatives.TiledEqualsSingleTile pattern with makeBlobResponse(1.5, 6.0, 4, Bright): both planes bit-identical at tiles 64, 100, 257
```
and in `test_working_set_filter.cpp`: `TEST(WorkingSetFilter, BlobResponseDeclarationBoundsTheMeasuredPeak)` for the default, `(0.5, 0.5, 1)`, `(2, 8, 4)` and `(100, 170, 2)`, each type of `floatFilterTypes()`.

- [ ] **Step 2: Run them to verify they fail** — compile error on `makeBlobResponse`.
- [ ] **Step 3: Implement** the operation, register it, declare its descriptors, write the SDS rows and section, UR-PIX-13 and the changes paragraph, the traceability row.
- [ ] **Step 4: Build, run the suite and the meters** — `./build.sh && ./run-tests.sh && build/bin/Release/slideio_processor_working_set_tests.exe --gtest_filter='WorkingSetFilter.*'`. Expected: all pass; `Registry.*` and `DeclarationsOracle.*` pass with the new operation.
- [ ] **Step 5: Commit**

```bash
git add src/algorithm/pixel/blob_response.cpp include/slideio/processor/algorithm/pixel/filter.hpp src/algorithm/detail/builtin_operations.hpp src/algorithm/detail/builtin_factory.cpp src/algorithm/registry.cpp src/algorithm/CMakeLists.txt tests/algorithm/test_blob_response.cpp tests/algorithm/test_working_set_filter.cpp tests/algorithm/CMakeLists.txt docs/superpowers/specs/sds/06-algorithm.md docs/requirements.md docs/traceability.md
git commit -m "feat(algorithm): pixel.blob_response, the scale-normalised LoG over scales with the winning scale as a second plane"
```
(add `tests/algorithm/support/builtin_names.hpp` and any shared kernel header if touched)

### Task 3: `segment.local_maxima`

**Files:**
- Create: `src/algorithm/segment/local_maxima.cpp`, `tests/algorithm/test_local_maxima.cpp`.
- Modify: `include/slideio/processor/algorithm/segment/segment.hpp` (forward `detail::LocalMaximaParametersAccess` ~38; the struct and factory after `ConnectedComponentsParameters`), `src/algorithm/detail/builtin_operations.hpp`, `builtin_factory.cpp`, `registry.cpp` (~91), `src/algorithm/CMakeLists.txt` (~46), `tests/algorithm/CMakeLists.txt`, `tests/algorithm/test_working_set_segment.cpp` (new TEST), `tests/algorithm/support/builtin_names.hpp` (if applicable), SDS 06 (§6.2 rows after `segment.connected_components`'s; §6.7 "The seven operations" → "The eight operations" with a `segment.local_maxima` paragraph after `segment.connected_components`'s and a section "Local maxima, exactly" before "Watershed, and why it is tileable after all"; the segmenters' working-set table row), `docs/requirements.md` (**UR-SEG-15 (Must)** after UR-SEG-14 ~975; the 0.31 paragraph already names it), `docs/traceability.md` (a `UR-SEG-15` row; the segmenters list in the algorithm paragraph).

**Interfaces:**
- Consumes: `detail::MeasurementSelection`, the finishing plan (`detail/measurement_finish.hpp`), `detail::emitWholeRegions` or a direct emission (`detail/region_emit.hpp`), `detail::measuredPlanes` and the `targetLayer` helpers as `connected_components.cpp` uses them.
- Produces, in `segment.hpp`:

```cpp
class SLIDEIO_PROCESSOR_ENGINE_EXPORTS LocalMaximaParameters {   // pimpl, copyable, movable, as ConnectedComponentsParameters
public:
    LocalMaximaParameters& minimumDistancePx(int32_t);               // default 5; 1..4096
    LocalMaximaParameters& minimumValue(double);                     // default 0.0; finite
    LocalMaximaParameters& measurements(const MeasurementSelection&);// default MeasurementSelection::geometryOnly()
    LocalMaximaParameters& targetLayer(const char*);                 // default ""
};
/// segment.local_maxima — Joint; plane 0 the response, up to kMaxMeasuredPlanes more measured;
/// halo minimumDistancePx; every type the segmenters take; one Int32 plane out; writes objects.
SLIDEIO_PROCESSOR_ENGINE_EXPORTS OperationPtr makeLocalMaxima(const LocalMaximaParameters&);
```
  The rule (design §4.2): a pixel is a maximum when its value is above `minimumValue` and it comes before every other pixel within the Chebyshev window of `minimumDistancePx`: greater, or equal and above, or equal on the same row and to the left. No mask is read; zeros are ordinary values; NaN never wins or suppresses; comparisons in double. Output: one `Int32` plane, a distinct label per maximum of the tile and 0 elsewhere. Objects: the one-pixel square of the level pixel in level-0 coordinates, emitted whole by the owning tile; measurements per the selection; `PlaneMean` (opt-in) records the planes' values at the pixel as `plane.<i>.mean`. `producesObjects()` true, `objectsAreEightConnected()` false (irrelevant for one pixel), `finishObject` through the shared plan.

- [ ] **Step 1: Write the failing tests** in `tests/algorithm/test_local_maxima.cpp` (use `ts::applyDirectObjects` / `ts::runEagerObjects` as `test_connected_components.cpp` does):

```cpp
TEST(LocalMaxima, FactoryEqualsNamePath)
TEST(LocalMaxima, Refusals)                       // minimumDistancePx 0 and 4097; minimumValue NaN; null targetLayer; an unknown key; each naming "segment.local_maxima" and the key
TEST(LocalMaxima, PlateauGivesTopmostThenLeftmost) // a 3 x 3 plateau of 9.0 on 0 background: one object, anchored at the plateau's top-left pixel
TEST(LocalMaxima, FloorAndSuppression)            // peaks 5.0 at (10,10) and 3.0 at (10,13) with minimumDistancePx 5: one object (the 3.0 is suppressed); minimumValue 5.0: none (strict); minimumValue 4.0 with the 5.0 peak 3 px from a 3.0 pixel and a 2.0 pixel beside that: the 3.0 pixel suppresses the 2.0 and is itself not emitted
TEST(LocalMaxima, NaNNeverWinsOrSuppresses)       // a NaN next to a 1.0 peak: the peak is emitted; an isolated NaN: nothing
TEST(LocalMaxima, ZeroIsAnOrdinaryValue)          // a plane of -1.0 with one 0.0 pixel and minimumValue -0.5: one object there
TEST(LocalMaxima, OnePixelObjectsWithPlaneMeans)  // measurements "Area,Centroid,PlaneMean": area == 1 level pixel in level-0 units, centroid the pixel centre, plane.0.mean == the peak, plane.1.mean == the second plane's value there
TEST(LocalMaxima, RestrictedRunEmitsTheInsideSeeds) // a restriction rect: the seeds equal the unrestricted ones inside it; a peak 2 px outside whose window covers an inside pixel still suppresses it
TEST(LocalMaxima, TilingInvariantAtThreeSizes)    // 300 x 260 pseudo-random plane with planted peaks, one at x = 64 and one at y = 100; tiles 64, 100, 257: objects identical (expectSameObjects) to one tile; the counters show no seam fragments
```
and in `test_working_set_segment.cpp`: `TEST(WorkingSetSegment, LocalMaximaDeclarationBoundsTheMeasuredPeak)` on a dense checkerboard of peaks (every other pixel, `minimumDistancePx` 1) and a sparse plane, with `PlaneMean` over three planes.

- [ ] **Step 2: Run them to verify they fail** — compile error on `LocalMaximaParameters`.
- [ ] **Step 3: Implement**, register, declare; write the SDS paragraphs and section, UR-SEG-15, traceability.
- [ ] **Step 4: Build, run the suite and the meters** — `./build.sh && ./run-tests.sh && build/bin/Release/slideio_processor_working_set_tests.exe --gtest_filter='WorkingSetSegment.*'`. Expected: all pass.
- [ ] **Step 5: Commit**

```bash
git add src/algorithm/segment/local_maxima.cpp include/slideio/processor/algorithm/segment/segment.hpp src/algorithm/detail/builtin_operations.hpp src/algorithm/detail/builtin_factory.cpp src/algorithm/registry.cpp src/algorithm/CMakeLists.txt tests/algorithm/test_local_maxima.cpp tests/algorithm/test_working_set_segment.cpp tests/algorithm/CMakeLists.txt docs/superpowers/specs/sds/06-algorithm.md docs/requirements.md docs/traceability.md
git commit -m "feat(algorithm): segment.local_maxima, one-pixel objects at the suppressed maxima above a floor"
```

### Task 4: Seeds drive the watershed; the catalog and documentation close

> **Amended 2026-12-29 during execution.** The nuclei stage floods the masked
> intensity (design §4.3 as amended), not the distance transform: over the
> distance transform two seeds in one convex clump split it 604 to 9. The chain
> test binds two rasters, `mask` (`Membership`) and `seeds` (`ObjectAnchor`),
> and the nuclei chain is `pixel.math` Multiply by `mask` then the watershed.

**Files:**
- Modify: `tests/algorithm/test_nuclei_chain.cpp` (two new tests), `docs/superpowers/specs/sds/06-algorithm.md` (§6.10: "thirty-six", the sentence that grows the count: "Requirements 0.31 added UR-PIX-13 and UR-SEG-15 and with them `pixel.blob_response` and `segment.local_maxima`, which makes it thirty-six."), `docs/superpowers/specs/sds/08-class-diagrams.md` (both operations in the catalog diagram where `pixel.laplacian` and `segment.connected_components` appear), `docs/traceability.md` (the two chain tests on the UR-SEG-15 row; "thirty-six" in the algorithm paragraph), `docs/roadmap-mcp.md` (row 1.2: `*Done (library: \`pixel.blob_response\`, \`segment.local_maxima\`; example in the bindings' blob-seeding plan).*` prefix, as row 1.1 is written), `docs/superpowers/specs/2026-12-29-blob-seeding-design.md` (a one-line "as built" note under §7 if any fixture value changed).
- Create: `docs/algorithms/nucleus-seeding.md` in the style of `docs/algorithms/cell-expansion.md` (header table: operation names, implementations, public API, requirements UR-PIX-13 and UR-SEG-15; sections: the response and the σ = R/√2 rule, the detector's rule, how the seeds reach the watershed, why both are tile-invariant, the example's sizing rules from the design §5).

**Interfaces:**
- Consumes: Tasks 2 and 3; `ts::runEagerObjects`, `ts::AnchorSource`, `ts::runWithAnchors` / `ts::runEagerCounted` (harness.hpp ~110-140); `WatershedParameters().markers(WatershedMarkers::AuxiliaryRaster).auxiliaryName("anchors").unreachedForeground(...)`; `makeDistanceTransform`, `makeThresholdFixed`.

- [ ] **Step 1: Write the failing tests** in `test_nuclei_chain.cpp`:

```cpp
// Fixture: 160 x 120 Float32 scene. A disc of radius 14 centred (50, 60) with value 100 (the plateau), plus two
// Gaussian domes 100 * exp(-r² / 18) (s = 3) centred (44, 60) and (56, 60); background 0. A second disc of radius 10
// centred (120, 60), value 100, no dome. Threshold fixed at 50 makes the mask the two discs exactly.
TEST(NucleiChain, BlobSeedsSeparateWhatDistanceSeedingMerges) {
    // Distance seeding (threshold -> distance transform cap 16 -> watershed LocalMaxima, minimumMarkerDistancePx 5,
    // maximumMarkerSpacingPx 32): exactly 2 objects (one per disc); the first disc is one object of the disc's area.
    // Blob seeding: seeds chain = makeBlobResponse(2.0, 4.0, 3, Bright) -> makeLocalMaxima(minimumDistancePx 5,
    // minimumValue 40, measurements "Area,Centroid,PlaneMean") over the same scene: exactly 2 seeds, anchored within
    // 1 px of (44, 60) and (56, 60), plane.1.mean within 0.01 of 2.828 (the middle scale); the second disc has none
    // (its edge response is below 40).
    // An AnchorSource mapping each seed's pixel to a distinct value and -1 elsewhere; the nuclei chain = threshold ->
    // distance transform -> watershed AuxiliaryRaster "anchors", unreachedForeground Drop: exactly 2 objects, both
    // inside the first disc, areas summing to the first disc's pixel count, split at x = 50 (+-1 px: each object's
    // centroid x within 1 of 46.x and 53.x respectively), at tiles 128, 60 and 37 with identical objects.
}
TEST(NucleiChain, UnseededAreaDroppedAndCounted) {
    // Same fixture and seeds; Drop: the dropped-pixel counter equals the second disc's pixel count (the mask pixels
    // of the disc, counted by brute force); Fail: the run throws naming "segment.watershed" and the disc's pixel.
}
```

- [ ] **Step 2: Run them to verify they fail** — the blob chain yields 1 object before any seed plumbing exists? No: Tasks 2 and 3 exist; the tests fail only if the fixture values are wrong. Run `./run-tests.sh -R NucleiChain` and expect them to pass on first run; if they fail, the plan's fixture values are the first suspect (adjust the dome spacing or the floor, record the change in the design's §7 note, not the rule).
- [ ] **Step 3: Write the docs** listed above.
- [ ] **Step 4: Build and run the full suite** — `./build.sh && ./run-tests.sh`. Expected: all pass.
- [ ] **Step 5: Commit**

```bash
git add tests/algorithm/test_nuclei_chain.cpp docs/superpowers/specs/sds/06-algorithm.md docs/superpowers/specs/sds/08-class-diagrams.md docs/traceability.md docs/roadmap-mcp.md docs/algorithms/nucleus-seeding.md docs/superpowers/specs/2026-12-29-blob-seeding-design.md
git commit -m "test(algorithm): blob seeds through an anchor raster separate what distance seeding merges; catalog at thirty-six; nucleus seeding note"
```

### After the merge (bindings repo, a separate plan)

Pin the new library main; `--seeds {distance,blob}` in `examples/nucleus_segmentation.py` with the design §5 sizing and `--seed-floor`; README catalog rows for both operations; tests on the synthetic slide.
