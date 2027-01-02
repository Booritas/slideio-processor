# Texture under the objects of another layer (`measure.texture`)

This document describes how slideio-processor measures the texture of each object of an
existing layer: which figures it records, how each is computed, and which pixels count.

| | |
|---|---|
| Operation name | `measure.texture` |
| Implementation | [src/algorithm/measure/measure_texture.cpp](../../src/algorithm/measure/measure_texture.cpp) (figures), [src/algorithm/measure/detail/owned_objects.hpp](../../src/algorithm/measure/detail/owned_objects.hpp) (the walk over the objects) |
| Public API | `makeMeasureTexture`, `MeasureTextureParameters` in [measure_texture.hpp](../../include/slideio/processor/algorithm/measure/measure_texture.hpp) |
| Requirements | UR-SEG-19, UR-SEG-14 |

## 1. Purpose

Two nuclei of the same mean intensity can look different: one smooth, one with coarse
clumps of chromatin. Texture figures put that difference into numbers, for a rule, for a
classifier or for an export.

`measure.texture` computes them in the planes of its own chain, a stain plane for example,
under the objects of another layer. It does not matter who wrote that layer: a segmenter or
an import. The objects are not changed. The figures are attached to them as measurements,
as `measure.intensity` attaches intensity.

There are four families of figures, selected with `features`:

| Feature | What it describes | Section |
|---|---|---|
| `Haralick` | how often two grey levels lie a given distance apart | 4 |
| `LocalBinaryPatterns` | the pattern of brighter and darker neighbours around a pixel | 5 |
| `Entropy` | how evenly the grey levels are used, wherever they lie | 6 |
| `LocalStdDev` | how much the samples vary within a small window | 7 |

## 2. The stage

The stage declares the measured layer twice: as the raster the operation reads, and as the
layer it annotates.

```cpp
StageDefinition measure("chromatin");
measure.readsLayerAsRaster("objects", nuclei, LayerRasterContent::ObjectAnchor)
       .annotatesLayer(nuclei)
       .pipeline(PipelineSpec()
           .operation("pixel.stain_deconvolution", stains)
           .then(makeMeasureTexture(
               MeasureTextureParameters().objects("objects").prefix("stain"))));
```

| Key | Type | Default | Meaning |
|---|---|---|---|
| `objects` | string | required | the binding of the measured layer's anchor raster |
| `features` | string | `"Haralick,LocalBinaryPatterns,Entropy,LocalStdDev"` | the families to record, separated by commas, without spaces or repeats |
| `levels` | int | 8 | the grey levels of `Haralick` and `Entropy`; 2 to 64 |
| `rangeMin`, `rangeMax` | double | absent: each object's own range | the samples the grey levels span; both or neither, `rangeMax` above `rangeMin` |
| `distancesPx` | string | `"1"` | the offset distances of `Haralick`: one to eight increasing integers from 1 to 64, separated by commas, without spaces |
| `windowPx` | int | 5 | the side of the window of `LocalStdDev`; odd, 3 to 31 |
| `maximumObjectSizePx` | int | 256 | the largest object extent; 1 to 4096 |
| `prefix` | string | `""`: none | put before every name, with a dot between unless it ends in one |

The distances, the window and the size are in pixels of the run's analysis level. The
typed parameters set the two ends of the range with one call, `range(minimum, maximum)`.

**Which pixels count.** An object's pixels are those the anchor raster gives it. Of
overlapping objects, the one with the smallest id holds the common pixels. A pair of pixels,
a neighbourhood or a window counts only when it lies wholly in the object. So the background
and the neighbouring objects never enter a figure, and the figures are the same at every
tile size. A NaN sample counts as a pixel outside the object, for every family.

## 3. Quantisation

`Haralick` and `Entropy` count grey levels, so the samples v are first put into L = `levels`
of them:

    level(v) = min(floor((v - lo) * L / (hi - lo)), L - 1)

**Per object, by default.** lo and hi are the smallest and the largest finite sample of the
object in the plane. An object and a copy of it with half the contrast get the same
figures. The figures describe the pattern and not how strongly the object is stained.

