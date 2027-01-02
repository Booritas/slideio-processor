# Spot and punctum detection per nucleus: `measure.spots` — design

Date 2027-01-02. Roadmap `docs/roadmap-mcp.md` item 3.2, phase 3 (object and tile features). Depends
on 1.2 (`pixel.blob_response`, `segment.local_maxima`, page `docs/algorithms/nucleus-seeding.md`)
and follows the per-object measuring template of `measure.intensity` and `measure.texture`
(`docs/superpowers/specs/2027-01-01-texture-measurements-design.md`).

## 1. Intent

FISH and RNAscope read-outs are counts of dots per nucleus and per channel: gene copies against a
centromere probe, transcripts per cell, and the ratios between them. `measure.spots` measures, under
each object of an existing layer, the number of scale-normalised Laplacian-of-Gaussian local maxima
of each input plane that fall on the object's pixels, the sum and mean of the plane's value at those
maxima, and the count ratios of named plane pairs, and asserts the figures on the object. Decisions
taken in the conversation: counts plus peak intensity (not counts alone, and no spots layer); one
operation rather than a composition of the 1.2 chain with a new anchor counter.

## 2. Goals, non-goals, anti-goals

Goals:
- Per object and per input plane: the count of spots, the sum and the mean of the plane's sample at
  the spot pixels; per named plane pair: the ratio of the counts.
- The spots are exactly the objects `pixel.blob_response` followed by `segment.local_maxima` with
  the same parameters would emit, restricted to the object's pixels (§5.6): the same response, the
  same detector, the same edge rules, so the 1.2 page's sizing advice applies unchanged.
- Exact under tiling: every figure bit-identical whatever the tile size.
- One stage for all channels; nothing stored but the figures.

Non-goals: a spots layer or any per-spot record (a user who wants to see the dots runs the 1.2 chain
on the same planes); spot area, cluster splitting or integrated spot intensity; a difference-of-
Gaussians response; a typed helper in the bindings (the bindings follow-up binds the operation by
name, as for `measure.texture`); a viewer overlay.

Anti-goals: a count that depends on the tiling; a spot counted twice or assigned to two objects;
a figure asserted on a truncated object.

## 3. Constraints

- Exactness under tiling (UR-SEG): the tile whose core holds the anchor measures the object; the
  object's pixels may lie up to `maximumObjectSizePx + 1` beyond the tile, and a maximum there is
  decided from its whole suppression window, whose response needs the kernel's reach. The halo is
  `maximumObjectSizePx + 1 + minimumDistancePx + ⌈3 · sigmaMaxPx⌉` (§5.2). Nothing else reaches
  outside.
- The operation sees pixels, not geometry: an object is the set of pixels of the halo'd tile whose
  anchor-raster value is its packed anchor; the known limit of `measure.intensity` (parts farther
  apart than the declared size are measured over the visible part and not counted truncated) applies.
- A figure that is not finite is left out, as `measure.intensity` leaves it out.
- The response and the detector are the code of 1.2, shared, not copied: the LoG scale set and the
  `slidingFirst` detector move into `src/algorithm/detail/` helpers that `pixel.blob_response`,
  `segment.local_maxima` and `measure.spots` call; the two existing operations keep their behaviour
  byte for byte and their tests guard the refactor.
- The working set is declared and metered (`tests/algorithm/test_working_set_segment.cpp`).
- GCC/Clang `-Werror`; no new dependency; the data-only build unaffected.
- The v1 catalog count moves from thirty-eight to thirty-nine (SDS 06 §6.10, the requirements'
  open-question table) with a requirements amendment (0.41, UR-SEG-21).

## 4. Approaches considered

1. **One per-object operation `measure.spots`** (chosen): per tile and per plane, the response over
   the tile grown by the object margin and the suppression distance, the detector over the tile grown
   by the object margin, each maximum assigned to the object whose anchor its pixel carries. One
   filter pass per plane per tile whatever the object density.
2. **Compose the 1.2 chain with a new anchor counter**: `pixel.blob_response` → `segment.local_maxima`
   per channel makes a spots layer; a new measurer counts another layer's anchors inside each object.
   Most code reused, but two stages per channel and one stored object per dot, on slides with
   millions of dots. Declined by the user.
3. **Per-object filtering inside the object's box** (a variant of 1): the LoG recomputed per object
   over its box grown by the reach. Same figures, but dense nuclei make the boxes overlap, so the
   filter runs several times over the same pixels. Not built.

## 5. The operation `measure.spots`

