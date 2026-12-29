# Nucleus seeding (`pixel.blob_response`, `segment.local_maxima`)

This document describes how slideio-processor finds one seed per nucleus from
the intensity of the nuclear stain, how the seeds reach the watershed, and why
the result does not depend on how the slide is tiled.

| | |
|---|---|
| Operation names | `pixel.blob_response`, `segment.local_maxima` |
| Implementations | [src/algorithm/pixel/blob_response.cpp](../../src/algorithm/pixel/blob_response.cpp), [src/algorithm/segment/local_maxima.cpp](../../src/algorithm/segment/local_maxima.cpp) |
| Shared parts | [src/algorithm/detail/separable.hpp](../../src/algorithm/detail/separable.hpp), [src/algorithm/detail/sliding_first.hpp](../../src/algorithm/detail/sliding_first.hpp) |
| Public API | `BlobPolarity`, `makeBlobResponse()` in [include/slideio/processor/algorithm/pixel/filter.hpp](../../include/slideio/processor/algorithm/pixel/filter.hpp); `LocalMaximaParameters`, `makeLocalMaxima()` in [include/slideio/processor/algorithm/segment/segment.hpp](../../include/slideio/processor/algorithm/segment/segment.hpp) |
| Requirements | UR-PIX-13, UR-SEG-15 |

## 1. Purpose

A watershed over a distance transform finds its markers in the shape of the
nucleus mask. A compact clump of touching nuclei can have a single distance
maximum, and then it gets a single marker. Blob seeding looks at the intensity
instead: each nucleus that is densest near its centre gives one peak of the blob
response, however the mask joins it to its neighbours.

The premise is a dip in intensity between touching nuclei. On a plane without
one, a blob response has no more maxima than the distance transform.

## 2. The response

For a scale σ the response is the scale-normalised Laplacian of Gaussian of
plane 0, σ² · ∇²(Gσ ⊛ I), negated for `"Bright"` so that a bright blob has a
positive maximum. Output plane 0 is the largest response over the scales, and
plane 1 the σ that gave it, the smallest on a tie. The `scales` scales run
geometrically from `sigmaMinPx` to `sigmaMaxPx`.

**σ = R / √2.** The factor σ² makes responses comparable across scales. At the
centre of a disc of radius *R* the response is largest at σ = *R* / √2, which is
0.354 of the diameter; for a Gaussian blob it is largest at the blob's own width.
Plane 1 is therefore a size estimate, and the rule turns an expected nucleus
diameter into scales (§6).

The second-derivative kernel sums to zero through its centre weight, and the pass
sums differences to the centre sample, so a constant plane gives exactly 0.
Pixels beyond the level read as zero, so the slide's edge responds.

## 3. The detector

A pixel of plane 0 is a maximum when its value is above `minimumValue` and it
comes before every other pixel within `minimumDistancePx` (Chebyshev): greater,
or equal and above it, or equal on the same row and to its left. A plateau gives
its topmost, then leftmost, pixel. A pixel that is not a maximum still suppresses
its lower neighbours. NaN and pixels beyond the level take no part.

Each maximum is stored as a one-pixel object. With `PlaneMean` selected it
carries `plane.0.mean`, the response, and `plane.1.mean`, the scale.

## 4. How the seeds reach the watershed

Three stages, each of existing operations:

| Stage | Reads | Chain | Writes |
|---|---|---|---|
| `mask` | the nuclear plane | threshold, hole filling and opening, then `segment.connected_components` | the stained areas |
| `seeds` | the nuclear plane | `pixel.blob_response`, then `segment.local_maxima` | one pixel per seed |
| `nuclei` | the nuclear plane; `mask` as a `Membership` raster; `seeds` as an `ObjectAnchor` raster | `pixel.math`, then `segment.watershed` | the nuclei |

In the `nuclei` stage `pixel.math` multiplies the plane by the mask (`operation`
`"Multiply"`, `operand` `"Auxiliary"`, `auxiliaryName` `"mask"`, `outputType`
`"Float32"`). The result is the masked intensity: 0 outside the mask, which the
watershed takes as background, and the plane's own value inside. The watershed
then takes `markers` `"AuxiliaryRaster"` and `auxiliaryName` `"seeds"`. The raster
holds a seed's anchor where it marks the seed and -1 elsewhere. One seed is one
basin, and a seed outside the mask is ignored.

