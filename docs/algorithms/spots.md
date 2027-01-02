# Spots under the objects of another layer (`measure.spots`)

This document describes how slideio-processor counts the small bright or dark dots of each
plane under each object of an existing layer: which pixel is a spot, which object it belongs
to, and which figures are recorded.

| | |
|---|---|
| Operation name | `measure.spots` |
| Implementation | [src/algorithm/measure/measure_spots.cpp](../../src/algorithm/measure/measure_spots.cpp) |
| Shared parts | [src/algorithm/detail/blob_scales.hpp](../../src/algorithm/detail/blob_scales.hpp) (the response, shared with `pixel.blob_response`), [src/algorithm/detail/strict_maxima.hpp](../../src/algorithm/detail/strict_maxima.hpp) (the detector, shared with `segment.local_maxima`), [src/algorithm/measure/detail/owned_objects.hpp](../../src/algorithm/measure/detail/owned_objects.hpp) (the walk over the objects) |
| Public API | `makeMeasureSpots`, `MeasureSpotsParameters` in [measure_spots.hpp](../../include/slideio/processor/algorithm/measure/measure_spots.hpp) |
| Requirements | UR-SEG-21, UR-SEG-14 |

## 1. Purpose

FISH and RNAscope are read by counting dots: gene copies against a centromere probe,
transcripts per cell, and the ratios between them.

`measure.spots` counts the dots in the planes of its own chain under the objects of another
layer, nuclei for example. It does not matter who wrote that layer: a segmenter or an import.
The objects are not changed. The figures are attached to them as measurements, as
`measure.intensity` attaches intensity. The dots themselves are not stored. To see them, run
`pixel.blob_response` and `segment.local_maxima` on the same plane with the same parameters
([nucleus-seeding.md](nucleus-seeding.md)): they make one-pixel objects of the same pixels.

## 2. The stage

The stage declares the measured layer twice: as the raster the operation reads, and as the
layer it annotates.

```cpp
StageDefinition measure("fish");
measure.readsLayerAsRaster("objects", nuclei, LayerRasterContent::ObjectAnchor)
       .annotatesLayer(nuclei)
       .pipeline(PipelineSpec()
           .then(makeMeasureSpots(
               MeasureSpotsParameters().objects("objects")
                                       .sigmaMinPx(1.5).sigmaMaxPx(1.5)
                                       .minimumDistancePx(3)
                                       .minimumValue(10.0)
                                       .ratios("0/1")
                                       .prefix("fish"))));
```

| Key | Type | Default | Meaning |
|---|---|---|---|
| `objects` | string | required | the binding of the measured layer's anchor raster |
| `sigmaMinPx` | double | 2.0 | the smallest scale of the response; at least 0.5 |
| `sigmaMaxPx` | double | 2.0 | the largest scale; at least `sigmaMinPx`, equal to it when `scales` is 1, its kernel at most 1025 samples |
| `scales` | int | 1 | the number of scales, spaced geometrically; 1 to 16 |
| `polarity` | string | `"Bright"` | `"Bright"` or `"Dark"`: dots brighter or darker than their surroundings |
| `minimumDistancePx` | int | 5 | the distance within which only the pixel of the highest response is a spot; 1 to 4096 |
| `minimumValue` | double | 0.0 | the response a spot must be above |
| `ratios` | string | `""`: none | the count ratios to record (§5) |
| `maximumObjectSizePx` | int | 256 | the largest object extent; 1 to 4096 |
| `prefix` | string | `""`: none | put before every name, with a dot between unless it ends in one |

Lengths are in pixels of the run's analysis level. The chain may have any number of planes, all
of one type. Every type is accepted but `Int64` and `UInt64`. The planes pass through unchanged.

## 3. Which pixel is a spot

**The response** of each plane is plane 0 of `pixel.blob_response` with the same scales and
polarity, [nucleus-seeding.md](nucleus-seeding.md) §2. It is rounded to `Float32` unless the
plane is `Float64`, because that is how the chain stores it. Without the rounding, two
responses that tie in the chain could differ here, and another pixel would be the spot.

**The detector** is that of `segment.local_maxima`, [nucleus-seeding.md](nucleus-seeding.md)
§3. A pixel is a spot when its response is above `minimumValue` and it comes before every other
pixel within `minimumDistancePx` along each axis: a higher response first, then the smaller row,
then the smaller column. A pixel outside every object still suppresses its lower neighbours.
Pixels beyond the level take no part.

So the spots are exactly the objects that `pixel.blob_response` followed by
`segment.local_maxima` would make of that plane. What is known about choosing parameters for
the one holds for the other.

**Samples that are not finite.**

