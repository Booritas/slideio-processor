# Texture at every pixel (`pixel.texture`)

This document describes how slideio-processor turns one plane into planes of texture figures:
which planes it writes and in which order, how each is computed, and what it costs.

| | |
|---|---|
| Operation name | `pixel.texture` |
| Implementation | [src/algorithm/pixel/texture.cpp](../../src/algorithm/pixel/texture.cpp) (windows, planes), [src/algorithm/detail/texture_kernels.hpp](../../src/algorithm/detail/texture_kernels.hpp) (the statistics, shared with `measure.texture`) |
| Public API | `makePixelTexture`, `PixelTextureParameters` in [texture.hpp](../../include/slideio/processor/algorithm/pixel/texture.hpp) |
| Requirements | UR-SEG-20 |

## 1. Purpose

Tumour and stroma can have the same mean intensity and still look different. A texture plane
holds, at every pixel, a figure of the square window around it. A later stage can threshold
such a plane, segment it, or read it as a feature.

`measure.texture` computes the same figures for the objects of a layer
([texture.md](texture.md)). `pixel.texture` needs no objects. Its planes are an ordinary
raster, which the store keeps and another stage reads back.

There are four families of figures, selected with `features`:

| Family | What it describes | Section |
|---|---|---|
| `haralick` | how often two grey levels lie a given distance apart | 4 |
| `lbp` | the pattern of brighter and darker neighbours around a pixel | 5 |
| `entropy` | how evenly the grey levels are used, wherever they lie | 6 |
| `localStdDev` | how much the samples vary | 7 |

## 2. The stage

The operation takes exactly one plane. The stage writes its planes to a raster, which is
declared with their number and type.

```cpp
const RasterId raster = workspace->store()->rasters().declare(
    RasterDeclaration("texture", DataType::Float32, 6));
StageDefinition texture("texture");
texture.writesRaster(raster)
       .pipeline(PipelineSpec()
           .then(makeColourConvert(ColourSpace::Rgb, ColourSpace::Grey))
           .then(makePixelTexture(PixelTextureParameters().range(0.0, 255.0))));
```

The same chain in the recorded JSON form of a `PipelineSpec`:

```json
{
  "specVersion": 1,
  "channels": "all",
  "analysisLevel": 0,
  "operations": [
    {"name": "pixel.colour_convert", "parameters": {"from": "Rgb", "to": "Grey"}},
    {"name": "pixel.texture", "parameters": {"rangeMin": 0.0, "rangeMax": 255.0}}
  ]
}
```

The range is needed because the grey plane is `Float32` (section 3).

| Key | Type | Default | Meaning |
|---|---|---|---|
| `features` | string | `"haralick.contrast,haralick.inverseDifferenceMoment,haralick.angularSecondMoment,haralick.entropy,entropy,localStdDev"` | the planes to write (section 8), separated by commas; spaces around a word are ignored; no plane twice |
| `levels` | int | 8 | the grey levels of `haralick` and `entropy`; 2 to 64 |
| `rangeMin`, `rangeMax` | double | absent: the range of the input type | the samples the grey levels span; both or neither, `rangeMax` above `rangeMin`; needed for a float input |
| `distancesPx` | string | `"1"` | the offset distances of `haralick`: one to eight increasing integers from 1 to 64, each below `windowPx`, separated by commas, without spaces |
| `windowPx` | int | 15 | the side of the window; odd, 3 to 63 |

The distances and the window are in pixels of the run's analysis level. The planes are
`Float64` for a `Float64` input and `Float32` for every other. `Int64` and `UInt64` inputs are
not supported.

**Reading a plane back.** A later stage binds the raster with `readsRaster` and starts its
chain with `pixel.from_auxiliary`, whose `plane` picks one plane by its index. The raster
stores no plane names, so the index comes from the order in section 8.

**The window.** A pixel's window is the `windowPx` × `windowPx` square centred on it, without
the part beyond the level. So every pixel of the level has a window, smaller near the edge.
A NaN sample is left out of every window. Where the window has no sample, every plane is NaN.

## 3. Quantisation

`haralick` and `entropy` count grey levels, so the samples v are first put into L = `levels`
of them:

    level(v) = min(floor((v - lo) * L / (hi - lo)), L - 1)

lo and hi are `rangeMin` and `rangeMax`. Without them they are the ends of the input type's
range, 0 and 255 for 8-bit samples. A sample outside, an infinite one included, falls into the
nearer end level.

**The range is the same for every window.** `measure.texture` can stretch the levels over each
object's own range. `pixel.texture` does not do that per window: noise in a flat region would
fill all the levels, and a value would mean something else at every pixel.

