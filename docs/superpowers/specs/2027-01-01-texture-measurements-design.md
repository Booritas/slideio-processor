# Texture measurements per object: `measure.texture` — design

Date 2027-01-01. Roadmap 3.1, the per-object half. The per-tile half (full-resolution
texture planes from a windowed pixel operation, which later stages threshold and segment)
is the user's chosen form and comes as its own design afterwards.

## 1. Intent

Chromatin texture per nucleus, and texture feature vectors per object for the phase 6
classifier, from the planes a chain computes: the Haralick co-occurrence statistics at
chosen offset distances, the local binary pattern histogram, the grey-level entropy and the
mean local standard deviation. The figures are measurements on the objects of an existing
layer, whoever wrote them, attached without changing the layer, as `measure.intensity`
attaches intensity (UR-SEG-14).

## 2. Goals, non-goals, anti-goals

Goals: a catalog operation `measure.texture`, a sibling of `measure.intensity` with the
same ownership, halo and truncation mechanics, which the two share through one helper;
figures that depend only on the object's own pixels, so they are the same at every tile
size; quantisation per object by default with a fixed range as the override (the user's
ruling of 2027-01-01); documented as `measure.intensity` is (a requirement, SDS 06 §6.8,
§6.9, §6.10, an algorithm page, traceability, README, the roadmap row).

Non-goals: the texture planes (next design); texture kinds in `MeasurementKind` for the
segmenters; per-direction Haralick figures (the four directions are averaged); a choice of
LBP neighbourhood (8 neighbours at radius 1, fixed); Zernike moments and the other shape
extras (roadmap 3.5); µm twins (none of the figures is a length); the Python bindings (a
later plan, as usual).

Anti-goals: a figure that changes with the tile size or with the tiles' order; a
neighbouring object's pixels leaking into an object's figures; a working set that grows
with the square of `maximumObjectSizePx` beyond what the pipeline's budget is told.

## 3. Constraints

- Exactness under tiling (UR-PIX, UR-SEG): one tile measures an object, over all its pixels,
  as `measure.intensity` does; the halo is `maximumObjectSizePx + 1` and nothing in the
  figures reaches outside the object, so the halo does not grow with the offsets or the
  window.
- The operation sees pixels, not geometry: an object is the set of pixels of the halo'd
  tile whose anchor-raster value is its packed anchor (overlaps go to the smallest id).
  The known limit of `measure.intensity` (an object with parts farther apart than the
  declared size is measured over the visible part and not counted truncated; `project.md`,
  SDS 06 §6.8) applies unchanged.
- A store refuses a value that is not finite: a figure that is not finite is left out,
  as `measure.intensity` leaves it out.
- The working set is declared (`workingSetBytesPerLevelPixel`, `workingSetBytesPerTile`)
  and metered (`tests/algorithm/test_working_set_segment.cpp`, where
  `MeasureIntensity.WorkingSetIsDeclared` lives).
- `measure.intensity` keeps its behaviour byte for byte; its tests are the guard of the
  refactor that extracts the shared helper.
