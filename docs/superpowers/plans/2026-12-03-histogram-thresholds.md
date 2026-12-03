# Multi-class Otsu and Percentile Thresholds Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Add `pixel.threshold_multi_otsu` and `pixel.threshold_percentile` to slideio-processor, then let `examples/nucleus_segmentation.py` in slideio-processor-python pick any of five threshold methods. Brightfield mode defaults to 3-class Otsu.

**Architecture:**
- The histogram machinery of `pixel.threshold_otsu` moves into a shared internal base class: per-channel 64-bit histograms, masked accumulation, `combine`, bin shapes and the output pass.
- Each of the three operations only supplies the rule that picks the threshold bin from a finished histogram.
- 2-class multi-Otsu calls Otsu's own rule. 3 to 5 classes use a right-to-left dynamic programming search on at most 1,024 bin groups.
- The Python package needs only a re-pin and a round-trip test. The example adds `--threshold-method` and its options.

**Tech Stack:** C++17, GoogleTest, CMake/Conan (`./build.sh`, `./run-tests.sh`); Python 3.12, pybind11 wheel, pytest.

**Spec:** `docs/superpowers/specs/2026-12-03-histogram-thresholds-design.md` (in slideio-processor)

## Global Constraints

**Where the work happens:**
- Library work happens in the developer checkout `D:/Projects/slideio/slideio-processor`, which has the builds. First fetch the spec commit there: `git fetch D:/Projects/slideio/slideio-processor-python/extern/slideio-processor feat/histogram-thresholds && git checkout -b feat/histogram-thresholds FETCH_HEAD`.
- Then return the submodule in slideio-processor-python to its pinned commit: `git -C extern/slideio-processor checkout 259b082`.
- Leave that checkout's untracked `docs/algorithms/` and `tmp/` alone.

**Compatibility:**
- `pixel.threshold_otsu`'s parameters, defaults and results do not change. Every existing `ThresholdOtsu.*` test passes unmodified.

**Parameters, ranges and defaults (from the spec):**
- `classes`: 2 to 5, default 3.
- `cut`: 1 to classes − 1, default classes − 1.
- `percentile`: 0 to 100, default 50.
- `direction`: `"Above"` or `"Below"`, default `"Above"`.
- Range keys `histogramMinimum`, `histogramMaximum` and `binCount` (2 to 1048576, default 256), given together, as Otsu takes them.
- By-name validation errors name the key, never the value.

**Determinism:**
- Ties are exact double equality, and the lexicographically smallest boundary set wins.
- The search groups bins only for 3 to 5 classes and only when B > 1024, with g = ceil(B / 1024). Class sums use the original bin indices.

**Header comments:**
- Every new source and test file starts with `// Requirements: UR-PIX-5, UR-QA-3, UR-EXE-1, UR-ALG-6`, as `threshold_otsu.cpp` does.

**Pushes and merges:**
- Nothing is pushed or merged to `main` without the owner's explicit go-ahead. Task 5 stops for it.

## Review Focus

1. **Float input with values above `histogramMaximum`** (optical density above 4 on dark artefacts). It counts in the end bin, as Otsu does, so the cut is not skewed off the range. Pinned by `ThresholdPercentile.OutOfRangeSamplesAreEndBins` and `ThresholdMultiOtsu.OutOfRangeSamplesAreEndBins` (Tasks 2 and 3).
2. **A channel whose admitted samples are all NaN, or a restriction that admits nothing.** The output is all background, with no exception. Pinned by `*.NothingCountedIsBackground` (Tasks 2 and 3).
3. **Multi-class Otsu on a histogram with fewer non-empty bins than `classes`** (a mostly constant tile, a binary mask). The fallback gives k* = the highest non-empty bin when `cut` exceeds what is possible. Pinned by `ThresholdMultiOtsu.FewerNonEmptyBinsThanClasses` (Task 3).
4. **A pipeline file written by hand with `cut` but no `classes`, or `classes` 2 with `cut` 2.** `cut` is checked against the effective `classes` and refused naming `cut`. Pinned by `ThresholdMultiOtsu.RejectsBadParameters` (Task 3).
5. **The example on an 8-bit fluorescence slide with `--threshold-method otsu`.** The blur makes the channel Float32, so the example must pass the range [0, 255]; without it the run fails. Pinned by `test_fluorescence_histogram_method_has_range` (Task 6).