**A float input needs a range.** A float type has no useful range of its own. This concerns
most chains, because `pixel.colour_convert` and `pixel.stain_deconvolution` write `Float32`.
Without a range the run passes validation and fails at its first tile:

    pixel.texture: Float32 input needs the parameters 'rangeMin' and 'rangeMax'

**Choose the range to fit the samples.** A 12-bit image stored in 16 bits uses 4096 of the
65536 values. Over the type's range with 8 levels, all its samples are in level 0. Its
`haralick` and `entropy` planes are then flat. Give the range 0 to 4095 instead.

`lbp` and `localStdDev` use the samples as they are.

## 4. Haralick

For each distance d, the pixel pairs with both ends in the window are counted in the four
directions (d, 0), (d, d), (0, d) and (−d, d), each pair in both orders. Each direction has a
co-occurrence matrix and from it the thirteen statistics, whose formulas are in
[texture.md](texture.md), section 4. The plane holds, for each statistic, the mean over the
directions in which it is defined.

A statistic that is defined in no direction is NaN. In a window of one grey level these are
`correlation` and `informationMeasure1`. The default planes name neither of them. In such a
window they have these values:

| Plane | Flat window |
|---|---|
| `haralick.angularSecondMoment` | 1 |
| `haralick.contrast` | 0 |
| `haralick.inverseDifferenceMoment` | 1 |
| `haralick.entropy` | 0 |
| `entropy` | 0 |
| `localStdDev` | 0; for float samples up to rounding (section 7) |

A window without a pair, as one with a single sample, has NaN in every `haralick` plane.

## 5. Local binary patterns

A **centre** is a pixel of the window whose eight neighbours all lie in the window too and are
not NaN. In a whole window those are the inner (`windowPx` − 2)² pixels. Each centre has one
of the ten patterns of [texture.md](texture.md), section 5: a neighbour's bit is 1 when its
sample is not below the centre's.

The plane `lbp.<bin>` is the share of the bin among the window's centres, so the ten add up
to 1. In a flat window `lbp.8` is 1. A window without a centre has NaN in all ten.

## 6. Entropy

The Shannon entropy of the window's grey levels in bits, −Σ h(k) log₂ h(k), where h(k) is the
share of the samples in level k. It is at most log₂ L: 3 for 8 levels.

## 7. Local standard deviation

The population standard deviation of the window's samples, in the units of the input. It is
NaN when a sample of the window is infinite.

The sums take each sample less a constant of the tile, near the mean of its samples, which
keeps the rounding small. For integer inputs the constant is an integer. So a flat window of
8- or 16-bit samples gives exactly 0. The squares of 32-bit samples can be larger than a
double holds exactly, so there the result can round.

For float samples the constant is not rounded. A flat or nearly flat window then gives 0 only
up to rounding: the square root turns a tiny residue of the sums into a larger one. The figure
stays small against the range of the samples. For a flat window of 255 it can reach about
10⁻⁵. So do not test this plane for exactly 0. Compare it with a small threshold.

## 8. The order of the planes

The planes come in one fixed order, whatever the order of the words in `features`:

| Order | Word | Planes |
|---|---|---|
| 1 | `haralick.<statistic>` | for each distance, ascending, the selected statistics in this order: `angularSecondMoment`, `contrast`, `correlation`, `variance`, `inverseDifferenceMoment`, `sumAverage`, `sumVariance`, `sumEntropy`, `entropy`, `differenceVariance`, `differenceEntropy`, `informationMeasure1`, `informationMeasure2` |
| 2 | `lbp.<bin>` | the selected bins, 0 to 9, ascending |
| 3 | `entropy` | one |
| 4 | `localStdDev` | one |

`haralick` alone selects all thirteen statistics, and `lbp` all ten bins. The full set at D
distances is 13 · D + 12 planes.

So the default list starts with `haralick.contrast`, but its first plane is
`haralick.angularSecondMoment`. Two examples:

| Plane | The default | `"localStdDev,lbp.8,haralick.contrast"` with `distancesPx` `"1,3"` |
|---|---|---|
| 0 | `haralick.angularSecondMoment` | `haralick.contrast` at distance 1 |
| 1 | `haralick.contrast` | `haralick.contrast` at distance 3 |
| 2 | `haralick.inverseDifferenceMoment` | `lbp.8` |
| 3 | `haralick.entropy` | `localStdDev` |
| 4 | `entropy` | |
| 5 | `localStdDev` | |

## 9. Cost and limits

