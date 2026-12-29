# Blob seeding: `pixel.blob_response` and `segment.local_maxima` (roadmap 1.2)

Date 2026-12-29. Status: design, for the plan; builder check applied (§11). Repository: slideio-processor
(library); the example and README changes are a bindings plan that follows the
library merge, as the scoring chain did.

## 1. Intent

Nucleus seeds today are the local maxima of a distance transform of the nucleus
mask (`segment.watershed` with `LocalMaxima` markers). A compact clump of
touching nuclei has one distance maximum, or maxima with no dip between them, so
the watershed yields one object where there are several. Roadmap item 1.2 moves
the seeds to intensity structure: a scale-normalised blob response of the
nuclear plane (the hematoxylin optical density in brightfield, the nuclear
channel in fluorescence) peaks once per nucleus when each nucleus is a bright
blob of roughly known size with a dip in intensity between it and its
neighbour, however the thresholded mask joins them. That premise is the
feature's limit: on a mask-like plane with no dip, two discs that overlap so
far that the distance transform has one maximum give the response one maximum
too (the builder check measured it), so the gain is exactly where chromatin or
the nuclear stain is denser at the centre than at the shared boundary, which is
the usual case in H&E, IHC counterstain and DAPI.

The seeds become a layer. One stage runs today's mask chain and stores the
stained areas; a second computes the blob response and emits one point object per
local maximum; the third floods the nuclear plane inside the mask, its watershed
taking the seeds through the existing `AuxiliaryRaster` marker mode, bound as the
seed layer's `ObjectAnchor` raster. The markers change, and with them the cuts
between touching nuclei, which now follow the intensity valley; the outer outline
stays the mask's, within the limits §4.3 states. (Amended 2026-12-29 from two
stages over the distance transform with unchanged boundaries; §4.3 says why.) The
same two operations serve roadmap 3.2 (spots and puncta per nucleus), which depends
on this item.

## 2. Goals, non-goals, anti-goals

Goals.

- G1 A catalog operation `pixel.blob_response`: the scale-normalised Laplacian
  of Gaussian of plane 0 over one or more scales, the maximum over the scales
  and the scale that attained it, as two `Float32` planes.
- G2 A catalog operation `segment.local_maxima`: one object per local maximum
  of plane 0 under non-maximum suppression within a radius and above a floor, a
  one-pixel object whose anchor is the maximum, with the standard measurements
  and, opt-in, the plane means at that pixel.
- G3 Both exact at every tile size: a pixel's result depends only on the pixels
  within the operation's halo, so the seams never show (UR-PIX-1's rule for
  filters, UR-SEG-1's for segmenters).
- G4 The seeds drive the watershed without a framework change: the nuclei stage
  binds the mask layer as a `Membership` raster and the seed layer as an
  `ObjectAnchor` raster, and the watershed floods the masked intensity with
  `AuxiliaryRaster` markers. Nothing new in `pipeline` or `workspace`. (Amended
  2026-12-29 from "over the distance transform as today"; §4.3 says why.)
- G5 The nucleus example (bindings repo, second plan) gains a `--seeds blob`
  mode and reports what it does; the default stays the distance seeding, so
  nothing a user runs today changes.

Non-goals.

- A difference-of-Gaussians variant. The LoG is separable here (two Gaussian
  derivative passes per scale), so DoG saves nothing; it can be added as a
  `method` parameter later without changing the output's meaning.
- H-maxima marker control (roadmap 1.3), propagation (1.4), membranes (1.5).
- Changing `segment.watershed`'s own `LocalMaxima` detector, or its reach rule.
- Seeds that merge back: an object with two seeds is two objects, as the
  watershed decides; no post-merge.

Anti-goals.

- A result that depends on the tile size, even by one pixel. The watershed
  design (SDS 06, "Watershed, and why it is tileable after all") is the standard.
- A seed object that spans tiles or needs seam merging. One pixel never does.
- Default parameters that silently over-split: the example's defaults are
  stated with the rule that produced them, and the floor is a visible option.

## 3. Approaches considered

1. **Flood the response itself.** One operation, the blob response, clamped to
   zero outside the mask; the existing watershed floods it with its own
   `LocalMaxima` markers. One stage and no seed layer, but the object boundaries
   then follow the response's ridges, not the mask's distance transform, so the
   outlines of every nucleus change, touching or not, and the mask has to be
   multiplied back in with `pixel.math` to keep the background out.
