# Comparing objects with another layer (`object.overlap`)

This document describes how slideio-processor compares the objects of one layer with those
of another: how many of them overlap each object, which one matches it best, and how much
of the object they cover.

| | |
|---|---|
| Rule name | `object.overlap` |
| Implementation | [src/workspace/rules/overlap.cpp](../../src/workspace/rules/overlap.cpp) (rule), [src/workspace/rules/detail/pixel_runs.cpp](../../src/workspace/rules/detail/pixel_runs.cpp) (pixels), [src/workspace/rules/detail/pixels_cache.cpp](../../src/workspace/rules/detail/pixels_cache.cpp) (cache), [src/workspace/rules/detail/other_layer.cpp](../../src/workspace/rules/detail/other_layer.cpp) (class filter, parent edge) |
| Public API | `StageDefinition::objectRule` |
| Requirements | UR-SPA-4 |

## 1. Purpose

A segmentation is judged against annotations, or against another method, by asking for each
object how well the other layer matches it. The usual figure is the intersection over union
(IoU): the area two objects share, divided by the area they hold together. It is 1 for
identical objects and 0 for objects that share nothing.

`object.overlap` stores that figure and three more on each object, as measurements. An
aggregate query then gives the mean IoU, or the share of objects above 0.5. It is
CellProfiler's `MeasureObjectOverlap` per object. A summary of the matches per region, with
precision and recall, is not part of the rule.

An object stage runs the rule over a selection of objects. The rule reads stored polygons
and no pixels. The stage names the other layer with `readsLayer`. The two layers are
usually siblings, as two segmentations of one slide are.

## 2. Which pixels an object holds

A pixel belongs to an object when its **centre** lies inside the outline, by the even-odd
rule. It is the test of `Polygon::contains`. A hole is outside. A centre exactly on an edge
belongs to the polygon on the right of that edge, not to the one on its left, so two
polygons with a common side never both hold it.

The intersection and both areas are counts of such pixels at level 0. For an outline that
follows the pixel grid, the count equals `Polygon::area()` if the outer rings do not overlap
and the holes lie inside their outer ring without overlapping each other.
`Polygon::area()` subtracts each hole as it is drawn. Where two outer rings overlap, the even-odd rule makes the common part a
hole. None of its pixels count, while `Polygon::area()` adds that part for both rings.

**Why not the geometric area.** Imported annotations and simplified outlines have diagonal
edges, and there the ways to measure an area differ. Take a right triangle with legs of 10
pixels:

| Measure | Value |
|---|---|
| geometric area, `Polygon::area()` | 50 |
| pixels that the library's coverage kernel marks, every pixel an edge passes through | 55 |
| pixels whose centre is inside | 45 |

An intersection from the coverage kernel over geometric areas would give the triangle an IoU
with itself of 55 / (50 + 50 − 55) = 1.22. Two triangles that share only their diagonal
would overlap. With one count for the intersection and the areas alike, the triangle has IoU
45 / (45 + 45 − 45) = 1 with itself, the two triangles share no pixel, and the three ratios
`iou`, `fraction` and `covered` stay between 0 and 1.

**An outline without a pixel.** A sliver thinner than a pixel may hold no pixel's centre. Its
area is 0, nothing overlaps it, and it records four zeros.

## 3. The figures

Each selected object A gets these four measurements, all dimensionless. `<prefix>` is
`overlap` unless the parameter `prefix` says otherwise. The **candidates** are the objects of
the other layer that count (section 4). One **overlaps** A when they share at least one pixel.

| Measurement | Meaning |
|---|---|
| `<prefix>.count` | the number of candidates that overlap A |
| `<prefix>.iou` | the IoU of A and its best match |
| `<prefix>.fraction` | the share of A's pixels that the best match holds |
| `<prefix>.covered` | the share of A's pixels that all candidates hold together, each pixel counted once |

The **best match** is the candidate with the largest IoU. A tie goes to the smaller object
id.

All four are always asserted. An object that nothing overlaps records four zeros, so a mean
over the selection covers every object. An object with an empty geometry gets nothing and
counts as skipped.

### 3.1 Worked examples

A is a square of 10 × 10 pixels unless the table says otherwise.

| Case | `count` | `iou` | `fraction` | `covered` |
|---|---|---|---|---|
| an identical square | 1 | 1 | 1 | 1 |
| a square of the same size, shifted by half: 50 pixels in both, 150 in either | 1 | 50/150 | 0.5 | 0.5 |
| A is 4 × 4, inside a square of 10 × 10: 16 pixels of 100 | 1 | 0.16 | 1 | 1 |
| two candidates, each one half of A | 2 | 0.5 | 0.5 | 1 |
| two candidates of 40 and 60 pixels inside A, which share 20 | 2 | 0.6 | 0.6 | 0.8 |
| A has a hole of 4 × 4, and the candidate fills just the hole | 0 | 0 | 0 | 0 |
| a square that touches A along a side | 0 | 0 | 0 | 0 |