- GCC/Clang `-Werror`; no new dependency; the data-only build unaffected.
- The v1 catalog count moves from thirty-six to thirty-seven (SDS 06 §6.10, the
  requirements' open-question table), with a requirements amendment (0.39, UR-SEG-19).

## 4. Approaches considered

- **A sibling operation `measure.texture` (chosen).** Same shape as `measure.intensity`;
  the per-tile object walk (collecting the owned objects, the truncation marking, the
  anchor decoding, the binding checks, the pass-through of the input) moves to a shared
  helper; each operation computes its own figures. Texture's parameters live on its own
  stage. Cost: a refactor of a shipped operation, guarded by its tests.
- **Texture kinds in `MeasurementKind`, selected through `measure.intensity`.** No new
  operation, but the enumeration is shared with every segmenter, each of which would
  implement or refuse the kinds; the texture parameters would sit on an intensity stage
  where they mean nothing for the other kinds; the catalog would advertise texture on
  every segmenter.
- **A generic per-object feature operation with plug-in features.** Would absorb the later
  phase 3 rows, but that is speculation today and would rewrite a shipped operation for
  no present gain.

## 5. The operation `measure.texture`

`algorithm/measure/measure_texture.hpp`, `src/algorithm/measure/measure_texture.cpp`;
registered in `src/algorithm/registry.cpp` as `measure.intensity` is, with a
`BuiltinDescription` in the factory. Joint, uniform types, every input type, halo
`maximumObjectSizePx + 1` on every side; the output is the input, byte for byte; writes no
objects; asserts measurements on the layer the raster was bound with, through
`OperationContext::annotationSink()` (a run without that sink asserts nothing).

### 5.1 Parameters

`MeasureTextureParameters`, setters named after the keys, as `MeasureIntensityParameters`:

| Key | Type | Default | Range |
|---|---|---|---|
| `objects` | string | required | not empty: the binding of the measured layer's `ObjectAnchor` raster, one `Int64` plane |
| `features` | string | `"Haralick,LocalBinaryPatterns,Entropy,LocalStdDev"` | one or more of those four spellings, comma-separated, no spaces, no repeats |
| `levels` | int | 8 | 2 to 64: the grey levels Haralick and Entropy quantise to |
| `rangeMin` | double | absent | finite; with `rangeMax` only |
| `rangeMax` | double | absent | finite, above `rangeMin`; with `rangeMin` only |
| `distancesPx` | string | `"1"` | one to eight offsets, comma-separated, each 1 to 64, increasing, analysis-level pixels |
| `windowPx` | int | 5 | odd, 3 to 31: the local-standard-deviation window side |
| `maximumObjectSizePx` | int | 256 | 1 to 4096 |
| `prefix` | string | `""`: none | put before every name, with a dot between unless it ends in one |

Refused at creation with `InvalidArgumentError` naming the parameter: an empty `objects`;
`features` empty, with an unknown spelling or a repeat; `levels`, `windowPx` (also when
even) or `maximumObjectSizePx` outside their ranges; `distancesPx` empty, unparsable,
with a value outside 1 to 64, not increasing, or more than eight; one of `rangeMin` and
`rangeMax` without the other, either not finite, or `rangeMax` not above `rangeMin`. The
first tile fails as `measure.intensity`'s does when nothing is bound under `objects`, when
it was bound without a layer, and when it is not one `Int64` plane.

The typed parameters carry the range as `range(double min, double max)`; the bag carries
the two keys, both present or both absent (the catalog describes them as optional reals
without a default).

### 5.2 Quantisation

A plane's samples under an object are quantised to `levels` grey levels for Haralick and
Entropy. With no range given, the object's own finite minimum `lo` and maximum `hi` span
the levels; with a range given, `lo = rangeMin`, `hi = rangeMax` and samples outside are
clipped to the ends. The level of a sample v is `floor((v - lo) / (hi - lo) * levels)`,
clamped to `levels - 1` (so `hi` falls in the top level). When `hi == lo` every sample is
level 0. NaN samples are not part of the object for any texture figure: a pair, an LBP
neighbourhood or a window that contains one is skipped. LocalBinaryPatterns and LocalStdDev
work on the raw samples and do not quantise.

### 5.3 Haralick (`Haralick`)

For each offset distance d in `distancesPx`, the grey-level co-occurrence matrix over the
four offsets (d, 0), (d, d), (0, d) and (−d, d), each counted symmetrically (both orders),
over every pair of pixels that are **both in the object**, then normalised to sum 1. Per
direction with at least one pair, the thirteen statistics of Haralick, Shanmugam and
Dinstein (1973), entropies in bits (log base 2, 0 · log 0 = 0), with p(i, j) the normalised matrix, μ and σ the mean and
standard deviation of its marginal (the same for both margins of a symmetric matrix),
p<sub>x+y</sub>(k) and p<sub>x−y</sub>(k) the sum and difference distributions,
HX the marginal entropy and HXY1, HXY2 the cross entropies of the information measures:

| Name | Statistic |
|---|---|
| `angularSecondMoment` | Σ p(i, j)² |
| `contrast` | Σ (i − j)² p(i, j) |
| `correlation` | (Σ i·j·p(i, j) − μ²) / σ² |
| `variance` | Σ (i − μ)² p(i, j) |
| `inverseDifferenceMoment` | Σ p(i, j) / (1 + (i − j)²) |
| `sumAverage` | Σ k p<sub>x+y</sub>(k) |
| `sumVariance` | Σ (k − sumAverage)² p<sub>x+y</sub>(k) |
| `sumEntropy` | −Σ p<sub>x+y</sub>(k) log p<sub>x+y</sub>(k) |
| `entropy` | −Σ p(i, j) log p(i, j) |
| `differenceVariance` | Σ (k − Σ k p<sub>x−y</sub>(k))² p<sub>x−y</sub>(k): the variance of the level difference k under p<sub>x−y</sub> |
| `differenceEntropy` | −Σ p<sub>x−y</sub>(k) log p<sub>x−y</sub>(k) |
| `informationMeasure1` | (entropy − HXY1) / HX |
| `informationMeasure2` | √(1 − exp(−2 (HXY2 − entropy))) |

(`sumVariance` uses the sum average as its centre, CellProfiler's and scikit-image's
reading rather than Haralick's misprinted sum entropy. `differenceVariance` is the variance
of the difference k, the statistician's reading of Haralick's f10, not mahotas' default
variance of the probability values, which would depend on `levels`; my call.) The figure
recorded at distance d is, **per statistic**, the mean over the directions in which that
statistic is finite: a direction without a pair, or one where the statistic is undefined
(correlation where the marginal σ is 0, `informationMeasure1` where HX = 0), is left out
of that statistic's mean and the others keep their own counts; a statistic finite in no
direction records nothing, and a distance with no pair in any direction records nothing
(my call: a small or thin object keeps the figures it has rather than losing the column).
Names: `texture.<p>.haralick.<d>.<name>`, unit `Dimensionless`, where p is the
chain's plane index and d the distance as written (`texture.0.haralick.1.contrast`).

### 5.4 Local binary patterns (`LocalBinaryPatterns`)

For each pixel of the object whose eight neighbours at radius 1 are all in the object, the
code is the eight bits `neighbour >= centre`, read counter-clockwise from the right
neighbour. Uniform patterns (at most two 0/1 transitions around the circle) map to their
number of set bits, 0 to 8; every other pattern to bin 9: the rotation-invariant uniform
mapping (Ojala, Pietikäinen and Mäenpää, 2002, `riu2`). The ten bins, each the fraction of
the counted pixels, are `texture.<p>.lbp.<bin>`, `Dimensionless`; an object with no counted
pixel records nothing.

### 5.5 Entropy (`Entropy`)

The Shannon entropy, in bits, of the object's quantised level histogram (§5.2):
`texture.<p>.entropy`, `Dimensionless`; 0 for a uniform object; nothing for an object
without a finite sample.

### 5.6 Local standard deviation (`LocalStdDev`)

For each pixel of the object whose `windowPx` × `windowPx` window centred on it lies
wholly in the object, the population standard deviation of the window's raw samples; the
figure is the mean over the counted pixels: `texture.<p>.localStdDev`, unit `Intensity`
(it is in the plane's units). Nothing when no window fits. Computed in O(1) amortised per
pixel with running column sums over the object's bounding box (memory linear in the box
width), not by a fresh sum per window.

### 5.7 Ownership, truncation, order

As `measure.intensity`: the tile whose core holds the anchor measures the object over every
pixel of the halo'd rectangle that carries the anchor; a truncated object (a pixel on a
halo side that lies inside the level) is counted through `countTruncatedObjects()` and
records nothing; an anchor on or beyond the level's edge is judged at the level's last
column or row; the run's restriction admits by anchor. The walk yields each owned object's
bounding box as well. Then, per plane and per untruncated object, the figures are computed
sequentially over the object's box, membership tested against the anchor raster, in fixed
buffers reused across objects: four co-occurrence matrices of `levels²` doubles, the level
histogram, the ten LBP bins, the column sums. The selected features alone are computed.
Everything a run could refuse is checked before anything is asserted.

