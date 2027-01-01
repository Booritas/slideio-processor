# Density rasters (`object.density`)

This document describes how slideio-processor bins objects into a coarse grid and
writes the grid as a raster: how many objects lie in each cell, their number per
square millimetre, or the sum or mean of one measurement over them.

| | |
|---|---|
| Rule name | `object.density` |
| Implementation | [src/workspace/rules/density.cpp](../../src/workspace/rules/density.cpp) |
| Public API | `StageDefinition::objectRule` with `writesRaster` |
| Requirements | UR-SPA-3 |

## 1. Purpose

A hotspot question asks where the cells of a kind gather, not where each one is.
`object.density` collapses millions of objects into one small picture, for example
with cells of 100 µm. A viewer can show it as an overview, and an agent can read it
instead of the objects. A later pixel stage can read it back, to blur or threshold it.

An object stage runs the rule over a selection of objects. The rule reads the stored
objects and no pixels.

## 2. The grid

The cells are squares with a side of `c` level-0 pixels. `c` is `cellSizePx`, or
`cellSizeUm` divided by the pixel size, rounded to a whole number of at least 1. The
side in micrometres is therefore `c` times the pixel size, which can differ slightly
from `cellSizeUm`.

The grid is aligned to the scene origin. Cell `(i, j)` covers the pixels
`[i c, (i + 1) c) × [j c, (j + 1) c)`. The grid has `ceil(W / c)` columns and
`ceil(H / c)` rows over a scene of `W × H` pixels. The last column and row can reach
past the scene. The same cell size gives the same grid on every run, whatever is
selected.

An object belongs to the cell that holds its **anchor pixel**, as in the grouping of
an aggregate query by region. It is not split between cells and its centroid is not
used. An object whose anchor lies outside the scene counts as skipped.

## 3. The statistics

| `statistic` | A cell holds | An empty cell |
|---|---|---|
| `Count` | the number of objects | 0 |
| `Density` | the number of objects per mm² | 0 |
| `Sum` | the sum of a measurement | 0 |
| `Mean` | the mean of a measurement | NaN |

`Density` needs the pixel size. It divides by the area of a whole cell,
`(c · pixelSize / 1000)²`, also in the partial cells at the right and bottom edges.
Their values are low where the scene covers only part of the cell.

`Sum` and `Mean` take the measurement named by `measurement`. The value is the
producer's, or with `assertedBy` the one that stage asserted. The stage then names it
with `dependsOn`. An object without the measurement is skipped and counts as skipped.
A mean of nothing is not 0, so a cell without a value holds NaN.

## 4. The selection

The objects are those of the stage's selection, from `Complete` stages only. A class
is selected as everywhere else: by a label, or by a bound on the `class` measurement.
When another stage asserted that label or measurement, name that stage with
`dependsOn`. Without it the raster does not go stale when that stage runs again.

## 5. The raster

The stage declares one raster, `Float64` with one plane, with `writesRaster`. One
raster pixel is one cell. A re-run replaces the raster. A run that fails or is
cancelled leaves it unpopulated, and it reads as zero. A stage refused before the run
keeps the previous raster.

### 5.1 Example: cells per square millimetre on a 100 µm grid

`cells` is the layer of the detected cells. The pixel size of the slide is 0.25 µm, so
a cell of the grid is 400 pixels wide.

```cpp
const RasterId density =
    workspace->store()->rasters().declare(RasterDeclaration("density", DataType::Float64, 1));

StageDefinition stage("density");
stage.selectsObjects(ObjectQuery().layer(cells))
    .objectRule("object.density", OperationParameters()
                                      .setDouble("cellSizeUm", 100.0)
                                      .setString("statistic", "Density"))
    .writesRaster(density);
```

At this size a 20 × 20 mm section is a grid of 200 × 200 cells.

### 5.2 Reading it back

A later stage declares the raster with `readsRaster` and reads it with
`pixel.from_auxiliary`.

```cpp
PipelineSpec spec;
spec.operation("pixel.from_auxiliary", OperationParameters()
                                           .setString("auxiliaryName", "density")
                                           .setString("outputType", "Float64"));

const RasterId copy =
    workspace->store()->rasters().declare(RasterDeclaration("copy", DataType::Float64, 1));

StageDefinition reader("read-density");
reader.readsRaster("density", density).writesRaster(copy).pipeline(spec);
```

At level 0 every pixel holds the value of its cell. The value is not interpolated. A
view of two or more cells per pixel reads an overview page, where the raster has one.

### 5.3 Overviews

An overview sample is the mean of the samples below it that are not NaN, and NaN only
when all of them are. In a `Count`, `Density` or `Sum` map it is a per-cell average,
not a total. In a `Mean` map it is the unweighted mean of the cell means that are not
NaN, not the mean over the objects.

### 5.4 Export

