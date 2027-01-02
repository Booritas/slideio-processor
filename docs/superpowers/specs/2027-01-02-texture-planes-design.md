# Texture planes (`pixel.texture`) — design

Date 2027-01-02. Roadmap 3.1, the per-tile half. The per-object half is `measure.texture`
(`2027-01-01-texture-measurements-design.md`, library main e7eb7b7).

## 1. Intent

A windowed pixel operation that turns one intensity plane into full-resolution texture planes:
at every pixel, statistics of the window centred on it. Later stages threshold and segment the
planes (tumour–stroma and similar region maps), and the feature conventions (roadmap 6.1) and
the tile labeller (6.2) read them as per-pixel features. The user chose this form over a coarse
per-tile grid: the planes are ordinary rasters the pipeline, the store, the viewer and the
exporters already handle.

## 2. Goals, non-goals, anti-goals

Goals: the same four families as `measure.texture` (Haralick co-occurrence statistics at chosen
distances, rotation-invariant uniform local binary patterns, grey-level entropy, local standard
deviation), computed over a square window at every pixel of the analysis level; tile-invariant
by construction; figures that agree with `measure.texture` on the same pixels and quantisation;
a compact default plane set with the full set reachable (user ruling 2027-01-02).

Non-goals: per-window (adaptive) quantisation; a stride or a coarse grid; plane names stored
with the raster (rasters carry none; the order is documented); colour texture (one input plane);
the bindings (a follow-up: they need only the pin, a catalog test, a stage test and a README
bullet, as the `measure.texture` follow-up did).

Anti-goals: a plane whose value depends on the tile grid; an operation that silently drops
planes when the list repeats a name; NaN where a figure is defined.

## 3. Constraints

- The framework's operation contract (`include/slideio/processor/pipeline/operation.hpp`): a
  `Joint` operation with `outputPlaneCount(n)`; `outputType()` must not throw; pixels of the
  halo rect beyond the level read as zero, and `levelRectAtLevel()` tells the level's edge.
- Output through `detail::writeFloatResult` conventions: Float64 for Float64 input, else
  Float32 (`detail::floatFilterOutputType`).
- The memory ceiling: the working set is declared per halo'd pixel and per tile and is metered.
- GCC/Clang `-Werror`; the data-only build must still compile (no new dependency).

## 4. Approaches

- **One operation, `pixel.texture`, a plane per selected feature (chosen by the user).** One
  vocabulary, one stored raster per stage, figures by the kernels `measure.texture` uses.
- Four small operations (`pixel.haralick`, `pixel.lbp_histogram`, `pixel.local_entropy`,
  `pixel.local_std`): simpler each, but chains are linear, so one raster could not hold planes
  from two of them and a region map would need a stage per family. Not built.
- Reusing `measure.texture` per pixel: it walks objects, not windows. Not applicable.

## 5. The operation

### 5.1 Identity