### 5.8 The shared helper

`src/algorithm/measure/detail/owned_objects.{hpp,cpp}` (not exported): the anchor-raster
binding check (`boundObjects`), the pass-through, `collectOwned` (with the bounding box
of each owned object), the truncation marking against the level, `forEachOwned`, the
anchor decoding and `ObjectId::fromAnchor`. `measure.intensity` calls it for its walk and
keeps its `Accumulator` and `assertPlane`; its tests, unchanged, guard the refactor. The
helper carries no texture or intensity knowledge.

### 5.9 Working set

Per pixel of the halo'd tile: the map of the owned objects (node, anchor, box, truncation
flag, bucket), in the worst case of one object per pixel, plus the column sums (3 doubles
per column of the box, at most the halo width, so within the per-pixel term). Per tile: the
four matrices `4 · levels² · 8`, the histograms, the measurement names. The builder sets
the constants from the meter, as `measure.intensity`'s were set, and the meter test asserts
the declaration covers the measured peak.

### 5.10 Catalog description

The `BuiltinDescription` names every figure family, the per-object quantisation and the
range override, the directions being averaged, that only pixels inside the object count,
and the known limit of the declared size, in the wording of `measure.intensity`'s.
Correctness reference: "Analytic: per-object double reference over the pixels the anchor
raster assigns; Haralick et al. 1973, Ojala et al. 2002". Complexity: "O(n · (offsets +
window)) in the halo pixels plus O(k · levels²) in the objects owned".