- A NaN sample is no spot, and neither is any pixel whose kernel reaches it.
- An infinite sample is no spot itself, because its own response is NaN. Pixels near it can have
  an infinite response and become spots. The chain does the same.

## 4. Which object a spot belongs to

A spot belongs to the object whose anchor the raster holds at the spot's pixel. Of overlapping
objects, the one with the smallest id holds the common pixels. Where the raster holds no anchor,
which is the value −1, the spot is nobody's. So a spot is counted once and for one object, and a
dot across an outline goes wholly to the side its spot pixel is on.

**Which tile measures an object.** The one whose core holds the anchor, as for
`measure.intensity`. It looks for the object's spots in the **inner rectangle**: the tile grown
by `maximumObjectSizePx` + 1 on every side. The halo is wider, because a spot at the inner
rectangle's side is decided from its whole window, and that window's responses from their kernels:

    halo = maximumObjectSizePx + 1 + minimumDistancePx + ⌈3 · sigmaMaxPx⌉

With the default parameters that is 256 + 1 + 5 + 6 = 268 pixels.

**Truncated objects.** An object with a pixel on a side of the inner rectangle that lies inside
the level may continue beyond it. It records nothing and is counted in the stage's
`truncatedObjects`. The inner rectangle decides, not the halo: an object that left the one and
not the other would lose the spots between them.

## 5. Figures

`<p>` is the index of the plane in the chain, from 0. It is not the scene's channel.

| Name | Value | Unit | Not recorded |
|---|---|---|---|
| `spots.<p>.count` | the number of spots | `Dimensionless` | never; 0 is recorded |
| `spots.<p>.peak.sum` | the sum of the plane's samples at the spots; 0 without a spot | `Intensity` | when not finite |
| `spots.<p>.peak.mean` | that sum over the count | `Intensity` | without a spot, or when not finite |
| `spots.ratio.<p>.<q>` | `spots.<p>.count` over `spots.<q>.count` | `Dimensionless` | when plane q has no spot |

The peak figures use the plane's own sample at the spot, not the response. With the prefix
`fish`, the count in the first plane is `fish.spots.0.count`. The prefix keeps the figures of
two chains over one layer apart.

**Ratios.** `ratios` lists pairs of plane indices, `"0/1,2/1"`, separated by commas and without
spaces. The two planes of a pair differ, and no pair is given twice. `"0/1"` and `"1/0"` are two
pairs. Leading zeros are accepted and the indices compared as numbers, so `"0/1,00/1"` is a
repeat and refused. When only plane q has spots, the ratio is 0. When plane q has none, there is
no ratio.

The number of planes is known only when the stage runs, so a plane the input does not have is
refused at the first tile, before anything is recorded:

```text
measure.spots: parameter 'ratios' names plane 3, but the input has 2 planes
```

## 6. Choosing parameters

With R the radius of a dot, in analysis-level pixels:

| Parameter | Value | Reason |
|---|---|---|
| `sigmaMinPx`, `sigmaMaxPx` | R / √2 | a disc of radius R responds most at that scale; a dot with a Gaussian profile at its own standard deviation |
| `scales` | 1 when all dots have one size; otherwise 2 or 3 between the smallest and the largest R / √2 | each scale costs one more filter pass |
| `minimumDistancePx` | below the smallest distance between two dots to be told apart | dots within it along both axes count once |
| `minimumValue` | from a negative control | see below |
| `maximumObjectSizePx` | at least the extent of the largest object | a larger object may record nothing, or lose spots (§7) |

**The floor** is in units of the response, not of the samples. At a matching scale a dot with a
Gaussian profile responds with about half its height above the background, and a flat disc with
about 0.74 of it. At a floor of 0 every small maximum of the noise counts. Measure a slide or a
region without probe, and raise the floor until its counts are near 0.

**The analysis level.** Measure at the level where a dot is still a few pixels wide. At a coarser
level dots disappear or merge, and the scales must be given again in that level's pixels.

## 7. Limits

- **Clustered dots count once.** Of dots within `minimumDistancePx` along both axes, only the one
  with the highest response counts. A shorter distance does not always help: two equal Gaussian
  dots of width s, filtered at the scale σ, have one common maximum when they are closer than
  about 1.6 · √(s² + σ²). At s = σ = 2 that is 4.5 pixels, so two such dots 3 pixels apart count as
  one at every distance. A smaller scale separates closer dots, down to 1.6 · s. There is no
  estimate of the number of dots from the area or the brightness of a cluster.
- **A dot on an outline goes by one pixel.** It belongs to the object that holds its spot pixel,
  even when most of the dot lies outside.