**A fixed range.** With `rangeMin` and `rangeMax`, lo and hi are those for every object and
every plane. A sample outside is clipped to the nearer end. The figures then also depend on
the contrast: a pale object uses few of the levels. Choose it when the strength of the
pattern matters, and when the samples have the same meaning on every slide.

When lo equals hi, as in a uniform object, every sample is in level 0. An infinite sample
does not widen the object's own range and falls into an end level.

`LocalBinaryPatterns` and `LocalStdDev` use the samples as they are.

## 4. Haralick

For a distance d, the co-occurrence matrix p(i, j) is the share of pixel pairs, d apart in
one direction, of which one pixel has level i and the other level j. Each pair is counted
in both orders, so the matrix is symmetric. Its sum is 1.

There are four directions: (d, 0), (d, d), (0, d) and (−d, d). A diagonal pair is d columns
and d rows apart. Each direction has a matrix of its own, and from each come the thirteen
statistics of Haralick, Shanmugam and Dinstein. With levels from 0 to L − 1:

- μ and σ² are the mean and the variance of the marginal p(i) = Σ<sub>j</sub> p(i, j), the
  same for both margins;
- s(k) is the share of pairs with i + j = k, and q(k) the share with |i − j| = k;
- HX is the entropy of the marginal, HXY1 = −Σ p(i, j) log₂(p(i) p(j)) and
  HXY2 = −Σ p(i) p(j) log₂(p(i) p(j)).

Every entropy is in bits, and 0 · log₂ 0 is 0.

| Name | Statistic |
|---|---|
| `angularSecondMoment` | Σ p(i, j)² |
| `contrast` | Σ (i − j)² p(i, j) |
| `correlation` | (Σ i j p(i, j) − μ²) / σ² |
| `variance` | Σ (i − μ)² p(i, j) |
| `inverseDifferenceMoment` | Σ p(i, j) / (1 + (i − j)²) |
| `sumAverage` | Σ k s(k) |
| `sumVariance` | Σ (k − `sumAverage`)² s(k) |
| `sumEntropy` | −Σ s(k) log₂ s(k) |
| `entropy` | −Σ p(i, j) log₂ p(i, j) |
| `differenceVariance` | Σ (k − m)² q(k), with m = Σ k q(k) |
| `differenceEntropy` | −Σ q(k) log₂ q(k) |
| `informationMeasure1` | (`entropy` − HXY1) / HX |
| `informationMeasure2` | √(1 − exp(−2 (HXY2 − `entropy`))) |

Two of them are read differently elsewhere. `sumVariance` is taken around the sum average,
not around the sum entropy that the 1973 paper prints. `differenceVariance` is the variance
of the difference k, not of the values q(k), which would depend on the number of levels.

**The mean over the directions.** The recorded figure is, for each statistic on its own,
the mean over the directions in which it is defined. Left out are:

- a direction without a pair: a column one pixel wide has vertical pairs only;
- `correlation` in a direction where σ² is 0, and `informationMeasure1` where HX is 0: all
  its pairs are then of one level.

The other statistics keep that direction. A statistic that is defined in no direction is
not recorded, and neither is a distance at which the object has no pair.

**Worked examples**, at distance 1 with 8 levels:

| Object | `contrast` | `correlation` | `angularSecondMoment` | `entropy` |
|---|---|---|---|---|
| uniform | 0 | not recorded | 1 | 0 |
| a checkerboard of two values, 16 × 15 | 24.5 | 0 | 0.5 | 1 |

In the checkerboard, every horizontal and vertical pair has the levels 0 and 7, which gives
a contrast of 49 and a correlation of −1. Every diagonal pair has one level twice, which
gives 0 and +1. The figures are the means of the four.

**Distances.** A distance near the size of the structure, a chromatin clump for example,
separates coarse from fine texture. Several distances record one set of thirteen figures
each. At distance 1 the figures mostly describe noise and sharpness when the structures are
many pixels wide.

## 5. Local binary patterns

For each pixel whose eight neighbours all lie in the object, each neighbour gives one bit:
1 when its sample is not below the pixel's, 0 when it is. The eight bits are read around the
circle.

- A pattern with at most two changes between 0 and 1 around the circle is **uniform**. Its
  bin is the number of its set bits, 0 to 8.