Catalog name `measure.spots`; `ChannelArity::Joint`; passes its input planes through unchanged (as
`measure.texture` does); any number of input planes of one type (`requiresUniformTypes()` true, as every measuring
operation: the pass-through output has one type); Int64 and UInt64 are not in `supportedTypes()`, so
the framework refuses them when it validates the run, as for `pixel.blob_response`; typed factory `makeMeasureSpots(const MeasureSpotsParameters&)` in
`include/slideio/processor/algorithm/measure/measure_spots.hpp`.

### 5.1 Parameters

| Key | Type | Default | Range | Meaning |
|---|---|---|---|---|
| `objects` | string | required | a bound auxiliary raster | the measured layer, bound as the raster of its objects' anchors (`LayerRasterContent::ObjectAnchor`) |
| `sigmaMinPx` | real | 2.0 | finite, ≥ 0.5 | as `pixel.blob_response` |
| `sigmaMaxPx` | real | 2.0 | finite, ≥ `sigmaMinPx`, equal when `scales` is 1, kernel ≤ 1025 | as `pixel.blob_response` |
| `scales` | int | 1 | 1 to 16 | as `pixel.blob_response` |
| `polarity` | enum | `Bright` | `Bright`, `Dark` | as `pixel.blob_response` |
| `minimumDistancePx` | int | 5 | 1 to 4096 | as `segment.local_maxima` |
| `minimumValue` | real | 0.0 | finite | the response floor, as `segment.local_maxima` |
| `ratios` | string | `""` | pairs `p/q` separated by commas, without spaces; p, q plane indices from 0, p ≠ q, no pair twice | the count ratios to assert |
| `maximumObjectSizePx` | int | 256 | 1 to 4096 | as `measure.intensity` |
| `prefix` | string | `""` | any | goes before every name, with a dot |

Refusals at construction: `measure.spots: parameter '<key>' <rule>`, in the wording of the two source
operations. A plane index in `ratios` at or beyond the input plane count is refused at the first tile
(the plane count is unknown before): `measure.spots: parameter 'ratios' names plane 3, but the input
has 2 planes`.

### 5.2 The response

For each input plane, exactly plane 0 of `pixel.blob_response` with the same `sigmaMinPx`,
`sigmaMaxPx`, `scales` and `polarity`: the scale-normalised Laplacian of Gaussian per scale through
the shared separable passes, the largest over the scales, the smallest scale winning a tie, NaN
handled as the 1.2 code handles it, **and rounded as the chain stores it**: for every input type but
Float64 the response is rounded to Float32 before the detector sees it (`pixel.blob_response` writes
Float32 there and `segment.local_maxima` compares the stored values), Float64 kept exact; without the
rounding two responses that differ in double could tie in the chain and the spot positions would
differ (§5.6). Computed over the rect R = tile grown by
`maximumObjectSizePx + 1 + minimumDistancePx` (clipped to nothing: the halo'd input covers R grown by
the kernel reach, the engine supplies the halo). `SeparableFilter::apply` takes R as its output rect
and the halo rect as its input rect; the input holds R grown by the radii by construction of the halo.

### 5.3 The detector and the assignment

Exactly `segment.local_maxima`'s `mark()` over R: pixels beyond the level are NaN and never come
first; the total order is response descending, then row-major position; a pixel is a maximum when it
comes first in its `(2 · minimumDistancePx + 1)²` window and its response exceeds `minimumValue`.
Maxima are decided on R's inner rect, the tile grown by `maximumObjectSizePx + 1`, where every
window lies inside R. A maximum at a pixel is a spot of the object whose packed anchor the anchor
raster carries at that pixel; a pixel with no anchor (the raster's −1; 0 is the anchor at the
origin) is nobody's spot. Spots are gathered per
owned object by walking the inner rect once (`owned::forEachOwned` over the inner rect with the
mark plane in hand, or an equivalent pass), so a spot is counted once and for one object.

### 5.4 Figures

Per input plane p (from 0) and per owned, untruncated object, after the prefix:

| Name | Value | When left out |
|---|---|---|
| `spots.<p>.count` | the number of spots | never (0 is asserted) |
| `spots.<p>.peak.sum` | the sum of the plane's sample at the spot pixels | not finite |
| `spots.<p>.peak.mean` | that sum over the count | count 0, or not finite |
| `spots.ratio.<p>.<q>` | `spots.<p>.count / spots.<q>.count` for each pair `p/q` of `ratios` | `spots.<q>.count` is 0 |