In the fifth row the candidates cover 40 + 60 − 20 = 80 of A's 100 pixels. The pixels they
share count once.

`iou` and `fraction` answer different questions. In the third row A lies wholly inside its
match, so `fraction` is 1, and `iou` is low because the match is much larger.

The figures are not symmetric. To find the annotations that no segmented object matches,
run a second stage that selects the annotations and reads the segmentation. That stage costs
more when an annotation is a wide region with very many small objects in it (section 7).

### 3.2 The smallest IoU that counts

With `minimumIoU`, a best match below it does not count: `iou` and `fraction` are 0, and the
match becomes no parent. An IoU of exactly the minimum counts. `count` and `covered` do not
depend on it. The half-shifted square above, with a `minimumIoU` of 0.5, records a count of 1,
an IoU of 0, a fraction of 0 and a coverage of 0.5.

## 4. Which objects count

| Parameters | Objects of `layer` that count |
|---|---|
| none | every object |
| `label` | those whose own label is `label` |
| `label` and `labelledBy` | those that the stage `labelledBy` put in the class `label` |

Only objects of complete stages count (`StageVisibility::CompletedOnly`). No filter of the
stage's selection applies to them. An object with an empty geometry never counts.

The class filter is the one of `object.relate` ([relate.md](relate.md), section 5). An
object's own label is the one its producer or an import gave it. A label of the same name
that a classifier asserted does not count. A label that the vocabulary does not hold is not an
error: every object records zeros. `labelledBy` names an `object.threshold_classes` stage
that the stage declares with `dependsOn`, and `label` is one of its `classes`.

## 5. The parent edge

With `assignParent`, which is off by default, the best match becomes the object's parent,
unless its IoU is below `minimumIoU`.

The other layer must then be an ancestor of the objects' layer, at any distance, because the
store accepts a parent from an ancestor layer only. For two sibling layers the stage is
refused before it runs. Leave `assignParent` at false there and take the figures alone.

**An existing parent stays**, whichever stage asserted it, even when the best match is
another object. The edge of a stage that is not complete, a crashed one for example, also
stays. The object still gets its four figures. [relate.md](relate.md), section 3, describes
how to give an object another parent.

### 5.1 Example: a segmentation against annotations

The layers `nuclei` and `annotated` are siblings. The stage compares every segmented nucleus
with the annotated ones and drops matches below an IoU of 0.5.

```cpp
StageDefinition stage("against-annotations");
stage.selectsObjects(ObjectQuery().layer(nuclei))
    .readsLayer(annotated)
    .objectRule("object.overlap", OperationParameters()
                                      .setString("layer", "annotated")
                                      .setDouble("minimumIoU", 0.5));
```

A nucleus with an `overlap.iou` above 0 has a match. One with an `overlap.count` above 0 and
an `overlap.iou` of 0 meets an annotation, but matches none well enough.

## 6. Parameters

| Key | Type | Default | Meaning |
|---|---|---|---|
| `layer` | string | required | the name of the other layer; not the selection's own |
| `label` | string | `""` | the class of the layer's objects that count; empty for every object |
| `labelledBy` | string | `""` | the `object.threshold_classes` stage that asserted the class |
| `classMeasurement` | string | `"class"` | the asserted measurement that holds an object's bin index |
| `prefix` | string | `"overlap"` | the start of the measurement names; non-empty, no dot at the end |
| `minimumIoU` | double | 0 | the IoU below which the best match does not count; 0 to 1 |
| `assignParent` | bool | `false` | give an object without a parent its best match |

`labelledBy` needs `label`. The refusals are listed in SDS `06-algorithm.md` §6.11.

## 7. The search and its cost

For each object:

1. **Its pixels.** A scanline finds the pixels of the object over its whole box, as runs: the
   first and the last pixel of each stretch in a row.
2. **The candidates.** One R-tree query returns the objects of the other layer whose boxes
   meet the object's box.
3. **Each candidate.** The runs of both are intersected row by row. A candidate that shares
   a pixel is counted, compared with the best so far and added to the union that gives
   `covered`.

The memory goes with the rows and the runs, not with the area. Two large regions need no grid
of the size of their common box.

**The run cache.** Many objects often meet the same large candidate, such as cells in one
annotated region. The rule keeps the runs of the candidates asked for last, so it scans such
a region once. The cache has a budget of 2,097,152 rows and runs together, about 60 MB when
each row has one run. There is no limit on the number of candidates, so many small ones do
not push out a large one while all fit. When the budget is full, the candidates not asked for
the longest go first.