---

### Task 1: Shared histogram-threshold base, Otsu on top of it

**Files:**
- Create: `src/algorithm/detail/histogram_threshold.hpp`, `src/algorithm/detail/histogram_threshold.cpp`
- Modify: `src/algorithm/pixel/threshold_otsu.cpp` (shrinks to its rule, factory and bag reader)
- Modify: `src/algorithm/CMakeLists.txt` (add `detail/histogram_threshold.cpp`)
- Test: `tests/algorithm/test_threshold_otsu.cpp`, unchanged; it must stay green.

**Interfaces:**
- Produces, in namespace `slideio::processor::detail`:
  - `struct HistogramRange { bool given = false; double minimum = 0.0; double maximum = 0.0; int64_t binCount = 256; };`
  - `HistogramRange readHistogramRange(BagReader& bag, const OperationParameters& parameters);` It reads the three keys and refuses a range given by halves, or a `binCount` without a range, by naming the key, exactly as `otsuThresholdFromParameters` does today. Call it before `bag.finish()`.
  - `int64_t otsuThresholdBin(const std::vector<int64_t>& counts);` Today's `finalizeChannel` rule, unchanged: the smallest k maximising w0·w1·(m0−m1)², else the highest non-empty bin. It is called only when the total is above 0.
  - `class HistogramThresholdOperation : public Operation`, with:
    - constructor `(const char* name, ThresholdDirection direction, const HistogramRange& range)`. It validates the direction and range with today's messages, prefixed by `name`, and writes `direction` and the range keys into `parameters_`.
    - `protected OperationParameters parameters_`, so derived classes add their own keys before or after the base's.
    - pure virtual `int64_t thresholdBin(const std::vector<int64_t>& counts) const`.
    - virtual `int64_t finaliseScratchBytes() const { return 0; }`, added to `accumulatedStateBytes`.
    - `combine` refuses `other` when its `name()` differs. The message keeps today's wording, "cannot combine with an operation of another kind".
  - Everything else `OtsuThresholdOperation` does today lives in the base and keeps its behaviour: the arity, types, halo, global context, working-set figures, `accumulate`, `combine`, `finalizeAccumulation` (which calls `thresholdBin` per counted channel) and `apply`.

- [ ] **Step 1: Run the Otsu tests on the untouched code to record the baseline**

Run: `./build.sh && ./run-tests.sh -R "ThresholdOtsu|GlobalContext|Registry"`
Expected: all pass.

- [ ] **Step 2: Move the machinery into `histogram_threshold.hpp/.cpp` and re-express `OtsuThresholdOperation` as a subclass whose `thresholdBin` returns `otsuThresholdBin(counts)`**

`otsuThresholdFromParameters` uses `readHistogramRange`. `makeOtsuThreshold` passes `HistogramRange{}`.

- [ ] **Step 3: Rebuild and rerun the baseline**

Run: `./build.sh && ./run-tests.sh -R "ThresholdOtsu|GlobalContext|Registry|WorkingSet"`
Expected: all pass, with the same test count as Step 1.

- [ ] **Step 4: Commit**

```bash
git add src/algorithm/detail/histogram_threshold.hpp src/algorithm/detail/histogram_threshold.cpp src/algorithm/pixel/threshold_otsu.cpp src/algorithm/CMakeLists.txt
git commit -m "refactor: histogram-threshold base shared by pixel.threshold_otsu"
```

### Task 2: `pixel.threshold_percentile`

**Files:**
- Create: `src/algorithm/pixel/threshold_percentile.cpp`, `tests/algorithm/test_threshold_percentile.cpp`
- Modify: `include/slideio/processor/algorithm/pixel/threshold.hpp`. Add the declaration and its doc comment in the style of `makeOtsuThreshold`, covering the rule, the bin-boundary caveat and the parameters.
- Modify: `src/algorithm/detail/builtin_operations.hpp` (`makePercentileThresholdFactory`), `src/algorithm/registry.cpp` (`registerOne("pixel.threshold_percentile", ...)` after Otsu), `src/algorithm/CMakeLists.txt` and `tests/algorithm/CMakeLists.txt`.
- Modify: `tests/algorithm/test_registry.cpp`. Add `"pixel.threshold_percentile"` to `Registry.RegisteredAtLoad`.