2. **Seeds as a layer (chosen).** The response and a local-maxima operation emit
   a point object per seed into a layer; the nuclei stage reads the layer as an
   `ObjectAnchor` raster and the watershed takes `AuxiliaryRaster` markers over
   the distance transform. Boundaries are unchanged; two stages and a persisted
   seed layer, one point object per nucleus. It is the roadmap item as written
   and what spot counting (3.2) needs.
   *Amended 2026-12-29:* the watershed floods the masked intensity, not the
   distance transform, so the cuts between touching nuclei do change, and the mask
   is a stage of its own, which makes three stages and two persisted layers
   besides the nuclei (§4.3).
3. **A watershed marker mode that reads maxima of a bound response raster.** It
   would spare the seed layer but puts a second detector inside the watershed,
   whose halo would then depend on a raster it does not flood, and the seeds
   would exist nowhere a caller could inspect or reuse.

The user chose 2 on 2026-12-29. The response operation serves 1 as well, for a
caller who wants it.

## 4. The operations

### 4.1 `pixel.blob_response` — `algorithm/pixel/filter.hpp`

```cpp
enum class BlobPolarity : int32_t { Bright, Dark };

/// pixel.blob_response — Joint; reads plane 0; two Float32 planes out; halo
/// ceil(3 * sigmaMaxPx); every numeric input type.
OperationPtr makeBlobResponse(double sigmaMinPx, double sigmaMaxPx, int32_t scales,
                              BlobPolarity polarity);
```

| Key | Type | Default | Range |
|---|---|---|---|
| `sigmaMinPx` | double | 2.0 | finite, at least 0.5; with `scales` 1 the only scale |
| `sigmaMaxPx` | double | 2.0 | finite, at least `sigmaMinPx`; equal to it when `scales` is 1 |
| `scales` | int | 1 | 1 to 16: the number of sigmas, spaced geometrically from `sigmaMinPx` to `sigmaMaxPx` inclusive |
| `polarity` | string | `"Bright"` | `"Bright"`: bright blobs give a positive response; `"Dark"`: dark blobs do |