The sample at a spot pixel is the input plane's own value there (the intensity, not the response), read
as a double. A NaN sample never hosts a maximum (its response is NaN). An infinite sample behaves as
in the chain: its own response is NaN (the centre-subtracting passes give inf − inf), so it hosts no
spot, while neighbours can take an infinite response and become spots with finite samples; the
operation does not second-guess that (§5.6 holds), and only a sum that is not finite (overflow) is
left out. An object with no pixel in the tile records
nothing here, as nowhere.

### 5.5 Ownership, truncation, order

As `measure.texture` §5.7, but over the **inner rect** I = tile grown by `maximumObjectSizePx + 1`,
not the full halo rect: `owned::visiblePixels`, `owned::collectOwned` and `owned::markTruncated` take
I (the helpers take the rect as a parameter, or gain one), so an object with a pixel on a side of I
that lies inside the level is truncated and records nothing. With the wider halo the full rect would
let an object leave I unnoticed and lose the spots in the outer band, a count that depends on where
the tile falls. `owned::boundObjects`, `countTruncatedObjects`; an anchor on or
beyond the level's edge is judged at the level's last column or row; the run's restriction admits by
anchor. Everything a run could refuse (the binding, the types, the `ratios` plane indices) is checked
before anything is asserted. Planes are processed one after the other in fixed buffers; for each plane
the counts and sums are accumulated per owned object in the walk, then the figures of every object are
put through the annotation sink, plane by plane, ratios last (they need every plane's count, so the
counts of the planes named in `ratios`, known at construction, are kept per object across planes:
one int64 per such plane per owned object; the other planes' figures are put as soon as the plane is
done).

### 5.6 The agreement property

Over a whole level, the set of pixels `measure.spots` counts as spots of some object equals the set of
one-pixel objects `pixel.blob_response` → `segment.local_maxima` (same sigma set, polarity, distance
and floor) emits, intersected with the pixels of the measured layer's objects. This holds because the
response and the detector are the same functions of the same windows, both tile-invariant, and the
assignment reads the same anchor raster. The test of §6 checks it.

### 5.7 Working set

Per pixel of the halo'd tile: the response over R (8), the two separable pass outputs (16), the
detector's values (8), `rowFirst` (4) and mark (1), the filter's own working set (at most
⌈8 · (bv + 1) / bv⌉ per pixel of the grown rect, `SeparableFilter::workingSetBytesPerPixel`) and,
in the worst case of one object per pixel, the owned-object node with its sums and the counts of the
`ratios` planes (the plane count is unknown when the working set is declared; the ratio planes are not).
Per tile: the sliding window (`max(width, height)` int32), the measurement names, the allocator
overhead of the blocks. The builder sets the constants from the meter, as `measure.texture`'s were
set; the meter test asserts the declaration covers the measured peak at a large configuration
(`maximumObjectSizePx` 256, distance 16, sigma 8, three planes).

### 5.8 Catalog description

Summary: "Counts the blob-response local maxima of each plane under each object of another layer,
with the sum and mean of the plane at those pixels and the count ratios of named plane pairs, and
asserts the results on the objects." Validation: "Analytic: synthetic dots of known position and
height give exact counts, sums and means; equal to `pixel.blob_response` → `segment.local_maxima`
restricted to the objects' pixels on a random scene; tile-invariant." Complexity: "O(n · (k + 1)) per
plane for n halo'd pixels and kernel length k: the separable passes per scale, then the O(n) sliding
detector." Requirements: UR-SEG-21.

## 6. Tests (`tests/algorithm/test_measure_spots.cpp`, harness as `test_measure_texture.cpp`'s)

Scenes through `ts::makeSyntheticScene` with a sample function; objects through
`ts::AnchorSource` bound as the auxiliary raster; figures through the recording annotation sink;
`runEagerAll` at several tile sizes. Dots are Gaussian bumps of known height and sigma 2 on a flat
background (height h at the centre: the peak sample is exactly background + h when the centre is a
pixel).

- `CountsTheDotsInsideEachDisc`: three discs with 0, 2 and 5 dots, one plane; counts exact,
  `peak.sum` and `peak.mean` exact (the centre samples), the disc without dots asserting count 0 and
  no mean.
- `ADotOutsideEveryObjectIsNotCounted`, `ADotOnTheBoundaryBelongsToThePixelsOwner` (the anchor
  raster decides; a dot whose centre pixel is the object's outermost pixel counts, one pixel further
  out does not).