**Interfaces:**
- Consumes: Task 1's `HistogramThresholdOperation`, `HistogramRange` and `readHistogramRange`.
- Produces: `SLIDEIO_PROCESSOR_ENGINE_EXPORTS OperationPtr makePercentileThreshold(double percentile, ThresholdDirection direction);` and the registered name `pixel.threshold_percentile`, with keys `percentile`, `direction` and the optional range keys.

- [ ] **Step 1: Write the failing tests in `test_threshold_percentile.cpp`.** Copy the harness and the `rejection` helper from `test_threshold_otsu.cpp`.

Tests and assertions:
- `FactoryEqualsNamePath`: `makePercentileThreshold(75.0, Above)->parameters()` equals the catalog's `create` with `{percentile: 75.0, direction: "Above"}`.
- `DefaultsFillTheBag`: by name with `{}`, the parameters hold `percentile` 50.0 and `direction` "Above".
- `DeclaresItsContract`: PerChannel, halo none, global context, output Byte.
- `RejectsBadParameters`: `percentile` −1, 101, NaN and +inf each give a message containing `'percentile'` and not containing the value. The range halves and the unknown key are refused as in `ThresholdOtsu.RejectsBadParameters`.
- `HandComputedBins`: on a Byte image of values 0..9 with counts {1,1,1,1,1,1,1,1,1,1}:
  - percentile 0 gives k* = 0;
  - percentile 25 gives target ceil(2.5) = 3, so k* = 2: for `Above`, values > 2 are 255;
  - percentile 50 gives k* = 4;
  - percentile 99.9 gives target 10, so k* = 9: nothing is foreground for `Above`;
  - percentile 100 gives k* = 9;
  - `Below` at 50 makes values ≤ 4 foreground.
- `StreamedEqualsInMemory`, `TiledEqualsSingleTile` (three tile sizes) and `RestrictedCountsOnlyAdmittedPixels`, mirroring the Otsu tests on `trimodal`.
- `CombineRefusesAnotherKindOrShape`: combining with an Otsu instance throws.
- `FloatNeedsARange`, `OutOfRangeSamplesAreEndBins`, `NothingCountedIsBackground` (an all-NaN Float32 image with a range gives all 0) and `ConstantImage`.

- [ ] **Step 2: Run them to confirm they fail to build or fail**

Run: `./build.sh; ./run-tests.sh -R ThresholdPercentile`
Expected: a build error on `makePercentileThreshold`.

- [ ] **Step 3: Implement `threshold_percentile.cpp`.** It subclasses the base with `percentile_`. The constructor validates `0 <= p <= 100` and finite, failing with "parameter 'percentile' must be from 0 to 100", and adds `percentile` to the bag. `thresholdBin` is:

```cpp
// total > 0 here. Integer counts decide; the fraction becomes a target count once.
const int64_t target = std::clamp<int64_t>(
    static_cast<int64_t>(std::ceil(percentile_ / 100.0 * static_cast<double>(total))), 1, total);
// k* = smallest bin whose cumulative count >= target
```

Add the factory, with a reference string naming the empirical quantile, the registration and the `threshold.hpp` doc comment.

- [ ] **Step 4: Run the tests**

Run: `./build.sh && ./run-tests.sh -R "ThresholdPercentile|ThresholdOtsu|Registry"`
Expected: all pass.

- [ ] **Step 5: Commit**

```bash
git add include/slideio/processor/algorithm/pixel/threshold.hpp src/algorithm/pixel/threshold_percentile.cpp src/algorithm/detail/builtin_operations.hpp src/algorithm/registry.cpp src/algorithm/CMakeLists.txt tests/algorithm/CMakeLists.txt tests/algorithm/test_threshold_percentile.cpp tests/algorithm/test_registry.cpp
git commit -m "feat: pixel.threshold_percentile"
```

### Task 3: `pixel.threshold_multi_otsu`

**Files:**
- Create: `src/algorithm/pixel/threshold_multi_otsu.cpp`, `tests/algorithm/test_threshold_multi_otsu.cpp`
- Modify: `threshold.hpp` (declaration and doc), `builtin_operations.hpp`, `registry.cpp`, both `CMakeLists.txt`, and `test_registry.cpp` (add `"pixel.threshold_multi_otsu"`)
- Modify: `src/algorithm/detail/histogram_threshold.hpp/.cpp`. Expose the search for the tests as `int64_t multiOtsuThresholdBin(const std::vector<int64_t>& counts, int32_t classes, int32_t cut);` and the objective as `double multiOtsuClassScore(double count, double weightedSum);`.