`pixel.texture`: `ChannelArity::Joint`; exactly one input plane (`outputPlaneCount(n)` throws
`InvalidArgumentError` "`pixel.texture`: takes one input plane, got n" for n ≠ 1); halo
`Halo::uniform(windowPx / 2)`; `tileRequirement()` Halo; `supportedTypes()` every sample type
except Int64 and UInt64 **and, when no range is given, except Float32 and Float64** (see 5.3:
a Float plane has no type range to quantise over, so the run is refused at validation with the
framework's unsupported-type error, which names the types accepted); `outputType()` as
`detail::floatFilterOutputType`; `producesObjects()` false; `readsSceneInput()` false.

### 5.2 Parameters

| Key | Type | Default | Range / refusal |
|---|---|---|---|
| `features` | string list | `haralick.contrast,haralick.inverseDifferenceMoment,haralick.angularSecondMoment,haralick.entropy,entropy,localStdDev` | see 5.4; empty or unknown word refused |
| `levels` | int | 8 | [2, 64] |
| `rangeMin`, `rangeMax` | double | none | both or neither; finite; `rangeMin < rangeMax` |
| `distancesPx` | string list | `1` | 1–8 strictly increasing integers in [1, 64], each `< windowPx` |
| `windowPx` | int | 15 | odd, [3, 63] |

Refusals read `pixel.texture: parameter '<key>' <what is wrong>`, as the other operations'.
`distancesPx` names use the parsed integer (`01` → `1`), as `measure.texture` does. The typed
C++ surface is `PixelTextureParameters` with setters `features`, `levels`, `range(min, max)`,
`distancesPx`, `windowPx`, and `makePixelTexture(...)`, mirroring `MeasureTextureParameters`.

### 5.3 Quantisation

A sample's level is `floor((v − lo) · levels / span)` clamped to `[0, levels − 1]` (multiply
first; fall back to dividing first when the product is not finite), exactly as `measure.texture`
computes it since e7eb7b7. `lo`/`hi` are `rangeMin`/`rangeMax` when given; otherwise the input
type's full range (UInt8 0..255, Int8 −128..127, UInt16 0..65535, Int16, Int32, UInt32). Samples
outside the range are clipped to it, ±infinity included (so an infinity lands in the lowest or
highest level, as in `measure.texture`). Only a NaN sample is "not a sample", left out of every
window it would fall in. Per-window ranges are deliberately not offered: they make flat regions noisy and a
plane's meaning vary from pixel to pixel.

### 5.4 Features and plane order

`features` is a comma-separated list of words; spaces around words are ignored; a repeated
word (or a word covered by a block already named) is refused, naming it.

| Word | Planes |
|---|---|
| `haralick.<stat>` | one per distance, `<stat>` one of the thirteen names of `measure.texture` (`angularSecondMoment`, `contrast`, `correlation`, `variance`, `inverseDifferenceMoment`, `sumAverage`, `sumVariance`, `sumEntropy`, `entropy`, `differenceVariance`, `differenceEntropy`, `informationMeasure1`, `informationMeasure2`) |
| `haralick` | all thirteen, one set per distance |
| `lbp.<b>` | one, `<b>` in 0..9 |
| `lbp` | all ten bins |
| `entropy` | one |
| `localStdDev` | one |

Whatever the list's order, the output planes come in the **canonical order**: for each distance
ascending, the selected Haralick statistics in the table's order; then the selected LBP bins
ascending; then `entropy`; then `localStdDev`. The catalog description and the algorithm page
state this order; `describe` in the bindings shows the default. The default is six planes at one
distance; the full set at D distances is 13·D + 12.

### 5.5 Windows at the level edge

The window of a pixel is the `windowPx × windowPx` square centred on it, **clipped to the
level rect** (pixels of the halo beyond the level read as zero and are not samples). Every
pixel of the level gets a value: a clipped window is a smaller window, not a missing one. This
depends only on the level's geometry, so it is tile-invariant.

### 5.6 The figures at one pixel

Let W be the non-NaN samples of the clipped window, with their levels.

- **Haralick, distance d.** For each of the four offsets (d, 0), (d, d), (0, d), (−d, d), the
  co-occurrence matrix counts each pair of samples in W whose both pixels lie in the clipped
  window, symmetrically (both orders), normalised to probabilities. The thirteen statistics are
  `measure.texture`'s (`statisticsOf`: log₂, informationMeasure2 clamped at 0), and each
  statistic is the mean over the directions where it is finite; a direction with no pair
  contributes nothing. A statistic finite in no direction is **NaN** in the plane (for example
  `correlation` on a flat window). The compact default names no statistic that is undefined on a
  window with at least one pair: flat windows give contrast 0, inverseDifferenceMoment 1,
  angularSecondMoment 1, Haralick entropy 0.
- **LBP.** Each pixel of the clipped window whose eight neighbours all lie **inside the clipped
  window** and are not NaN has the riu2 pattern of `measure.texture` (bit set when neighbour ≥
  centre, counter-clockwise from the right; uniform → popcount, else bin 9); so the centres are
  the window's inner `(windowPx − 2)²` pixels, exactly the centres `measure.texture` counts for a
  square object of that side, and the halo stays `windowPx / 2`. The ten planes are the
  fractions of such pixels in each bin; with no such pixel, all ten are NaN.