## 6. Tests (`tests/algorithm/test_measure_texture.cpp`, harness as `test_measure_intensity.cpp`'s)

A per-object double reference in the test: brute force over the object's pixel set (the
GLCM by enumerating every pair, the LBP by enumerating every pixel, the windows by a fresh
sum each), so the operation's sequential buffers are checked against an independent
computation.

- Random discs with random samples in three planes match the reference in every figure at
  tolerance 1e-9 relative; the same at tile sizes 16, 37 and 256.
- Analytic values after the direction averaging: a two-level checkerboard of odd side
  (so the diagonal pairs split evenly between the levels) at distance 1 has contrast
  `(levels − 1)² / 2` (the axial directions `(levels − 1)²`, the diagonals 0), correlation
  0 (−1 axially, +1 diagonally), angular second moment 0.5 and entropy 1 bit in every
  direction, and its grey-level entropy is 1 bit; a T of one-pixel-wide bars (a horizontal
  bar of one level, a stem of the other hanging from its middle) has σ = 0 in the
  horizontal direction only (every horizontal pair lies in the bar) and one pair in each
  diagonal direction (bar to stem), so its correlation is the mean of three directions
  while its contrast is the mean of four; a uniform object has contrast 0, entropy 0, no correlation, LBP bin 8 = 1 (every
  neighbour equal counts as set), local standard deviation 0; a vertical two-tone edge has
  a known LBP histogram by hand.
- Per-object quantisation: a half-contrast copy of an object scores the same Haralick
  figures as the original; with `range(0, 255)` they differ.
- Two distances record two name sets; `features` restricts what is recorded; a pair
  that reaches outside the object is not counted (a two-pixel-wide object at distance 2
  records nothing in the horizontal direction and something in the vertical).
- NaN samples: a NaN in a window or a pair skips it; an all-NaN object records nothing.
- Truncation, the declared size, the level's edge, the restriction by anchor: the
  `measure.intensity` cases repeated in brief (one test each).
- Prefix and names; the unit of `localStdDev` is `Intensity`, the rest `Dimensionless`.
- Refusals at creation, one per row of §5.1's list; binding refusals on the first tile.
- `MeasureTexture.WorkingSetIsDeclared` in `test_working_set_segment.cpp`.
- `tests/workspace/test_measure_stage.cpp`: objects imported from a label mask get texture
  figures in a deconvolved plane (one test beside `ImportedObjectsMeasuredInADeconvolvedPlane`).
- `measure.intensity`'s existing tests pass unchanged after the refactor.

Requirement tags: UR-SEG-19 (new), UR-SEG-14, UR-ALG-6, UR-QA-2.

## 7. Documents

- `docs/requirements.md` 0.39: **UR-SEG-19 (Should)**, texture under the objects of another
  layer, with the acceptance above; the thirty-seven count in the changes note and the
  open-question row; the list of operations at line ~127.