**Interfaces:**
- Consumes: Task 1's base, `otsuThresholdBin` and `readHistogramRange`.
- Produces: `SLIDEIO_PROCESSOR_ENGINE_EXPORTS OperationPtr makeMultiOtsuThreshold(int32_t classes, int32_t cut, ThresholdDirection direction);` and the name `pixel.threshold_multi_otsu`, with keys `classes`, `cut`, `direction` and the optional range keys.

- [ ] **Step 1: Write the failing tests in `test_threshold_multi_otsu.cpp`**

- `FactoryEqualsNamePath` and `DefaultsFillTheBag`: by name with `{}`, the bag holds `classes` 3, `cut` 2 and `direction` "Above". By name with `{classes: 4}`, `cut` is 3.
- `DeclaresItsContract`: as for Otsu.
- `RejectsBadParameters`. Each message names the key and not the value:
  - `classes` 1 and 6 are refused naming `'classes'`;
  - `cut` 0, `cut` 3 with `classes` 3, and `cut` 2 with `classes` 2 are refused naming `'cut'`;
  - the range halves and an unknown key are refused as for Otsu.
- `TwoClassesEqualOtsuBitForBit`: 200 random histograms (seeded `std::mt19937_64(1)`), with B in {2, 7, 256, 1024, 1025, 4096, 65536} and counts 0..1000 with about 30% zeros. Assert `multiOtsuThresholdBin(h, 2, 1) == otsuThresholdBin(h)`.
- `BruteForceAgreesIncludingTies`: 500 random histograms, B from 2 to 64, classes 2 to 5, every valid cut. The reference enumerates every boundary set with strictly increasing boundaries and non-empty classes. It scores a set right-to-left as `score(c0) + (score(c1) + (... + score(cK−1)))` using `multiOtsuClassScore`. It takes the maximum with `>` in lexicographic order, so the first maximum wins, then applies the fallback rule. The reference must equal `multiOtsuThresholdBin`. Include hand-made tie cases: a symmetric histogram {5,0,5,0,5}, and {1,1,1,1} with classes 3.
- `TrimodalAnalytic`: modes 40, 120 and 200 (`trimodal`, unrestricted). With `cut` 1, k* is between 60 and 100; with `cut` 2, between 140 and 180. `Above` with `cut` 2 marks the 200 population.
- `GroupsBinsAbove1024`: a UInt16 per-value histogram (65536 bins, g = 64). The returned k* is congruent to 63 mod 64. A 1024-bin histogram gives the same k* as the ungrouped brute force.
- `FewerNonEmptyBinsThanClasses`: counts non-zero in two bins only.
  - With classes 3 and cut 2, k* is the highest non-empty bin.
  - With classes 3 and cut 1, k* equals `otsuThresholdBin`'s k* on the same histogram.
- `StreamedEqualsInMemory`, `TiledEqualsSingleTile` (three sizes), `RestrictedCountsOnlyAdmittedPixels`, `CombineRefusesAnotherKindOrShape`, `FloatNeedsARange`, `OutOfRangeSamplesAreEndBins`, `NothingCountedIsBackground` and `ConstantImage`, as in Task 2.

- [ ] **Step 2: Run them to confirm they fail**

Run: `./build.sh; ./run-tests.sh -R ThresholdMultiOtsu`
Expected: a build error on `makeMultiOtsuThreshold`.

- [ ] **Step 3: Implement the search in `histogram_threshold.cpp`.** The signature and tests leave this algorithm open, so it is fixed here:

```
multiOtsuThresholdBin(counts, classes, cut):            // total > 0
  if classes == 2: return otsuThresholdBin(counts)       // cut is 1
  B = counts.size(); g = B > 1024 ? ceil(B / 1024) : 1; G = ceil(B / g)
  group j covers bins [j*g, min((j+1)*g, B)); C[j] = sum count_i, S[j] = sum i*count_i (int64, double; ascending i)
  prefix P[0..G], Q[0..G] over groups (P int64, Q double, ascending)
  score(a, b) = multiOtsuClassScore(P[b]-P[a], Q[b]-Q[a])   // = Q^2 / P; groups a..b-1, P[b] > P[a] required
  n = number of non-empty groups; K = min(classes, n)
  if K < 2 or cut > K - 1: return highest non-empty bin
  // suffix DP, right to left: F[m][a] = best score of splitting groups a..G-1 into m non-empty classes
  F[1][a] = score(a, G) if P[G] > P[a] else -inf
  F[m][a] = max over b in (a, G), P[b] > P[a], F[m-1][b] > -inf of score(a, b) + F[m-1][b]
            choose the smallest b on exact equality (iterate b ascending, replace only on >)
  walk from a = 0 with m = K, taking the chosen b each time: boundaries b_1 < ... < b_{K-1}
  return min(b_cut * g, B) - 1                           // last bin of class `cut`
```

The scratch is two rows of G doubles plus K x G int32 choices. `finaliseScratchBytes()` returns `8 * 2 * 1024 + 4 * 5 * 1024` plus `kAllocatorBlockOverhead` per array.

- [ ] **Step 4: Implement `threshold_multi_otsu.cpp`.**
  - The constructor validates `classes` from 2 to 5 ("parameter 'classes' must be from 2 to 5") and `cut` from 1 to classes − 1 ("parameter 'cut' must be from 1 to classes - 1").
  - The bag holds `classes`, `cut` and `direction`.
  - By name, a missing `cut` becomes `classes − 1`.
  - `thresholdBin` calls `multiOtsuThresholdBin(counts, classes_, cut_)`.
  - Add the factory, with the reference "Liao P-S, Chen T-S, Chung P-C. A fast algorithm for multilevel thresholding. J Inf Sci Eng 2001;17:713-727", the registration and the `threshold.hpp` doc.

- [ ] **Step 5: Run the tests**

Run: `./build.sh && ./run-tests.sh -R "ThresholdMultiOtsu|ThresholdPercentile|ThresholdOtsu|Registry|WorkingSet"`
Expected: all pass.

- [ ] **Step 6: Commit**

```bash
git add include/slideio/processor/algorithm/pixel/threshold.hpp src/algorithm/detail/histogram_threshold.hpp src/algorithm/detail/histogram_threshold.cpp src/algorithm/pixel/threshold_multi_otsu.cpp src/algorithm/detail/builtin_operations.hpp src/algorithm/registry.cpp src/algorithm/CMakeLists.txt tests/algorithm/CMakeLists.txt tests/algorithm/test_threshold_multi_otsu.cpp tests/algorithm/test_registry.cpp
git commit -m "feat: pixel.threshold_multi_otsu (2 to 5 classes, chosen cut)"
```

### Task 4: Requirements, SDS and traceability

**Files:**
- Modify: `docs/requirements.md`
  - Version 0.19. Add a "Changes in 0.19" paragraph: UR-PIX-5 amended to multi-class Otsu and percentile.
  - UR-PIX-5's text: "fixed, Otsu (2 to 5 classes), percentile, and adaptive/local".
  - The acceptance covers all global methods.
  - Add a catalog amendment entry: twenty-six operations.
- Modify: `docs/superpowers/specs/sds/06-algorithm.md`. Add pixel-operation sections for both, and update the §6.10 catalog count and list to twenty-six.
- Modify: `docs/superpowers/specs/sds/08-class-diagrams.md`. Add the base class and the two subclasses.
- Modify: `docs/traceability.md`. Add UR-PIX-5 rows for `test_threshold_percentile.cpp` and `test_threshold_multi_otsu.cpp`, listing every TEST name from Tasks 2 and 3.

- [ ] **Step 1: Make the edits.**
- [ ] **Step 2: Check that every test name in the two new files appears in `traceability.md`**

Run: `for f in tests/algorithm/test_threshold_percentile.cpp tests/algorithm/test_threshold_multi_otsu.cpp; do grep -o '^TEST([A-Za-z]*, [A-Za-z]*' $f | sed 's/TEST(//; s/, /./' | while read t; do grep -q "$t" docs/traceability.md || echo "missing $t"; done; done`
Expected: no output.

- [ ] **Step 3: Run the full suite**

Run: `./run-tests.sh`
Expected: all pass (the slow watershed gate skips).