**What it computes.** For each scale σ, the scale-normalised Laplacian of
Gaussian `σ² ∇²(G_σ ⊛ I)` of plane 0, as the sum of two separable passes,
`g''_σ(x) g_σ(y)` and `g_σ(x) g''_σ(y)`, each kernel `2 ceil(3σ) + 1` samples.
The Gaussian is the sampled `exp(-d² / 2σ²)` normalised to sum 1, as
`pixel.gaussian_blur` builds it. The second-derivative kernel is the sampled
analytic `g''_σ` on the same support with its sum subtracted from the centre
tap, so it sums to zero on paper, and the derivative pass computes
`Σ k_i (I_i − I_centre)`: for a row of equal values every term is 0, so a
constant plane gives exactly 0 in floating point, and the Gaussian pass of a
constant is the same value in every row, so the other order is exactly 0 too.
A linear ramp gives 0 up to rounding, by the kernel's symmetry. This is not
`detail::SeparableFilter` as it stands, which has no centre subtraction: the
operation gets its own two-pass filter, or `SeparableFilter` gains the option
(the builder's choice); the halo stays `ceil(3σ)`. With `"Bright"`
the sign is flipped, so a bright blob's centre is a positive maximum. Plane 0 of
the output is the maximum over the scales; plane 1 is the σ that attained it,
the smallest on a tie. With one scale, plane 1 is that σ everywhere. The
normalisation makes the responses of one blob comparable across scales: a disc
of radius R responds most at σ = R / √2, which is how the example sizes the
scales (§5).

**Types.** As the other filters: `detail::floatFilterTypes()`, which excludes
the 64-bit integers, and `detail::floatFilterOutputType`, so `Float32` out for
every input but `Float64`, which stays `Float64`; the arithmetic is in
`double`. Planes beyond 0 are ignored, as the segmenters ignore them. Both
output planes carry plane 0's source channel, so a measurement under plane 1
reads the same scene channel as one under plane 0.

**Halo and working set.** Halo `Halo::uniform(ceil(3 * sigmaMaxPx))`. Per halo'd
pixel: the running maximum and its scale (8 + 4) and `detail::SeparableFilter`'s
own per-pixel figure for the largest kernel, once, since the scales run in
sequence and the two passes of a scale reuse one buffer. `workingSetBytesPerTile`
as the filters declare it; the meter test (`test_working_set_filter.cpp`
pattern) measures and the declaration must bound it.

**Refusals**, `InvalidArgumentError` naming the operation and the key: a sigma
out of range, `sigmaMaxPx` below `sigmaMinPx`, `scales` out of range, `scales`
1 with the two sigmas unequal, a kernel over 1025 samples (σ above 512 / 3),
an unknown polarity spelling, an unsupported input type. Consistent with
`pixel.gaussian_blur`'s rules.

### 4.2 `segment.local_maxima` — `algorithm/segment/segment.hpp`

```cpp
struct LocalMaximaParameters {
    LocalMaximaParameters& minimumDistancePx(int32_t);          // default 5
    LocalMaximaParameters& minimumValue(double);                // default 0.0
    LocalMaximaParameters& measurements(const MeasurementSelection&);  // default geometryOnly()
    LocalMaximaParameters& targetLayer(const char*);                    // as every segmenter
};
/// segment.local_maxima — Joint; plane 0 is the response, up to three more are
/// measured; halo minimumDistancePx; every numeric type; one Int32 plane out;
/// writes objects.
OperationPtr makeLocalMaxima(const LocalMaximaParameters&);
```

| Key | Type | Default | Range |
|---|---|---|---|
| `minimumDistancePx` | int | 5 | 1 to 4096: two maxima closer than this (Chebyshev) are one |
| `minimumValue` | double | 0.0 | finite: a candidate must be above it |
| `measurements` | string | `"Area,Perimeter,Centroid,BoundingBox,Shape"` (geometryOnly) | a `MeasurementSelection` spelling, as the other segmenters; geometry by default because a one-pixel object's scene-intensity summary is one sample, and the response and scale come through `PlaneMean` |
| `targetLayer` | string | `""` | as every segmenter |

**The rule is the watershed's.** A pixel is a maximum when its value is above
`minimumValue` and it comes before every other pixel within `minimumDistancePx`
(Chebyshev): greater, or equal and above it, or equal on the same row and to its
left. A plateau therefore gives its topmost, then leftmost, pixel. The
detector reads no restriction mask, as the watershed's does not: an excluded
pixel suppresses like any other, and the framework's anchor filter drops a
maximum outside the restriction, so a restricted run's seeds are exactly the
unrestricted run's seeds that fall inside it. Values are compared as doubles,
exactly for every type but 64-bit integers beyond 2⁵³. NaN is never a
candidate and never suppresses. Zero is an ordinary value: a maximum of 0 with
`minimumValue` below 0 is a seed. `Flood::detectMaxima` skips zeros and admits
equality with the floor, so it is not shared; the new detector is its own
(the sliding-window maxima may share code).

**What it emits.** One `Int32` output plane, a distinct label at each maximum
and 0 elsewhere, as the other segmenters write their region labels (so a
`segment.refine_objects` chain may end in it). One object per maximum: the
one-pixel square polygon of that level pixel, in level-0 coordinates as every
segmenter emits, so its anchor is that pixel. Rasterised as `ObjectAnchor` at the
same analysis level, at an integer level scale the raster marks exactly that
pixel; at any other it can also mark adjacent pixels, all with the seed's value,
and which ones can depend on the tile size (§9). The geometric
measurements apply as to any object (area one level pixel, centroid the pixel
centre); `PlaneMean`, opt-in, records the value of each measured plane at the
pixel, so on the response raster of §4.1 a seed carries `plane.0.mean` the
response and `plane.1.mean` the scale, a size estimate for the nucleus. The
finisher is the shared one. Emission is whole-object, never through
`detail::emitRegions`, which hands any region touching the tile edge to the
seam merger: a one-pixel object is emitted complete by the tile that owns the
pixel (`emitWholeRegions` or a direct emission; the builder's choice).

**Why it is exact at any tile size.** Each tile pixel's window lies inside the
halo'd context, so the decision for a tile's own pixels is the same whatever the
tile; a one-pixel object never crosses a seam, so the seam merger sees nothing
from this operation. The watershed's detector already relies on the same
argument (SDS 06, "Markers").

**Working set.** Per halo'd pixel the sliding-window maxima of the detector, as
the watershed's `LocalMaxima` markers cost (its analysis: 4 per pixel and a
window as long as the side), plus the label raster if that emission is chosen;
per tile one object being emitted. Declared and metered as the segmenters are.

### 4.3 Consuming the seeds

No framework change. Three stages, each of existing operations:

- `mask`, writes layer `mask`: the nuclear plane → the threshold, fill holes
  and opening as today → `segment.connected_components`. The stained areas as
  objects.
- `seeds`, writes layer `seeds`: the nuclear plane → `pixel.blob_response` →
  `segment.local_maxima`.
- `nuclei`: declares `readsLayerAsRaster("mask", maskLayer,
  LayerRasterContent::Membership)` and `readsLayerAsRaster("seeds",
  seedsLayer, LayerRasterContent::ObjectAnchor)`; its chain is the nuclear
  plane → `pixel.math` with `operation = "Multiply"`, `operand = "Auxiliary"`,
  `auxiliaryName = "mask"`, `outputType = "Float32"` → `segment.watershed` with
  `markers = "AuxiliaryRaster"`, `auxiliaryName = "seeds"`.

The flooded surface is the masked intensity: 0 outside the mask, which the
watershed treats as background (its foreground is every pixel that is neither 0
nor NaN), and the nuclear plane's value inside. The flood takes the highest
pixel first, so each seed's basin grows down its own intensity hill and the cut
between two seeds falls in the intensity valley between them, the dip §1's
premise assumes. The distance transform cannot serve: a compact convex clump has
one distance peak, and the basin that reaches it first floods the whole clump down
to the other seed's level (two markers in one catchment basin cannot share it;
measured on the verification fixture as 604 pixels against 9, at every tile
size, with no distance cap changing it).