- SDS `06-algorithm.md`: a `measure.texture` entry in §6.8 after `measure.intensity`
  (signature, what it stores, quantisation, the shared walk), rows in the parameter table
  (§6.2), the working-set table, the correctness table (§6.9) and the §6.10 table with the
  count text; `08-class-diagrams.md` mentions the second measure operation; `04-workspace.md`
  at the measuring-stage note if it names only `measure.intensity`.
- `docs/algorithms/texture.md`: the four families, formulas, quantisation, the names, the
  limits (declared size; a thin object has few pairs and windows).
- `docs/traceability.md`: the new test file's rows and UR-SEG-19.
- `README.md` (the operation list) and `docs/project.md` (the known limit shared with
  `measure.intensity`).
- `docs/roadmap-mcp.md` row 3.1: the per-object half done, the texture planes follow; and
  the 2.5 row's "bindings follow" becomes "bindings shipped" (folded in, no docs-only push).

## 8. Left to the builder

- The helper's exact interface; the matrix layout; how the direction loop and the
  symmetric counting are arranged; the running-sum scheme for the windows.
- The working-set constants, from the meter.
- Whether the reference in the test shares the quantisation code with the operation (it
  should not: the reference is independent, a deliberately naive formula).
- The wording of the catalog description within §5.10's content.

## Calls made in this document (to check while reading)

- Default `distancesPx` is `"1"`, one offset, so the default stage records 13 Haralick
  figures per plane rather than 39; scales are opt-in through the parameter.
- `levels` defaults to 8 (CellProfiler's default) and is capped at 64, which bounds the
  four matrices at 128 KB.
- Haralick's four directions are averaged per statistic over the directions where it is
  finite; there is no per-direction output.
- `differenceVariance` is the variance of the level difference (not mahotas' default).
- LBP is the fixed 8-neighbour radius-1 `riu2` histogram, ten bins as fractions.
- Entropies in bits.
- `localStdDev` carries the `Intensity` unit; everything else `Dimensionless`.
- `windowPx` defaults to 5, odd, 3 to 31.
- NaN pixels are treated as outside the object for every texture figure.

## As built

Where the build departs from the text above, or settles what it left open:

- The running sums of `localStdDev` take each sample less the mean of the object's finite
  samples (§5.6). The variance from one pass over the samples themselves cancels
  catastrophically when they are far larger than their deviation. The reference tests
  accept an error of 1e-7 times the object's sample range, absolute, on this figure,
  beside the 1e-9 relative of the others (§6).
- An object without a finite sample in a plane records nothing for any family in that
  plane (§5.2). So an object whose samples are all infinite gets no LBP histogram either.
- `informationMeasure2` takes HXY2 − entropy as 0 when rounding leaves it slightly
  negative (§5.3). The root turns a rounding error of 1e-16 into 1e-8, so the tests accept
  1e-7 absolute on it.
- The names carry the parsed distance, not its spelling (§5.3): the distance `"01"` is
  named `1`.
- The T-shaped test object has one pair in each diagonal direction, from the bar to the
  stem, so its correlation is the mean of three directions (§6).
- The working set is 114 bytes per pixel of the halo'd tile, and per tile
  512 + (13 D + 16) · (216 + 2 P) + 40 L + 32 L² for D distances, a prefix of P bytes with
  its dot and L levels (§5.9). The bounding box in the shared walk raised the per-pixel
  figure of `measure.intensity` from 120 to 152.
- That is 27% more for `measure.intensity`, which does not use the box. A run near the
  memory ceiling, at `maximumObjectSizePx` 4096 for example, can be refused where it fitted
  before. Keeping the box as four `int32_t` would shrink it, and is a follow-up.
- The complexity wording of §5.10 was corrected to match §5.6: the running sums make the cost
  of `localStdDev` independent of the window's side, and the `levels²` term is per distance.
  The catalog says "O(n · offsets) in the halo pixels for the pairs, O(n) for the windows and
  patterns, plus O(k · distances · levels²) in the objects owned", with offsets = 4 ·
  distances.
- The level of a sample is computed as `floor((v - lo) * levels / (hi - lo))` (§5.2).
  Dividing first rounds twice and puts a sample on a level's boundary one level low for some
  `levels` that are not powers of two. Where the product is more than a double can hold, the
  division comes first.