- [ ] **Step 4: Commit**

```bash
git add docs/requirements.md docs/superpowers/specs/sds/06-algorithm.md docs/superpowers/specs/sds/08-class-diagrams.md docs/traceability.md
git commit -m "docs: UR-PIX-5 0.19, SDS and traceability for multi-class Otsu and percentile"
```

### Task 5: Merge checkpoint, then re-pin in slideio-processor-python

**Files:**
- Modify: `extern/slideio-processor` (submodule pointer) in slideio-processor-python
- Modify: `tests/test_stages.py`

**Interfaces:**
- Consumes: the registered names and keys from Tasks 2 and 3.

- [ ] **Step 1: STOP and ask the owner to approve pushing `feat/histogram-thresholds` and merging it to `main` of Booritas/slideio-processor.** Report the full-suite result from Task 4. Do not continue without an explicit yes.
- [ ] **Step 2: After the merge, move the submodule to the merge commit**

Run: `git -C extern/slideio-processor fetch origin && git -C extern/slideio-processor checkout <merge sha> && git -C extern/slideio-processor submodule update --init --recursive`

- [ ] **Step 3: Write the failing test `test_histogram_threshold_operations_run` in `tests/test_stages.py`.** Parametrise over:
  - `("pixel.threshold_multi_otsu", {"classes": 2, "cut": 1, "direction": "Below"})`
  - `("pixel.threshold_multi_otsu", {"classes": 3, "direction": "Below"})`
  - `("pixel.threshold_percentile", {"percentile": 10.0, "direction": "Below"})`

Each case:
- builds `nuclei_spec()`'s chain with that step in place of `pixel.threshold_fixed`;
- asserts `PipelineSpec.from_json(spec.to_json()) == spec`;
- declares and runs the stage on `blob_slide`;
- asserts `ws.count(layer="nuclei") == 9`.

Why percentile 10 works:
- The nine discs (radius 40 on 600 x 600) cover 9 x pi x 40^2 / 600^2, about 12.6%, all at one grey value.
- So the 10th percentile lands on the disc value, and `Below` keeps exactly the discs; anti-aliased edge pixels are lighter.
- 20 would land on white and make everything foreground.

- [ ] **Step 4: Build and install the wheel, then run the test from outside the checkout** (per `CLAUDE.md`)

Run: `$env:SLIDEIO_INSTALL_DIR='D:/Projects/slideio/slideio-processor/build/slideio-install/release'; python build_deps.py; python -m pip wheel . --no-deps -w dist; python -m pip install --no-deps --force-reinstall --no-cache-dir dist/slideio_processor-0.1.0-*.whl; cd <empty dir>; python -m pytest D:/Projects/slideio/slideio-processor-python/tests -v`
Expected: all pass, including the three new cases. `python scripts/check_pins.py` passes.

- [ ] **Step 5: Commit**

```bash
git add extern/slideio-processor tests/test_stages.py
git commit -m "Pin slideio-processor <sha> (main: multi-class Otsu and percentile thresholds)"
```

### Task 6: `nucleus_segmentation.py` threshold methods

**Files:**
- Modify: `examples/nucleus_segmentation.py`
- Create: `tests/test_example_nucleus_segmentation.py`. Use `importlib` on the example's path; its tests call `nuclei_stage` and `main`'s argument resolution, and run only the small `blob_slide`.

**Interfaces:**
- Consumes: the operation names and keys from Tasks 2 and 3.
- Produces, in the example:
  - `resolve_threshold(args, mode, dtype) -> tuple[str, dict]`, which returns `(operation, parameters)` for the threshold step;
  - `nuclei_stage(roi, pixel_um, args, mode, channel=None, threshold=None)`, which takes the resolved step instead of `offset`.

Options:
- `--threshold-method {fixed,otsu,multi-otsu,percentile,adaptive}`, default None.
- `--threshold-value FLOAT`.
- `--threshold-classes INT`, default 3.
- `--threshold-cut INT`, default None, meaning classes − 1.
- `--threshold-percentile FLOAT`, default 75.
- `--threshold-offset FLOAT`.
- `--hematoxylin-threshold` changes its default from 0.3 to None. `--nuclear-threshold` and `--nuclear-offset` stay.