The object union is the mask's pixels that are neither 0 nor NaN in the nuclear
plane and that a seed reaches through side neighbours within
`maximumMarkerSpacingPx` (Chebyshev). So the outer outline is the mask's, except
where:

- a mask pixel is exactly 0 or NaN in the plane, and so background to the
  watershed; with a positive `Above` threshold only a pixel that hole filling
  added can be one;
- a patch is attached to the rest only diagonally: the flood is 4-connected and
  `segment.connected_components` 8-connected by default, so the patch needs a
  seed of its own;
- a pixel lies farther than the spacing from every seed that could claim it: under
  `"Drop"` it is left out, in a seeded object too, and under `"Fail"` it stops the
  run.

Between touching nuclei the cuts move from the distance ridge to the intensity
valley. A caller wanting a smoother surface puts
`pixel.gaussian_blur` before the multiply; `pixel.distance_weight` after it adds
the depth term back and splits the fixture the same way.

By the watershed's rule a foreground pixel whose seed-raster value is not
-1 is a marker and one basin is one seed; a seed outside the foreground is
ignored. A foreground object no seed reaches is governed by
`unreachedForeground`: `"Fail"` stops the run naming the pixel, `"Drop"` leaves
the object out. With external seeds a missed nucleus is possible where it was
not before (every object had a distance maximum), so the example uses `"Drop"`
and reports the count of dropped pixels the watershed logs, as the run
diagnostics carry it; the design does not add a fallback that keeps an unseeded
object whole, since such a keep is what the unreached-foreground design of
2026-11-28 rejected as tile-dependent.

## 5. The example, as a caller declares it (bindings plan)

`nucleus_segmentation.py` gains `--seeds {distance,blob}`, default `distance`.
With `blob`:

- Stage `mask`, writes layer `mask`: the chain's existing head (the hematoxylin
  or nuclear-channel plane, threshold, fill holes, opening, large-object
  removal) → `segment.connected_components`.
- Stage `seeds`, writes layer `seeds`: the same nuclear plane →
  `pixel.blob_response` → `segment.local_maxima` with `measurements` adding
  `PlaneMean`.
- Stage `nuclei`: the nuclear plane → `pixel.math` (`Multiply` by the auxiliary
  `mask`, `Float32`) → `segment.watershed` with `markers="AuxiliaryRaster"`,
  `auxiliaryName="seeds"`, `unreachedForeground="Drop"`; the stage binds
  `reads_layer_as_raster("mask", "mask", LayerRasterContent.MEMBERSHIP)` and
  `reads_layer_as_raster("seeds", "seeds", LayerRasterContent.OBJECT_ANCHOR)`.
  With `distance` the chain stays the single stage it is today.

Sizes, from the existing options, with `d` the typical nucleus diameter in
level pixels (`--nucleus-diameter-um` / pixel size) and `D` the largest
(`--max-nucleus-size-um`):

