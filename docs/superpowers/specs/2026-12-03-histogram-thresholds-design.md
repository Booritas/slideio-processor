# Multi-class Otsu and percentile thresholds — design

**Date:** 2026-12-03 · **Status:** approved by the owner 2026-12-03 · **Requirement:** UR-PIX-5 (amended)

## Intent

A nucleus chain thresholds the hematoxylin plane at one fixed value, and no one value
fits every slide. On the 14 MoNuSeg images (1000 x 1000 crops of TCGA slides, 0.25 um
pixels) the best fixed cut-off ranges from 0.4 to 1.0. A single value for all of them
gives a mean F1 of 0.46 at 1.0, and about 0.1 at the example's default of 0.3.

Estimating the cut-off from the slide's own histogram closes most of that gap. These
results come from Python prototypes on the same images, scored against the annotations:

| Method | Mean F1 over 14 images | TCGA-AO-A0J2 (stroma-heavy) |
|---|---|---|
| Best fixed value per image (upper bound) | 0.844 | 0.80 |
| 75th percentile | 0.829 | 0.78 |
| Otsu, 2 classes (`pixel.threshold_otsu`) | 0.809 | 0.64 |
| Otsu, 3 classes, upper cut | 0.802 | 0.79 |
| One fixed value (1.0) for all | 0.455 | 0.80 |

The methods fail in different places. 2-class Otsu splits pale from stained, so where
the stroma takes up a lot of hematoxylin it cuts between background and stroma, not
between stroma and nuclei. 3-class Otsu with the upper cut separates stroma from nuclei,
but over-shoots on images with little stroma. A percentile assumes a nuclear fraction.
So the caller chooses the method; the library provides the ones it lacks.

**Goal:** two global, histogram-based threshold operations next to
`pixel.threshold_otsu`, with the same whole-slide behaviour:

- `pixel.threshold_multi_otsu`: Otsu with 2 to 5 classes. Its parameters pick the class
  boundary that becomes the threshold. The defaults are 3 classes and the top boundary.
- `pixel.threshold_percentile`: the value below which a given percentage of the counted
  samples lies.

Then `examples/nucleus_segmentation.py` in slideio-processor-python lets its user pick
any of the five methods: fixed, Otsu, multi-class Otsu, percentile and adaptive.

**Non-goals:**
- Changing `pixel.threshold_otsu`'s parameters, defaults or results. Existing pipeline
  files must replay unchanged (UR-STG-4).
- Foreground made of classes that are not next to each other, such as "classes 1 and 3
  but not 2". Foreground is everything on one side of one boundary.
- More than 5 classes. The search cost grows with the class count, and nothing has asked
  for more.
- Choosing the method automatically.
- Local (windowed) variants of the new methods. `pixel.threshold_adaptive` remains the
  local method.

**Anti-goals:**
- A result that depends on the tiling, the worker count or the tile order. Global Otsu
  already guarantees this, and the new operations must too.
- A result that differs between platforms for the same histogram, because of
  floating-point evaluation order or how ties are broken.

## Approaches

1. **Two new operations sharing Otsu's histogram code (chosen).** The per-channel 64-bit
   histograms, the masked accumulation, `combine`, the bin shape (per value or a given
   range) and the second pass that writes the mask move out of `threshold_otsu.cpp` into
   a shared internal part. Each operation supplies only its rule for picking the
   threshold bin from a finished histogram. `pixel.threshold_otsu` keeps its name,
   parameters and results.
2. **A `classes` parameter on `pixel.threshold_otsu`.** Rejected. Its default would have
   to stay 2 so old pipelines replay unchanged, which contradicts the owner's 3-class
   default, and percentile would still need an operation of its own.
3. **One `pixel.threshold_histogram` with a `method` parameter.** Rejected. It makes
   `pixel.threshold_otsu` a duplicate to keep or deprecate, and pipeline files change.

## Shared behaviour (all three histogram thresholds)

Everything `makeOtsuThreshold`'s documentation states holds unchanged for the two new
operations:
- PerChannel, halo none, global context, every input type, output Byte.
- Two passes; the histograms are restricted to the samples the run's mask admits.
- The bin shape: one bin per value for `Byte`, `Int8`, `UInt16` and `Int16` without a
  range; otherwise `histogramMinimum`, `histogramMaximum` and `binCount` (2 to 1048576,
  default 256), given together.
- Samples outside the range fall into end bins; NaN is background; a channel that
  counted nothing is background throughout.
- The planes of a tile must come from distinct source channels, refused as Otsu refuses
  it.
- `combine` refuses another kind of operation and another bin shape.
- By-name validation names the key, never the value.

The output rule is shared too. With threshold bin k*, `Above` makes a bin greater than k*
foreground, and `Below` a bin less than or equal to k*.