`resolve_threshold` rules, from the spec:
- **Picking the method:**
  - the value is `--threshold-value`, else the mode's own spelling (`--hematoxylin-threshold` or `--nuclear-threshold`); giving both refuses;
  - a value given and no method gives `fixed`;
  - a value given with another method refuses;
  - with no method and no value: brightfield gives `multi-otsu`, fluorescence gives `adaptive`.
- **fixed:** `pixel.threshold_fixed {value, direction: Above}`. In fluorescence, no value refuses.
- **otsu, multi-otsu, percentile:** these get a range.
  - brightfield: `histogramMinimum` 0.0, `histogramMaximum` 4.0, `binCount` 1024;
  - fluorescence: [0, `TYPE_RANGE[dtype]`] with 1024 bins; a type not in `TYPE_RANGE` refuses with "use --threshold-method fixed or adaptive".
  - multi-otsu adds `classes` and `cut`. percentile adds `percentile`.
- **adaptive:**
  - brightfield: `method` Mean, `blockSize` `min((2 * window) | 1, 1025)`, `offset` −0.2 unless `--threshold-offset` is given;
  - fluorescence: today's step unchanged, with the offset from `--threshold-offset`, else `--nuclear-offset`, else 2% of the type range.

The docstring's "The hematoxylin threshold is fixed..." paragraph is rewritten. It describes the five methods, the defaults, and the MoNuSeg results table from the spec.

- [ ] **Step 1: Write the failing tests**

- `test_default_brightfield_is_multi_otsu`: `resolve_threshold(parse([...]), "brightfield", "uint8")` equals `("pixel.threshold_multi_otsu", {"classes": 3, "cut": 2, "direction": "Above", "histogramMinimum": 0.0, "histogramMaximum": 4.0, "binCount": 1024})`.
- `test_value_selects_fixed`: `--hematoxylin-threshold 0.9` gives `("pixel.threshold_fixed", {"value": 0.9, "direction": "Above"})`.
- `test_value_with_other_method_refused`: `--hematoxylin-threshold 0.9 --threshold-method otsu` raises `SystemExit`.
- `test_fluorescence_default_is_adaptive`: for uint16, the offset is −1310.7 (2% of 65535) and the operation is `pixel.threshold_adaptive`.
- `test_fluorescence_histogram_method_has_range`: `--threshold-method otsu` on uint8 gives `histogramMaximum` 255.0 and `binCount` 1024.
- `test_fluorescence_fixed_needs_value`: `--threshold-method fixed` in fluorescence raises `SystemExit`.
- `test_percentile_default_75` and `test_brightfield_adaptive_offset`: for the latter, the offset is −0.2 and the blockSize is odd and ≤ 1025.
- `test_runs_end_to_end_on_blob_slide`: `main([...blob_slide..., "--pixel-size-um", "1.0"])` with each of the five methods (fixed with `--hematoxylin-threshold 0.3`) exits normally and writes `nuclei.geojson`.

- [ ] **Step 2: Run them to confirm they fail**

Run, from an empty directory outside the checkout: `python -m pytest D:/Projects/slideio/slideio-processor-python/tests/test_example_nucleus_segmentation.py -v`
Expected: FAIL with an `AttributeError` on `resolve_threshold`.

- [ ] **Step 3: Implement `resolve_threshold`, the new options, the `nuclei_stage` change and the docstring, as specified above.**
- [ ] **Step 4: Run the tests**

Run: the same command as Step 2.
Expected: all pass.

- [ ] **Step 5: Check on the MoNuSeg image (manual acceptance)**

Run, from the scratchpad: `python examples/nucleus_segmentation.py "d:/Projects/slideio/images/images/analysis/nucleus-segmenation/MoNuSeg/TCGA-AO-A0J2-01A-01-BSA.tif" --workspace <tmp>/ws --out <tmp>/out --nucleus-diameter-um 4 --max-nucleus-size-um 25`
Expected: more than 350 nuclei. The scratchpad `sweep.py` scoring gives F1 ≥ 0.78 (the prototype's 3-class Otsu reached 0.79).

- [ ] **Step 6: Commit**

```bash
git add examples/nucleus_segmentation.py tests/test_example_nucleus_segmentation.py
git commit -m "examples: nucleus_segmentation.py picks the threshold method (multi-otsu by default in brightfield)"
```