| Parameter | Value | Rule |
|---|---|---|
| `sigmaMinPx` | `0.35 * 0.6 d` | a disc of radius R peaks at σ = R / √2 = 0.354 × diameter; the smallest nucleus is taken as 0.6 d |
| `sigmaMaxPx` | `0.35 * D` | the largest nucleus |
| `scales` | 3, or 1 when the two sigmas round equal | one step of about √(D / 0.6 d) per scale |
| `minimumDistancePx` | `max(1, int(0.6 * d / 2))` | today's `marker_distance`: two seeds closer than this are one nucleus |
| `minimumValue` | `--seed-floor`, default 0 | every positive maximum; a positive floor in the plane's units (optical density, or counts) suppresses weak texture maxima; exposed because the right value depends on the stain |

The printed per-stage lines name the seed count and the dropped-pixel count.
The brightfield IHC example keeps the distance seeding; the README's catalog
gains both operations.

## 6. Framework

Nothing new. The catalog grows from thirty-four to thirty-six operations (SDS 06
§6.10 is amended as it was for phase 0). `OperationCatalog` descriptors, the
declarations oracle and the round-trip conformance test cover both operations by
registration alone.

## 7. Verification

Library tests, `tests/algorithm/`:

- `test_blob_response.cpp`: factories equal name paths and record complete bags;
  refusals for every rule of §4.1; a constant plane gives exactly 0 at every
  interior pixel (pixels beyond the level read as 0, so the slide's edge
  responds, as it does for every filter, and is not asserted); a Gaussian
  blob of width s on a flat background has its maximum response at the scale
  nearest s (and the sign follows the polarity); a disc of radius R over scales
  bracketing R / √2 attains its maximum at the scale nearest R / √2, with plane 1
  reporting it; tiled equals single tile at three tile sizes to the last bit
  (the `Derivatives.TiledEqualsSingleTile` pattern); the working-set meter is
  within the declaration.
- `test_local_maxima.cpp`: the plateau rule (topmost, then leftmost); a maximum
  at or below `minimumValue` is not emitted; a pixel at or below the floor still
  suppresses a lower neighbour; NaN never wins or suppresses; a restricted run
  emits exactly the unrestricted seeds inside the restriction; objects are one
  pixel with the pixel's anchor and, with `PlaneMean`, the planes' values at it;
  tiling invariant at three tile sizes, including a maximum on a tile edge
  decided by the tile that owns the pixel; the working-set meter.
- `test_nuclei_chain.cpp`: one round stained area holding two intensity
  centres (two domes, say Gaussian profiles of width 4 px centred 10 px apart,
  over a threshold low enough that the mask is a single convex blob), whose
  distance transform has one maximum, so the distance seeding yields one
  object; the blob seeding, over the masked intensity (§4.3) with the seed layer bound as
  `ObjectAnchor` and `AuxiliaryRaster` markers, yields two of comparable size
  meeting at the valley, at three tile sizes with identical outlines; and a stained area whose response stays below a positive
  `minimumValue` gets no seed and is dropped under `"Drop"`, with the dropped
  pixel count reported through `countDroppedPixels`.

**As built (2026-12-29).**

- The chain fixture is two domes of amplitude 200 and width 3 px on a plateau of
  60, 12 px apart in a disc of radius 14, and a plain disc of radius 10 at 60.
  With amplitude 100 on 100 the seeds moved to (42, 60) and (58, 60) at scale 4,
  because the plateau's own response pulls them outward; as built they lie on
  the domes, (44, 60) and (56, 60), with response 94.74 at scale 2.83. The plain
  disc's response stays below the floor of 40.
- **The flooded surface (§4.3, G4), decided 2026-12-29: the masked intensity,
  the user's choice among the intensity valley inside the mask, the bisector
  inside the mask, and the valley with the response's own outline.** Over the
  distance transform the two
  seeds do give two objects, but of 604 and 9 pixels. The disc has one distance
  peak and the flood takes the highest pixel first, so the basin that reaches the
  peak first floods the whole disc down to the other seed's level. No clamp of
  the distance changes this. Flooding a plane that keeps the dip between the
  nuclei, `pixel.distance_weight` of the masked intensity or the masked intensity
  itself, gives 321 and 292 pixels meeting at the middle column, identical at
  tiles 128, 60 and 37.
- Measured through the chain of §4.3 as `test_nuclei_chain.cpp` runs it, the mask
  taken from the `mask` stage's own objects: 321 and 292 of the clump's 613
  pixels, the left object ending at column 50, and the plain disc's 317 pixels
  dropped and counted, all identical at tiles 128, 60 and 37.