Only the finalising rule that sets k* per channel differs.

## `pixel.threshold_multi_otsu`

**Parameters:**
- `classes`: integer from 2 to 5, default 3.
- `cut`: integer from 1 to classes − 1, default classes − 1 (the top boundary). When
  created by name without `cut`, it follows `classes`.
- `direction`: `"Above"` or `"Below"`, default `"Above"`.
- The optional range keys, as for Otsu.

A `cut` outside 1 to classes − 1 throws InvalidArgumentError naming `cut`.
`Operation::parameters()` always holds `classes`, `cut` and `direction`, and the range
keys when they were given.

**Rule:** split the histogram's bins into `classes` contiguous, non-empty classes by
boundaries b_1 < ... < b_{classes−1} (b_j is the first bin of class j + 1; classes are numbered from one), choosing the boundaries that maximise the
between-class variance sum_j w_j * m_j^2. Here w_j is a class's count and m_j its mean,
both taken over bin indices as Otsu does. Then k* = b_cut − 1, the last bin before boundary `cut`, which is the last bin of class `cut`; classes 1 to `cut` are the `Below` side.
With `classes` 2 and `cut` 1, k* must equal `pixel.threshold_otsu`'s k* for the same
histogram; a test checks this.

**`classes` 2 is Otsu, exactly (my call).** With `classes` 2, the operation runs Otsu's
own finalising rule, the same function `pixel.threshold_otsu` uses after the refactor:
the same formula, evaluation order and tie rule, at full resolution with no grouping.
So `classes` 2 / `cut` 1 equals `pixel.threshold_otsu` bit for bit on every histogram,
whatever its bin count. The test asserts this on random histograms, including ones with
more than 1,024 bins.

**Search for 3 to 5 classes (my call):** dynamic programming over the bins with prefix
sums of counts and of index-weighted counts, O(classes x B^2) for B bins.
- The objective of a class is (sum of i x count_i)^2 / (sum of count_i), with i the
  original bin index, even when bins are grouped.
- One function evaluates it from the prefix sums. Both the search and the test's
  brute-force reference call that function, so both form every sum in the same order.

**Bin reduction (3 to 5 classes only):**
- The search runs over the occupied bins, from the first non-empty to the last. When
  more than 1,024 bins are occupied, it runs on groups of g = ceil(occupied / 1024)
  consecutive bins counted from the first non-empty bin, the last group shorter. This
  is the case for a 16-bit per-value shape whose content spans more than 1,024 values,
  and for a large `binCount` with wide content; a 16-bit slide holding 8- or 12-bit
  content, or any narrow content, is searched bin by bin whatever its histogram's size.
- A boundary may fall only at the end of a group, and maps back to that group's last
  bin.
- Class weights and means stay over the original bin indices: a group adds its bins'
  counts and index-weighted counts, so grouping only limits where a boundary can fall.
- The histogram itself keeps full resolution. 1,024 bins keeps the search at about
  5 million steps for 5 classes.
- A test documents that with 1,024 occupied bins or fewer nothing is grouped, and a
  grouped brute force over the same groups checks which group end the search picks.

**Determinism:**
- Counts are exact 64-bit integers, and the sums are formed in double in ascending bin
  order.
- A tie means exactly equal doubles; there is no tolerance. Ties are broken per suffix, not
  over the whole set: at each step the search keeps the smallest boundary among those whose
  score of the remaining classes is exactly the largest, as Otsu keeps its smallest k. The objective
  is computed in one order everywhere, so this is reproducible.
- With too few non-empty groups to make `classes` non-empty classes, the search uses as
  many classes as there are non-empty groups; two classes are Otsu's rule over the bins,
  as `classes` 2 is. If `cut` then exceeds that, k* is the highest non-empty bin, so all
  is background for `Above`. This mirrors Otsu's single-bin rule; a test covers it.

## `pixel.threshold_percentile`

**Parameters:**
- `percentile`: double from 0 to 100, default 50.
- `direction`: `"Above"` or `"Below"`, default `"Above"`.
- The optional range keys.

**Rule:** k* is the smallest bin whose cumulative count is at least
ceil(percentile x total / 100) (the percentile taken to 1e-6 percent and the target computed exactly in integers, so exact at every total). Integer arithmetic on the counts decides this; the
fraction is turned into a count target once. Percentile 0 puts k* at the first non-empty
bin; percentile 100 at the last non-empty bin, so nothing is foreground for `Above`.

The cut falls on a bin boundary, so with coarse bins the foreground share differs from
100 − percentile by at most one bin's count. The docs say so.

## Typed factories (`threshold.hpp`)