A `rasterTiff` export of the raster gives one sample per cell. Its page 0 has the size of
the grid, and its pixel size is that of a cell, `c` times the pixel size of the slide,
when the workspace has one.

## 6. Parameters

| Key | Type | Default | Meaning |
|---|---|---|---|
| `cellSizeUm` | double | 0 | the side of a cell in micrometres, above 0; 0 when not given |
| `cellSizePx` | int | 0 | the side of a cell in level-0 pixels, at least 1; 0 when not given |
| `statistic` | enum | `Count` | `Count`, `Density`, `Sum` or `Mean` |
| `measurement` | string | `""` | the measurement of `Sum` and `Mean` |
| `assertedBy` | string | `""` | the stage that asserted the measurement |

Exactly one of `cellSizeUm` and `cellSizePx` is given, that is, not 0. The refusals
are listed in SDS `06-algorithm.md` §6.11. A stage with neither is refused before the
run, not when the rule is created.

## 7. Memory and cost

The grid is held in memory: 8 bytes per cell for `Count` and `Density`, and 16 for
`Sum` and `Mean`. A grid above the workspace's memory ceiling is refused before the
run, and nothing is written. The memory does not grow with the number of objects.

At a 100 µm cell size a 20 × 20 mm section has 40,000 cells. At 1 µm it has
400 million, which the default ceiling of 2 GiB refuses.

The rule makes one pass over the selection and then writes the grid in tiles of at
most 1024 × 1024 cells. It runs on one thread, like every object stage.

## 8. Staleness

The stage record holds the rule and its parameters. The raster goes stale when the
objects are produced again, when a stage named with `dependsOn` runs again or when a
parameter changes. A stage that reads the raster goes stale when the raster is written
again.

The grid has no tiles of the slide in it, so the result does not depend on a tile
size, given the same objects.

## 9. Tests

The tests are mainly in `tests/workspace/test_object_density.cpp` (suite
`ObjectDensity`) and `tests/workspace/test_object_stage.cpp` (suite `ObjectStage`).

| Statement | Tests |
|---|---|
| counts by cell, the anchor convention | `ObjectDensity.CountsByHand`, `AnAnchorAtACellsFirstAndLastPixelIsInThatCell`, `TheLastPartialCellCounts`, `AnAnchorOutsideTheSceneIsSkipped` |
| the cell size | `ObjectDensity.CellSizeInMicrometres`, `ATinyCellSizeIsOnePixel` |
| density | `ObjectDensity.DensityPerSquareMillimetre` |
| sum and mean, NaN for an empty mean | `ObjectDensity.SumAndMeanOfAProducerMeasurement`, `MeanOfObjectsWithoutTheMeasurementIsNaN`, `AnAssertedMeasurementThroughAssertedBy` |
| grids of several tiles | `ObjectDensity.AGridWiderThanOneTileIsWrittenWhole`, `TilesOfACoarseGridStartAtTheirCellOrigin` |
| refusals | `ObjectDensity.EveryParameterRefusal`, `DensityWithoutAPixelSizeIsRefused`, `CellSizeUmWithoutAPixelSizeIsRefused`, `AssertedByWithoutDependsOnIsRefused`, `AssertedByNamingAnUnknownStageIsRefused` |
| memory | `ObjectDensity.AGridAboveTheMemoryCeilingIsRefused`, `SumAndMeanNeedTwiceTheMemory` |
| the declared raster | `ObjectStage.AStageWritingARasterItsRuleDoesNotIsRefused`, `ARuleWritingARasterTheStageDoesNotDeclareIsRefused`, `ARasterOfAnotherFormatIsRefused`; `SlideRun.AStageWritingARasterItsRuleDoesNotIsRefusedFirst`, `ARuleWritingARasterTheStageDoesNotDeclareIsRefusedFirst`, `ARasterOfAnotherFormatIsRefusedFirst`, `APlaneCountMismatchIsRefusedFirst` (`tests/run/test_slide_run.cpp`) |
| re-run, refusal and failure | `ObjectDensity.ARerunReplacesTheGrid`, `ARefusedRerunKeepsTheEarlierGrid`, `ObjectStage.AFailureInFinishLeavesNoRaster` |
| read-back and staleness | `ObjectDensity.ALaterStageReadsTheGridBack`, `TheRasterGoesStaleWithTheObjects` |
| the export | `WorkspaceExport.DensityRasterHasOneSamplePerCell` (`tests/run/test_workspace_export.cpp`) |
| overviews skip NaN | `PyramidTiffWriter.FloatsSkipNaNInTheMean` (`tests/storage/test_pyramid_tiff_writer.cpp`) |
| the catalog entry | `ObjectDensity.TheDescriptorNamesTheRaster` |

## References

- SDS `06-algorithm.md` §6.11.
- Design: `docs/superpowers/specs/2027-01-01-density-rasters-design.md`.