- The output planes' source channels are the framework's: plane 1 of
  `pixel.blob_response` carries input plane 1's channel when there is one, not
  always plane 0's (§4.1).
- Pixels beyond the level neither seed nor suppress (§4.2 was silent).
- A `segment.refine_objects` chain may not end in `segment.local_maxima`, contrary
  to §4.2: `block_chain.cpp` admits only `segment.connected_components` and
  `segment.watershed` there. The `Int32` label plane stays, for consistency.

Bindings (second plan): `--seeds blob` on the synthetic test slide yields the
same count as `distance` on separated nuclei and more on the touching fixture;
the README catalog rows; the example's printed lines.

## 8. Documentation and traceability

- `docs/requirements.md`: **Changes in 0.31**, **UR-PIX-13** (blob response: a
  scale-normalised Laplacian of Gaussian over scales, the maximum and its scale)
  and **UR-SEG-15** (local maxima as one-pixel objects under a suppression
  radius and a floor, exact at any tile size), each Must with its acceptance
  text naming the tests above.
- SDS 06: §6.2 table rows for both; §6.4 a "Blob response" section after
  "Distance weight"; §6.7 "The seven operations" becomes eight with
  `segment.local_maxima` and its own section before "Watershed, and why it is
  tileable after all"; §6.10 the count and the sentence that grows it.
- SDS 08: both operations in the catalog diagram; `docs/traceability.md` rows
  for the two test files and the nuclei chain tests.
- `docs/algorithms/nucleus-seeding.md`: the algorithm note in the style of
  `cell-expansion.md`: the response, the σ = R / √2 rule, the detector's rule,
  and how the seeds reach the watershed.
- `docs/roadmap-mcp.md`: 1.2 marked done the way 1.1 and 1.6–1.8 are.

## 9. Follow-ups, named

- Roadmap 1.3: H-maxima marker control, which may reuse the detector.
- Roadmap 3.2: spots per nucleus, `segment.local_maxima` over a small-scale
  response restricted to each nucleus; needs the object stage to count seeds
  per parent (an aggregate by parent exists).
- A `method = "DoG"` parameter if a caller wants it.
- The example's `--seed-floor` default, once the user has judged seeds on their
  slides; a floor derived from the threshold's own value is the candidate.
- The exact level grid for `ObjectAnchor` rasters of one-pixel objects, in place
  of the one derived from each view's rounded rect, so that a seed marks exactly
  its own pixel at a non-integer level scale too (§4.2).
- A workspace test beside `tests/workspace/test_expand_cells_stage.cpp` that runs
  the three stages of §4.3 through stored layers at an integer scale above 1. The
  chain tests of §7 paint exact rasters, so they do not cover the rasteriser.

## 10. Calls made after the builder check

1. The feature's premise is an intensity dip between touching nuclei (§1); the
   acceptance fixture is one convex mask with two intensity centres (§7).
2. The derivative kernel is the sampled analytic second derivative with its sum
   moved into the centre tap, applied as `Σ k_i (I_i − I_centre)`, so a constant
   plane is exactly 0 (§4.1); halo unchanged.
3. Types follow the other filters: no 64-bit integers; `Float64` out only for
   `Float64` in (§4.1).
4. The detector reads no mask; the anchor filter applies the restriction (§4.2).
5. `segment.local_maxima` writes one `Int32` label plane and has `targetLayer`
   (§4.2).
6. Its default `measurements` is `geometryOnly()`; the response and scale come
   through `PlaneMean` as `plane.0.mean` and `plane.1.mean`; both output planes
   of the response carry plane 0's source channel (§4.1, §4.2).
7. Emission is whole-object, so the seam merger never sees a seed (§4.2).
8. The `"Drop"` test uses a positive floor (§7).

## 11. Left to the builder

- Whether `segment.local_maxima` emits through `emitWholeRegions` over its label
  plane or directly; the shared finisher applies either way.
- The exact per-pixel and per-tile working-set constants, measured by the meter
  and bounded by the declaration, as every operation documents in its header
  comment.
- Whether the centre-subtracting derivative pass is an option of
  `detail::SeparableFilter` or the operation's own filter; `cv::getDerivKernels`
  is not used.
- Test fixture values (disc radii, scales), chosen so that the maximum scale is
  unambiguous.