- Every other pattern is in bin 9.

This is the rotation-invariant uniform mapping, `riu2`, of Ojala, Pietikäinen and Mäenpää.
A pattern turned by 45 degrees is in the same bin. The neighbours are the eight pixels
around the centre, without interpolation.

| Bin | Typical place |
|---|---|
| 0 | a bright spot: every neighbour is darker |
| 3 to 5 | an edge |
| 8 | a flat area or a dark spot: no neighbour is darker |
| 9 | no simple structure, often noise |

Each of the ten figures is the share of its bin among the counted pixels, so they add up
to 1. An equal neighbour sets its bit, so a uniform object has bin 8 = 1. Next to a vertical
edge between 0 and 1, the bright pixels have three darker neighbours and are in bin 5; all
others are in bin 8.

The bits depend only on which sample is larger. A change of brightness or contrast leaves
them as they are, and the quantisation and its range do not matter.

## 6. Entropy

The Shannon entropy of the object's grey levels, −Σ h(k) log₂ h(k), where h(k) is the share
of the object's pixels in level k. It is 0 when all pixels share one level, and at most
log₂ L: 3 for 8 levels.

It does not see where the pixels lie. A checkerboard and an object with one dark and one
bright half both have 1 bit. The `entropy` under `haralick` is another figure, that of the
pairs.

## 7. Local standard deviation

For each pixel whose window of `windowPx` × `windowPx` pixels lies wholly in the object, the
population standard deviation of the window's samples. The figure is the mean over those
pixels. It is in the units of the plane, and it grows with the contrast.

The window slides over the object with running sums per column, so the work per pixel does
not grow with the window. The sums take each sample less the object's mean, which keeps the
rounding small when the samples are far larger than their deviation. The error stays in
proportion to the object's range of samples. The tests accept 10⁻⁷ of that range.

A counted window with an infinite sample has no finite deviation. The figure is then not
recorded for the object.

## 8. Names and units

`<p>` is the index of the plane in the chain, from 0. It is not the scene's channel.

| Name | Unit |
|---|---|
| `texture.<p>.haralick.<d>.<statistic>` | `Dimensionless` |
| `texture.<p>.lbp.<bin>` | `Dimensionless` |
| `texture.<p>.entropy` | `Dimensionless` |
| `texture.<p>.localStdDev` | `Intensity` |

With the prefix `stain`, the contrast at distance 1 in the first plane is
`stain.texture.0.haralick.1.contrast`. `<d>` is the distance as a number: `"01"` is named
`1`. The prefix keeps the figures of two chains over one layer apart.

With the default parameters, an object gets up to 25 figures per plane: 13 + 10 + 1 + 1. Each
further distance adds 13.

## 9. Limits

- **`maximumObjectSizePx` must cover the largest object of the layer.** The operation reads
  a border of that size plus 1 around each tile. An object that reaches the border's outer
  side inside the level is skipped and counted in the stage's `truncatedObjects`.
- **Not every larger object is recognised**, as with `measure.intensity`. An object with
  parts farther apart than the declared size, or whose pixels at the border's outer side
  lie under an object with a smaller id, is measured over the visible pixels and not counted
  (SDS `06-algorithm.md` §6.8).
- **Small and thin objects have few pairs and windows.** Their figures vary strongly from
  object to object. An object with no window of five by five pixels has no `localStdDev` at
  the default window, and one without a pixel inside it that has eight neighbours has no
  local binary patterns. A one-pixel object records its entropy only, which is 0.
- **The figures belong to the analysis level.** A distance of 1 at level 1 is about twice as
  long on the slide as at level 0 when the levels halve. Compare only figures measured at
  one level and at one pixel size.
- **An object without a finite sample in a plane** records nothing for that plane.
- Figures at every pixel, as a texture map of the slide, are written by `pixel.texture`
  ([texture-planes.md](texture-planes.md)), not by this operation.

**Cost.** The work goes with the pixels times the number of distances, plus the square of
`levels` for each object, plane and distance. The matrices are small: 128 KiB at 64 levels.
Most of the declared memory is the border of `maximumObjectSizePx` around each tile. At 4096
with a tile of 256 pixels the operation alone declares about 8.1 GB per tile, before the
planes. Measure large objects at a coarser analysis level, where they span fewer pixels.