**Which pixels a seed marks.** A seed is one pixel of its stage's level. Read at
the same level, at an integer level scale the raster marks exactly that pixel; at any other it can also mark
adjacent pixels, all with the seed's value, and which ones can depend on the tile
size. The cause is described in SDS `01-core.md`, "The view overload works on a
rounded grid".

The flood takes the highest pixel first, so each basin grows down its own
intensity hill, and two of them meet in the valley between the nuclei. In the test
fixture, a disc of 613 pixels holding two intensity centres, that gives objects of
321 and 292 pixels.

**Why not the distance transform.** A compact convex clump has one distance peak,
and two markers cannot share its single hill: the basin that reaches the peak first floods
the whole clump down to the other seed's level. On the same fixture that gives 604
pixels against 9, at every distance clamp tried.

**What changes against distance seeding.** The cuts between touching nuclei move
to the intensity valley. On a noisy plane a `pixel.gaussian_blur` before the
multiplication smooths them.

**Which pixels the nuclei cover.** Together they are the mask's pixels that are
neither 0 nor NaN in the plane and that a seed reaches through side neighbours
within `maximumMarkerSpacingPx` (Chebyshev). The outer outline is therefore the
mask's, except where:

- a mask pixel is exactly 0, such as one in a filled hole, or NaN: the watershed
  takes it as background;
- a patch touches the rest only diagonally: the flood is 4-connected, while
  `segment.connected_components` is 8-connected by default, so the patch needs a
  seed of its own;
- a pixel is farther than the spacing from every seed that could claim it, even in
  an object that has a seed.

Foreground no seed reaches is governed by `unreachedForeground`: `"Fail"` stops the
run and names a pixel, `"Drop"` leaves those pixels out and counts them.

## 5. Exactness under tiling

- **Response.** The halo is ⌈3 · `sigmaMaxPx`⌉, the reach of the largest kernel.
  Every value is computed from the pixel's own window in one fixed order, so tiled
  output is bitwise equal to one tile.
- **Maxima.** The halo is `minimumDistancePx`, so each pixel is decided from its
  whole window, and ties are broken by level coordinates.
- **Objects.** A one-pixel object lies in exactly one tile. It is emitted whole and
  never passes through the seam merger.

## 6. Choosing parameters

With *d* the typical and *D* the largest nucleus diameter, in analysis-level pixels:

| Parameter | Value | Reason |
|---|---|---|
| `sigmaMinPx` | 0.35 · 0.6 *d* | σ = *R* / √2 for the smallest nucleus, taken as 0.6 *d* |
| `sigmaMaxPx` | 0.35 · *D* | the same for the largest |
| `scales` | 3, or 1 when the two sigmas round equal | about √(*D* / 0.6 *d*) per step |
| `minimumDistancePx` | max(1, ⌊0.6 *d* / 2⌋) | two seeds closer than this are one nucleus |
| `maximumMarkerSpacingPx` | at least *D* | the largest nucleus width or height; with `"Drop"`, pixels farther than it from every seed are removed |
| `minimumValue` | 0, or a positive floor in the plane's units | a floor suppresses weak texture maxima; the right value depends on the stain |

A scale much larger than the nuclei moves the seeds of touching ones apart, toward
the outer edge of the clump, because it answers to the clump as well.

## 7. Validation summary

| Check | Test |
|---|---|
| A Gaussian blob peaks at its own width, a disc nearest *R* / √2 | `BlobResponse.GaussianBlobPeaksAtItsOwnScale`, `BlobResponse.DiscPeaksNearRadiusOverRootTwo` |
| Response equal to the direct sum, and bitwise tile-invariant | `BlobResponse.MatchesTheDirectTwoDimensionalSum`, `BlobResponse.TiledEqualsSingleTile` |
| Maxima equal to a brute force, and identical at three tile sizes | `LocalMaxima.TilingInvariantAtThreeSizes` |
| Two intensity centres in one convex mask separated, identically at three tile sizes | `NucleiChain.BlobSeedsSeparateWhatDistanceSeedingMerges` |
| The cut in the intensity valley, not halfway between the seeds | `NucleiChain.SeededCutFollowsTheIntensityValley` |
| An object without a seed dropped and counted, or failing the run | `NucleiChain.UnseededAreaDroppedAndCounted` |

## References

- Lindeberg, T., "Feature detection with automatic scale selection",
  *International Journal of Computer Vision* 30:79–116 (1998).
- SDS `06-algorithm.md` §6.4 and §6.7.
- Design: `docs/superpowers/specs/2026-12-29-blob-seeding-design.md`.