- `TwoPlanesAndRatios`: two planes, `ratios("0/1,1/0")`; `spots.ratio.0.1` = 2/4 = 0.5 and
  `spots.ratio.1.0` = 2; an object with `spots.1.count` 0 leaves `spots.ratio.0.1` out and asserts
  `spots.ratio.1.0` 0.
- `TheFloorDropsDimDots`, `TheDistanceMergesCloseDots` (two dots 3 px apart with distance 5: one
  spot, the brighter), `DarkPolarityFindsDarkDots`.
- `AgreesWithTheSeedingChain`: a random scene of dots over random discs, two sets of parameters;
  the chain's objects (`runEagerObjects`) whose centroid pixel carries an anchor, grouped by anchor,
  equal the counts, and their centre samples sum to the sums.
- `InvariantAtThreeTileSizes`: every figure bit-identical at tiles 32, 64 and 256.
- `ATruncatedObjectRecordsNothing` (the size cap), `AnObjectLeavingTheInnerRectIsTruncated` (an object
  wider than `maximumObjectSizePx + 1` but narrower than the halo, placed so it crosses the inner rect's
  side and not the halo's: truncated, nothing asserted, counted), `AnAnchorBeyondTheLevelEdgeIsJudgedAtTheEdge`
  (as `measure.intensity`'s), `ADotAtTheLevelEdge` (a dot whose window leaves the level is still
  a maximum when it comes first among the pixels inside: the beyond-level NaN rule).
- `NaNSamplesHostNoSpot`, `AnInfiniteSampleIsNoSpotItself` (the pixel hosts no spot; the figures equal
  the chain's on the same scene, through the agreement helper).
- Refusals: every parameter rule of §5.1; `ratios` with a repeated pair, `p/p`, a non-integer;
  a plane index beyond the input at the first tile; Int64 input refused at validation through
  `supportedTypes()`.
- Registry: `pixel.blob_response` and `segment.local_maxima` tests unchanged and green after the
  refactor (their existing files); `tests/algorithm/test_registry.cpp` support matrix; header check
  `tests/pipeline/header_check/check_algorithm_measure_spots.cpp`.
- `tests/algorithm/test_working_set_segment.cpp`: `MeasureSpots.WorkingSetIsDeclared`.
- `tests/workspace/test_measure_stage.cpp`: `SpotsStage.CountsAreStoredOnTheLayer`: a blob slide
  with dots drawn inside the discs (`writeBlobSlide` extended, or a new writer), a nuclei layer from
  the existing chain, a stage `measure.spots` over the grey plane with a range-free LoG (any type),
  read back `spots.0.count` per object.

## 7. Documents

`docs/algorithms/spots.md` (purpose, response and detector by reference to nucleus-seeding.md,
figures, assignment, edges, sizing: sigma = dot radius / √2 in analysis-level pixels, the distance
below the smallest dot spacing, the floor from a negative control, ratios, limits: clustered dots
within the distance count once, dots on the boundary go by the pixel's owner, an object larger than
the cap records nothing); `docs/algorithms/nucleus-seeding.md` see-also; `docs/requirements.md`
0.41 with UR-SEG-21 (Should) after UR-SEG-20 and the open-question row (thirty-nine); SDS 02, 06
(§6.2 rows, working-set row, §6.8 entry, §6.9 reference row, §6.10), 08, README (thirty-nine);
`docs/traceability.md`; `README.md`; `docs/project.md`; `docs/roadmap-mcp.md` row 3.2 done and row
3.1 reworded "*Done (library and bindings).*"; `include/.../measure_spots.hpp` `///` docs.

## 8. Left to the builder

The names and files of the two shared helpers (the LoG scale set with its passes; the strict
detector over a value plane with the beyond-level rule) and how `pixel.blob_response` and
`segment.local_maxima` call them without changing behaviour; the per-object accumulator's layout;
the exact dot heights and positions of the synthetic scenes; the working-set constants from the
meter; the order of the refusal checks at the first tile.

## Calls made in this document (to check while reading)

- The peak figures use the plane's sample at the maximum, not the response.
- `spots.<p>.count` 0 is asserted; the mean is left out at 0; a ratio is left out when its
  denominator is 0 (the numerator 0 is asserted as 0).
- Ratio names are `spots.ratio.<p>.<q>`, dots only, no slash in a measurement name.
- The `ratios` plane indices are refused at the first tile, as `pixel.texture` refuses a Float range.
- The 1.2 code is shared by refactor, not copied; its tests guard the move.
- The halo grows with the size cap, the distance and the reach; nothing is clipped at the level edge
  beyond the detector's NaN rule.

Calls made after the builder check (the builder's questions, settled here):
- Ownership, visibility and truncation are judged on the inner rect (tile + `maximumObjectSizePx + 1`),
  not the full halo rect, so the size cap keeps its meaning and no spot in the outer band is lost.
- The response is rounded to Float32 before the detector for every input type but Float64, exactly as
  the chain stores it, so the agreement property is exact.
- An infinite sample behaves as in the chain (no spot at the pixel, possibly spurious neighbours); no
  extra rule; only a non-finite sum is left out.
- One input type per stage (`requiresUniformTypes()`), as every measuring operation; Int64/UInt64 are
  refused at validation, not at the first tile.
- No anchor is the raster's −1; the counts kept across planes are those of the `ratios` planes.

## As built

The text above is the design as approved. What was built differs in these points, or settles
what it left open.

- **The helpers take the view and the walk separately** (§5.5). The anchor raster covers the
  halo'd rect, so `owned::visiblePixels` and `owned::markTruncated` take the halo rect as the view
  and the inner rect I as the walk. `owned::collectOwned` and `owned::forEachOwned` take the view
  and `Visible::pixels`, which is I clipped to the level and now in level coordinates; §5.5 says
  that `collectOwned` takes I. `measure.intensity` and `measure.texture` pass the halo rect for
  both, and the visible pixels likewise, so nothing changed for them.
- **The shared code** (§8) is `src/algorithm/detail/blob_scales.{hpp,cpp}`, the scales, their
  checks, the response and the spellings of `polarity`, and
  `src/algorithm/detail/strict_maxima.{hpp,cpp}`, the detector, which calls back once per maximum.
  The rounding of §5.2 is the filters' own `toFloat`, now exposed in `separable.hpp`.
- **One more refusal** (§5.1). The detector holds pixels as `int32` indices. A response rect of
  2³¹ − 1 pixels or more is refused with `measure.spots: the tile has too many pixels to search`,
  as by `segment.local_maxima`.
- **`ratios`** (§5.1) accepts leading zeros and compares indices by value, so `0/1,00/1` is a
  repeated pair. An index beyond an `int32` is refused at construction as no plane index. The index
  beyond the input is refused at the first tile with the text of §5.1, with or without a sink.
- **The working set** (§5.7) has no second plane of values and no mark plane: the response is
  rounded and masked in place, and the detector's callback assigns each maximum directly. Per
  halo'd pixel it is 141, plus the filter's own figure, plus 8 for each plane `ratios` names. Per
  tile it is 1792, plus 12 for each byte of the prefix with its dot.
- **The large configuration is not the worst case** (§5.7). With a size of 256, a distance of 16,
  sigmas 2 to 8 and three planes the meter measures 27 346 088 bytes, 37.8 per halo'd pixel of the
  174 declared, because the tile owns few of the halo'd pixels. The meter therefore also runs the
  narrowest halo, a size and a distance of 1 and a sigma of 0.5: 10 917 041 bytes, 153.1 per halo'd
  pixel of the 175 declared. Both are MSVC figures on a 257-pixel tile, every pixel an object.
- **`TheDistanceMergesCloseDots` uses dots and a filter of sigma 0.5** (§6). Two dots of sigma 2,
  3 pixels apart, have one response maximum at every distance, so they would not test the distance.
- **Two tests were added** (§6), because the random scene does not catch every fault. It catches a
  sum of the response in place of the sample. `AgreesWithTheSeedingChainOnTies`, 165 dots centred
  between two pixels, catches a missing rounding. `APartBeyondTheInnerRectIsNotCounted`, an object
  in two parts, catches maxima counted outside the inner rect. That second test also fixes the
  known limit of §3: such a part is neither counted nor does it make the object truncated.
- **The agreement and the invariance are tested on `Float32`, `Float64` and `UInt8`** (§6), the
  invariance on two planes and their ratios, bit for bit at tiles of 32, 64 and 256.
- **Names** (§6). The meter's test is `WorkingSetSegment.MeasureSpotsIsDeclared`, and the header
  check `check_algorithm_measure_measure_spots.cpp`.
- **The stage test** (§6) has a slide writer of its own, `writeDottedBlobSlide`: the nine dark
  discs of `writeBlobSlide`, grey 20 on white, with three squares of 3 × 3 pixels of grey 100 in
  each of the first two discs of the top row. The dots are brighter than the disc and below the
  threshold of 128 that finds the nuclei, so the polarity is `Bright`. Sigma is 1.5, the distance 3
  and the floor 10.