```cpp
OperationPtr makeMultiOtsuThreshold(int32_t classes, int32_t cut, ThresholdDirection direction);
OperationPtr makePercentileThreshold(double percentile, ThresholdDirection direction);
```

Like `makeOtsuThreshold`, these create the operation without a histogram range; a range
is given by name. Both are registered in `registry.cpp` and declared in
`builtin_operations.hpp`. Their working-set and instance-state declarations follow
Otsu's, plus the exact-count copy of one channel's bins that finalising makes. Multi-Otsu
adds the search's working arrays, about 8 x classes x 1024 doubles, declared in its
finalise budget.

## Tests (the builder's call where not listed)

For each operation:
- The factory equals the name path; defaults fill the bag; the contract declaration.
- Bad parameters are refused, naming the key: `classes` 1 and 6, `cut` 0 and `classes`,
  `percentile` −1, 101 and NaN.
- Streamed equals in memory, and tiled equals single tile at three tile sizes.
- Restricted runs count only admitted pixels; `combine` refuses another kind or shape.
- A constant image, and repeated source channels.

Multi-Otsu:
- `classes` 2 / `cut` 1 equals `pixel.threshold_otsu` bit for bit on random histograms,
  including ones above 1,024 bins.
- A trimodal synthetic image gives both boundaries between the modes.
- Brute force over all boundary sets on small random histograms (B ≤ 64, classes 2 to 5)
  gives the same k*, including ties.
- Bin grouping on a UInt16 image.

Percentile:
- Hand-computed k* on small histograms at 0, 25, 50, 99.9 and 100, `Above` and `Below`.

UR-PIX-5's acceptance (streamed equals in-memory) is extended to both operations.

## Documentation and traceability

- `threshold.hpp` docs; SDS `06-algorithm.md` (pixel operations and the §6.10 catalog,
  26 operations) and `08-class-diagrams.md`.
- `docs/requirements.md` 0.19 (my call: amend, not a new requirement). UR-PIX-5 becomes
  "fixed, Otsu (2 to 5 classes), percentile, and adaptive/local", and its acceptance
  covers the new global methods. Add the catalog amendment entry.
- `docs/traceability.md` rows for the two new test files.

## Bindings and the example, after the library merges

- Re-pin `extern/slideio-processor` in slideio-processor-python. No binding code changes,
  since operations are created by name; a parameter round-trip test for each new
  operation goes into `tests/test_stages.py`.
- `examples/nucleus_segmentation.py` gains `--threshold-method` with the choices
  `fixed`, `otsu`, `multi-otsu`, `percentile` and `adaptive`, with:
  - `--threshold-value` (fixed; the current `--hematoxylin-threshold` and
    `--nuclear-threshold` remain as its per-mode spellings);
  - `--threshold-classes` and `--threshold-cut` (multi-otsu);
  - `--threshold-percentile` (percentile);
  - `--threshold-offset` (adaptive; the current `--nuclear-offset` remains its spelling).
- My call: the option applies in both modes, since each mode's chain has one threshold
  step.
- Histogram ranges (my call). Both chains blur before the threshold, and
  `pixel.gaussian_blur` outputs Float32, so every histogram method needs a range:
  - the hematoxylin plane: [0, 4] optical density, 1,024 bins;
  - a fluorescence channel: [0, the channel type's maximum], 1,024 bins. Types without a
    known maximum need `--threshold-value` with `fixed`, or `adaptive`, as the
    fluorescence offset does today.
- The example's own defaults for the method options (my calls):
  - `--threshold-percentile` 75, the best percentile on MoNuSeg; the library default
    stays 50.
  - `--threshold-classes` 3, and `--threshold-cut` the top boundary.
  - The adaptive offset in brightfield: 0.2 optical density, the best prototype
    setting. In fluorescence it stays 2% of the type's range.
  - `fixed` in fluorescence has no default value; it needs `--threshold-value` (or
    `--nuclear-threshold`) and is refused without one.
  - Giving `--hematoxylin-threshold` or `--nuclear-threshold` without
    `--threshold-method` selects `fixed`, so existing command lines keep their meaning.
    With another method, it is refused.
- The docstring's "the hematoxylin threshold is fixed, not computed per slide" paragraph
  is rewritten to describe the choice and the MoNuSeg results above.
- Default method (the owner's decision, 2026-12-03):
  - brightfield: `multi-otsu`, 3 classes, top boundary. This changes brightfield
    results for runs that relied on the fixed 0.3 default.
  - fluorescence: `adaptive`, unchanged.
  - A run that gives `--hematoxylin-threshold` or `--nuclear-threshold` still uses
    `fixed`.

## Left to the builder

- Naming and placement of the shared internal part.
- Test file layout.
- The exact working-set figures.
- How the example validates combinations of options; follow its current style.