## 10. Tests

The tests are in `tests/algorithm/test_measure_texture.cpp` (suite `MeasureTexture`), and two
more in the files the table names.

| Statement | Tests |
|---|---|
| every figure equals a brute-force reference | `MeasureTexture.MatchesAPerObjectBruteForceReference`, `MatchesTheReferenceAtSixtyFourLevelsOnUInt16`, `IntegerPlanesStretchPerObject` |
| the same at every tile size | `MeasureTexture.InvariantAtThreeTileSizes` |
| Haralick by hand | `MeasureTexture.ACheckerboardAveragesTheFourDirections`, `AUniformObjectLeavesTheUndefinedStatisticsOut`, `EachStatisticAveragesTheDirectionsWhereItIsFinite` |
| pairs inside the object only, distances | `MeasureTexture.APairThatLeavesTheObjectIsNotCounted`, `TwoDistancesRecordTwoNameSets` |
| quantisation and the range | `MeasureTexture.PerObjectQuantisationIsContrastInvariant`, `ABoundarySampleFallsInItsLevel`, `TheRangeOverrideChangesTheLevels`, `TheRangeClipsSamplesOutsideIt` |
| local binary patterns | `MeasureTexture.EveryPatternFallsInItsBin`, `AVerticalEdgeHasAKnownPatternHistogram`, `AUniformObjectIsAllBinEight` |
| entropy | `MeasureTexture.ACheckerboardHasOneBitOfEntropy`, `AUniformObjectHasZeroEntropyAndZeroLocalStdDev` |
| local standard deviation | `MeasureTexture.LocalStdDevOfAColumnGradient`, `LocalStdDevOfAFlatWindowAfterBrightRows`, `LocalStdDevOfASmallGradientOnALargeOffset`, `AnOverflownColumnSumLeavesTheFigureOut` |
| NaN and infinite samples, one pixel | `MeasureTexture.NaNInANeighbourOrAWindowSkipsIt`, `AnInfiniteSampleSpoilsOnlyItsWindows`, `AOnePixelObjectRecordsEntropyOnly` |
| names and features | `MeasureTexture.PrefixAndPlaneIndexNameTheFigures`, `FeaturesRestrictWhatIsRecorded` |
| the declared size, the level's edge, a restriction | `MeasureTexture.ObjectLargerThanTheHaloIsSkippedAndCounted`, `ObjectOfTheDeclaredSizeAnchoredAtItsRightApexIsMeasured`, `ObjectAnchoredOnTheLevelsRightEdgeIsMeasured`, `TheBoxWidensBelowTheAnchorRow`, `RestrictionAdmitsByAnchor` |
| refusals, the catalog entry | `MeasureTexture.RefusalsAtCreation`, `BindingRefusalsOnTheFirstTile`, `TheCatalogDescribesTheOperation` |
| the declared memory | `MeasureTexture.WorkingSetIsDeclared` in `tests/algorithm/test_working_set_segment.cpp` |
| imported objects in a stain plane | `MeasureStage.ImportedObjectsGetTextureInADeconvolvedPlane` in `tests/workspace/test_measure_stage.cpp` |

## See also

[texture-planes.md](texture-planes.md): `pixel.texture`, the same figures at every pixel, over
the window around it. Its `localStdDev` is the deviation of that one window over its samples
that are not NaN, where this operation records the mean over the whole windows inside the
object.

## References

- R. M. Haralick, K. Shanmugam, I. Dinstein, "Textural features for image classification",
  *IEEE Transactions on Systems, Man, and Cybernetics* SMC-3(6), 1973, 610–621.
- T. Ojala, M. Pietikäinen, T. Mäenpää, "Multiresolution gray-scale and rotation invariant
  texture classification with local binary patterns", *IEEE Transactions on Pattern Analysis
  and Machine Intelligence* 24(7), 2002, 971–987.
- SDS `06-algorithm.md` §6.8.
- Design: `docs/superpowers/specs/2027-01-01-texture-measurements-design.md`.