- **Entropy.** Shannon entropy in bits of the level histogram of W; NaN when W is empty.
- **Local standard deviation.** Population standard deviation of W (0 for one sample); NaN when
  W is empty or holds an infinity (the variance is then not finite, and `measure.texture` leaves
  the figure out in the same case). Computed from sums of samples shifted by a per-tile constant (the mean of the
  finite samples of the halo'd block), so the one-pass formula does not cancel; the shift is
  algebraically neutral and changes a figure only at rounding level.
- A pixel whose window has no sample (all NaN) is NaN in every plane.

### 5.7 Algorithm (sliding windows)

Per tile, the operation first builds, over the halo'd block, a level byte per pixel (255 for
NaN, "not a sample"), a pattern bin byte per pixel (255 for "no pattern"), and per-column sums of the
shifted samples and their squares for the std. Then per output row it slides the window along x:

- one co-occurrence matrix per offset (levels² doubles) receives the pairs of the entering
  column and drops those of the leaving column: O(windowPx) per pixel per offset; the thirteen
  statistics are then O(levels²) per offset per pixel;
- a ten-bin pattern histogram, a levels-bin histogram and the std sums slide the same way:
  O(windowPx) per pixel.

Cost per pixel: O(4·D·(windowPx + levels²) + windowPx). At the defaults (D 1, window 15,
levels 8) about 400 operations per pixel; at levels 64 the L² term dominates (≈16 000 per
distance per pixel), which the algorithm page states with the advice to use a coarser level or
fewer levels for large windows. The window side enters only linearly.

### 5.8 Working set

Per halo'd pixel: level byte 1 + pattern byte 1 + finite flag folded into the level byte; plus
the two std column sums spread over the rows → declare **4 bytes per halo'd pixel** (an upper
bound). Per tile: 4·D·levels²·8 (matrices) + 4·D·13·8 (statistics) + (levels + 10)·8
(histograms) + 2·8·(tileWidth + windowPx) (column sums, bounded by the tile's row) + 1024. The
constants are metered by a `WorkingSetPixel` test, as the other pixel operations are.

### 5.9 Shared kernels

The statistics code moves out of `measure_texture.cpp` into
`src/algorithm/detail/texture_kernels.{hpp,cpp}` (namespace `slideio::processor::detail::texture`):
`kStatisticNames`, `statisticsOf(const double* p, int32_t levels, Scratch&)`, `kBinOfPattern`,
`kDirections`, `kNeighbours`, `entropyTerm`, the level formula `levelOf(v, lo, span, levels)`,
and `parseDistances`. `measure.texture` calls them; its tests stay green unchanged. The
refactor is its own task before the operation.

## 6. Tests

- **Brute-force reference per pixel**: an independent per-pixel window computation (clipping,
  NaNs, both families) over a 48×40 Float32 pattern with a NaN patch and a UInt8 gradient, all
  planes, two distances, windows 5 and 9, levels 8 and 22; tolerances as the `measure.texture`
  reference (1e-9 relative, 1e-12 absolute; localStdDev 1e-7·(max−min)).
- **Agreement with `measure.texture`**: a square object of `windowPx` side with a fixed range
  on both; the plane value at the object's centre pixel equals each measurement (where the
  measurement is defined); correlation NaN on the plane where the measurement is left out.
- **Tile invariance** at three tile sizes (16, 37, 256) on the reference pattern, exact equality
  for all planes but localStdDev (1e-7 relative).
- **Level edge**: a corner pixel's window is the clipped quarter; entropy from those samples
  alone; LBP fractions count only the clipped window's inner pixels (all eight neighbours inside
  the clipped window).
- **Infinities** (Float input with a range): +inf in a window lands in the top level for Haralick
  and entropy, takes part in LBP, and makes localStdDev NaN; a NaN patch is left out of every
  figure.
- **Flat and checkerboard**: flat → contrast 0, IDM 1, ASM 1, entropies 0, std 0, lbp.8 1;
  checkerboard at distance 1 → the four-direction means of `measure.texture`'s checkerboard
  test.