**Time.** The window slides along each row: one column enters, one leaves. With D distances
the work per pixel is of the order of 4 · D · (`windowPx` + `levels`²). The window's side
counts only linearly. The levels count squared: at 64 levels each distance costs about
16 000 steps per pixel, whatever the window. For a large window, use a coarser analysis level
or fewer grey levels.

**Memory.** One tile declares 8 bytes per pixel of the tile grown by half the window on every
side, and 32 · D · L² + 416 · D + 8 · (L + 10) + 1024 bytes. With the
default parameters the second part is 3632 bytes.

**Storage.** Each `Float32` plane is 4 bytes per pixel before compression, so the six default
planes are 24. Region maps rarely need level 0. Select the planes you use and a coarser level.

**The tile grid does not show.** All planes but `localStdDev` are the same bit for bit at every
tile size. `localStdDev` can differ in its rounding, because the constant of section 7 differs
from tile to tile. On textured windows the tests accept 10⁻⁷ of the value. On a flat or nearly
flat window of float samples the difference can be larger than that share of the value: one
tile can give 0 and another a small positive figure, as section 7 describes.

**Differences from `measure.texture`.** On a square object of the window's side, each plane at
the object's centre equals the measurement, up to rounding. Where the measurement is left out,
the plane is NaN. This holds under two conditions:

- `levels`, `rangeMin`, `rangeMax`, `distancesPx` and `windowPx` are the same in both
  operations. The defaults differ: `windowPx` is 15 here and 5 there.
- No sample of the object is NaN. With one, `measure.texture` leaves `localStdDev` out, while
  the plane has a value.

Two things differ otherwise:

- `localStdDev` here is the deviation of one window over its samples that are not NaN.
  `measure.texture` averages the deviations of the whole windows inside the object, and
  records nothing when no window fits. A NaN sample excludes each window it lies in.
- The grey levels here always span a fixed range. `measure.texture` uses each object's own
  range unless one is given.

**The figures belong to the analysis level.** A window of 15 pixels covers twice the length on
the slide when the level's pixels are twice as large. Compare only planes of one pixel size.

## 10. Tests

The tests are in `tests/algorithm/test_pixel_texture.cpp` (suite `PixelTexture`), and two
more in the files the table names.

| Statement | Tests |
|---|---|
| every plane equals a brute-force reference at every pixel, the level's edge included | `PixelTexture.MatchesAPerPixelBruteForceReference` |
| the planes agree with `measure.texture` on a square object | `PixelTexture.AgreesWithMeasureTextureOnASquareObject` |
| the same at three tile sizes, `localStdDev` up to rounding | `PixelTexture.InvariantAtThreeTileSizes` |
| the order and the selection of the planes | `PixelTexture.PlanesComeInCanonicalOrder`, `TwoDistancesGiveTwoPlaneSets` |
| the range: needed for float, the type's for integers, clipping | `PixelTexture.FloatInputNeedsARange`, `UInt16QuantisesOverTheTypeRangeByDefault`, `ARangeClipsSamplesOutsideIt` |
| Haralick by hand | `PixelTexture.ACheckerboardAveragesTheFourDirections`, `AFlatWindowLeavesTheUndefinedStatisticsNaN`, `TheLargestDistanceStillPairs`, `APairWithANaNEndIsNotCounted` |
| local binary patterns | `PixelTexture.AFlatWindowIsAllBinEight`, `ABrightPixelMakesOneBinZeroCentre`, `ACentreBesideANaNHasNoPattern` |
| entropy and local standard deviation | `PixelTexture.ACheckerboardHasAKnownEntropy`, `ARampHasAKnownLocalStdDev`, `AFlatWindowInATexturedTileIsExactlyZero` |
| NaN and infinite samples | `PixelTexture.NaNIsNotASample`, `AnAllNaNWindowIsNaNEverywhere`, `InfinityIsASample` |
| a level smaller than the window | `PixelTexture.ALevelSmallerThanTheWindowIsStillValued` |
| refusals, the catalog entry | `PixelTexture.RefusalsAtCreation`, `TheCatalogDescribesTheOperation`, `TheCatalogCreatesItWithARange` |
| the declared memory | `WorkingSetPixel.TextureBoundedOnThePattern` in `tests/algorithm/test_working_set_pixel.cpp` |
| the default planes stored by a stage and read back | `TextureStage.ADefaultTextureRasterIsStoredAndReadBack` in `tests/workspace/test_measure_stage.cpp` |

## References

- The papers of [texture.md](texture.md): Haralick, Shanmugam and Dinstein 1973; Ojala,
  Pietikäinen and Mäenpää 2002.
- SDS `06-algorithm.md` §6.8.
- Design: `docs/superpowers/specs/2027-01-02-texture-planes-design.md`.