- **`maximumObjectSizePx` must cover the largest object of the layer.** A larger one that reaches
  the inner rectangle's side records nothing and is counted as truncated.
- **Not every larger object is recognised**, as with `measure.intensity`. Of an object in parts
  farther apart than the declared size, a part beyond the inner rectangle is neither counted nor
  does it make the object truncated. The same holds where the object's pixels at that side lie
  under an object with a smaller id. The object then records the spots of the pixels inside.
- **The level's edge responds.** Pixels beyond the level read as zero, so on a plane with a bright
  background the edge of the slide can itself give spots with `"Bright"`. The floor does not
  always remove them.
- **Infinite samples** can give spots on the pixels around them (§3).
- **The size of a tile with its halo is bounded.** The tile grown by the inner margin and the
  distance must have fewer than 2³¹ − 1 pixels. Otherwise the tile fails with
  `measure.spots: the tile has too many pixels to search`, the limit of `segment.local_maxima`.

**Cost.** O(n · (k + 1)) per plane, for n pixels of the tile with its halo and a kernel of k
samples: two separable passes per scale, then one sliding pass of the detector. It does not depend
on the number of objects or dots.

**Memory.** For one tile the operation declares, per pixel with the halo, 141 bytes plus the
filter's own ⌈8 · (b + 1) / b⌉ for a largest kernel of b samples, and 8 more for each plane named
in `ratios`. That is 150 with the default parameters. Most of it is the border of the declared
object size around each tile, so a size far above the real one is paid for in memory.

## 8. Exactness

Every figure of an object within `maximumObjectSizePx` is the same bit for bit at every tile size.
Each response is computed from the pixel's own window in one fixed order, each maximum is decided
from its whole window, and ties are broken by position. The samples are summed in an order that
follows from the level's coordinates and not from the tile. What a larger object records can depend
on the tile size (§7).

## 9. Tests

The tests are in `tests/algorithm/test_measure_spots.cpp` (suite `MeasureSpots`), and two more in
the files the table names.

| Statement | Tests |
|---|---|
| exact counts, sums and means of known dots | `MeasureSpots.CountsTheDotsInsideEachDisc` |
| the spots are those of the seeding chain, on `Float32`, `Float64` and `UInt8` | `MeasureSpots.AgreesWithTheSeedingChain` (300 random dots under 40 discs), `AgreesWithTheSeedingChainOnTies` (the rounding) |
| the same bit for bit at tiles of 32, 64 and 256, ratios included | `MeasureSpots.InvariantAtThreeTileSizes` |
| the object at the spot's pixel | `MeasureSpots.ADotOutsideEveryObjectIsNotCounted`, `ADotOnTheBoundaryBelongsToThePixelsOwner` |
| the floor, the distance, the polarity | `MeasureSpots.TheFloorDropsDimDots`, `TheDistanceMergesCloseDots`, `DarkPolarityFindsDarkDots` |
| ratios and their refusals | `MeasureSpots.TwoPlanesAndRatios`, `ARatioPlaneBeyondTheInputIsRefusedAtTheFirstTile`, `RefusesBadRatios` |
| truncation, the inner rectangle, a part beyond it | `MeasureSpots.ATruncatedObjectRecordsNothing`, `AnObjectLeavingTheInnerRectIsTruncated`, `APartBeyondTheInnerRectIsNotCounted` |
| the level's edge | `MeasureSpots.AnAnchorBeyondTheLevelEdgeIsJudgedAtTheEdge`, `ADotAtTheLevelEdge` |
| NaN and infinite samples | `MeasureSpots.NaNSamplesHostNoSpot`, `AnInfiniteSampleIsNoSpotItself` |
| a sum that is not finite is left out, and its mean | `MeasureSpots.AnOverflowingSumLeavesThePeakFiguresOut` |
| refusals, the catalog entry | `MeasureSpots.RefusesBadParameters`, `TheCatalogDescribesTheOperation` |
| the declared memory | `WorkingSetSegment.MeasureSpotsIsDeclared` in `tests/algorithm/test_working_set_segment.cpp` |
| counts stored on segmented nuclei | `SpotsStage.CountsAreStoredOnTheLayer` in `tests/workspace/test_measure_stage.cpp` |

## See also

- [nucleus-seeding.md](nucleus-seeding.md): the response and the detector, as two operations that
  store the maxima as objects.
- [texture.md](texture.md): `measure.texture`, texture under the objects of another layer.

## References

- Lindeberg, T., "Feature detection with automatic scale selection",
  *International Journal of Computer Vision* 30:79–116 (1998).
- SDS `06-algorithm.md` §6.8.
- Design: `docs/superpowers/specs/2027-01-02-spot-detection-design.md`.