Limits of the cost:

- **A candidate above the whole budget is never kept.** It is scanned again for every object
  that meets it. A region of 100,000 rows reaches the budget at about 20 runs per row. A
  tissue mask with many holes could reach that.
- The store decodes a candidate's whole polygon for every object whose query returns it. The
  cache saves only the scan.
- **The union is merged once per candidate.** For `covered`, the pixels a candidate shares
  with the object are merged row by row into those of the candidates before it, and each
  merge copies the runs the row already holds. Runs that touch become one, so candidates
  that fill the object cost little. For one very wide object that meets very many small,
  separate candidates, the work in a row grows with the square of their number there. A
  stage that selects large annotated regions and reads a segmentation is that case.
- The selected objects are not cached. Each is scanned once.

The rule runs on one thread, like every object stage. The cancellation token is checked for
every object and for every candidate.

## 8. Staleness

The stage record holds the rule and its parameters. The stage reads the objects' layer and
the other layer, and depends on a classifier with `dependsOn`. It goes stale when either layer
is produced again, when the classifier runs again or when a parameter changes. A re-run
discards the stage's measurements and parent edges first, and asserts them anew.

The result does not depend on the tile size of the stages that produced the objects, given
the same polygons, because the rule reads no tiles.

## 9. Tests

The tests are in `tests/workspace/test_object_overlap.cpp` (suite `ObjectOverlap`) and
`tests/workspace/test_pixel_runs.cpp` (suites `PixelRuns` and `PixelsCache`).

| Statement | Tests |
|---|---|
| the figures by hand | `ObjectOverlap.IdenticalSquares`, `HalfOverlappingSquares`, `ASquareInsideALargerOne`, `TwoCandidatesCoverHalves` |
| the best match and the union | `ObjectOverlap.TheBestOfUnequalCandidatesAndTheirUnionCount`, `CandidatesThatReachBeyondTheObjectOnEverySide` |
| holes, touching, nothing there | `ObjectOverlap.AHoleIsNotIntersection`, `TouchingSquaresDoNotOverlap`, `NoCandidatesGiveZeros` |
| diagonal edges, slivers | `ObjectOverlap.ADiagonalPolygonMatchesItself`, `TrianglesOnADiagonalDoNotOverlap`, `AZeroAreaOutlineRecordsZeros` |
| the smallest IoU that counts | `ObjectOverlap.MinimumIoUGatesTheBestFigures`, `AnIoUOfExactlyTheMinimumCounts` |
| the parent edge, ties | `ObjectOverlap.AssignParentWritesTheEdgeToTheBest`, `AssignParentDefaultsToFalse` |
| an existing parent stays | `ObjectOverlap.AssignParentKeepsAnExistingParent`, `AnEdgeOfAnUnfinishedStageStays` |
| the prefix | `ObjectOverlap.PrefixNamesTheMeasurements` |
| the class filters | `ObjectOverlap.OnlyTheLabelledClassCounts`, `ALabelAloneIsTheObjectsOwn` |
| refusals | `ObjectOverlap.Refusals` |
| staleness, re-run | `ObjectOverlap.StaleWithTheOtherLayer` |
| cancellation | `ObjectOverlap.ACancelledTokenStopsTheRun`, `CancellationAmongTheCandidatesStopsTheObject` |
| one scan of a large candidate | `ObjectOverlap.ManyCellsAgainstOneDetailedRegion`, `ALargeCandidateStaysCachedAmongManySmallOnes` |
| two large regions, no grid | `ObjectOverlap.ALargeRegionPairNeedsNoDenseGrid` |
| the cache: order, budget, oversize | `PixelsCache.DropsTheOnesNotAskedForTheLongest`, `OneLargeObjectTakesTheRoomOfSeveral`, `AnObjectBeyondTheBudgetIsNotKept` |
| the pixels are those of `Polygon::contains` | `PixelRuns.ARectangleByHand`, `ARightTriangleMatchesContains`, `RandomPolygonsMatchContains`, `OverlappingOuterRingsCountOnce`, `AWindowClipsTheRows`, `RunsAtLargeCoordinates` |
| intersection and union of runs | `PixelRuns.IntersectionOfTwoRunSetsMatchesBruteForce`, `UnionMergesRuns`, `UnionBridgesTwoRuns`, `UnionKeepsTheEmptyRowsBetween` |
| the catalog entry | `ObjectOverlap.TheCatalogDescribesTheRule` |

## References

- CellProfiler, `MeasureObjectOverlap` module.
- SDS `06-algorithm.md` §6.11.
- Design: `docs/superpowers/specs/2027-01-01-layer-overlap-design.md`.