- **Plane order and selection**: `features="localStdDev,haralick.contrast,lbp.8"` gives three
  planes in canonical order; `haralick,lbp,entropy,localStdDev` gives 13·D + 12; repeats and a
  word covered by a block refused.
- **Types**: Float input without a range refused at validation naming the accepted types; with
  a range it runs; UInt16 quantises over 0..65535 by default.
- **Refusals**: each parameter's bounds, `distancesPx` ≥ `windowPx`.
- **Working set** declared and metered (`WorkingSetPixel`).
- **Workspace**: a tile stage storing the six default planes as a raster (`writesRaster`) over
  the nucleus fixture and reading a pixel back.

## 7. Documents

`docs/algorithms/texture-planes.md` (purpose, stage, quantisation, figures, order, limits,
tests) cross-linked from `texture.md`; requirements 0.40 with UR-SEG-20 (Should) "texture
planes", changes line; SDS 06 catalog rows (thirty-eight operations), working-set table rows,
§6.8 entry; SDS 08; traceability; README; project.md; roadmap 3.1 "done (library; bindings
follow)"; this design's As built.

## 8. Left to the builder

The sliding-window data layout; how the entering and leaving columns' pairs are enumerated for
the diagonal offsets; the exact `Scratch` shape; the test fixture's pattern, as long as it has
NaNs, a level edge and non-uniform texture; the header-check and registry wiring as for
`measure.texture`.

## 9. Calls made after the builder check

- LBP centres need their eight neighbours inside the clipped window, not merely inside the
  level: keeps the halo at `windowPx / 2`, keeps the planes independent of the tile grid, and
  makes the LBP planes agree with `measure.texture` on a square object.
- ±infinity is a sample (clamped into the extreme level, compared in LBP, fatal to the local
  standard deviation), as in `measure.texture`; only NaN is left out. The shared level formula
  then means the same thing in both operations.

## As built

The text above is the design as approved. What was built differs in these points.

- **A float input without a range is refused at the first tile, not at validation** (§5.1,
  §5.3, §6). The catalog requires `supportedTypes()` to be the same for every instance of an
  operation, whatever its parameters, and neither `outputType()` nor `resolveForRun()` sees
  the input type with the parameters. So the float types are in `supportedTypes()`, and the
  first tile throws `UnsupportedDataTypeError` naming the type, `rangeMin` and `rangeMax`.
  This holds for `Float16` too, which §5.1 does not name.
- **The working set is 8 bytes per halo'd pixel**, and per tile
  32 · D · L² + 416 · D + 8 · (L + 10) + 1024 for D distances and L levels (§5.8). There are no
  column sums per tile: the figures of the `windowPx` columns of one window are kept, 24 bytes
  each, and the per-pixel figure covers them. The closest measured peak is 528 076 of the
  1 049 040 bytes declared, at 64 levels, a window of 63, seven distances, all families and a
  tile of 64 pixels.
- **`localStdDev` has no per-tile shift** (§5.6, §5.7). Each column of the window keeps the
  count, the mean and the sum of squared deviations of its own samples (Welford). The columns
  are merged in window order, left to right, afresh at every pixel. The cost is still linear in
  the window's side. With the shift, one extreme sample in a tile spoiled the figure of windows
  that did not hold it.
- **`localStdDev` is the same bit for bit at every tile size**, like the other planes, rather
  than within 1e-7 (§6). A flat window gives exactly 0 for every input type.
- **The tests' scenes are `Float64` and `UInt8`, not `Float32`** (§6). A `Float32` plane cannot
  hold a relative 1e-9. For the `Float32` planes of the `UInt8` scene the tolerance is wider by
  half a unit in the last place.
- **`localStdDev` is over the window's samples that are not NaN**, while `measure.texture`
  averages whole windows inside the object and leaves the figure out when none fits. The two
  agree on a square object without NaN (§6). The algorithm page states the difference.
- **The stored-raster test gives a range** (§6). `pixel.colour_convert` writes `Float32`, so the
  chain of colour conversion and `pixel.texture` needs one. It runs over the slide of nine dark
  discs on white, whose background is flat.
