# Neighbour queries (`object.neighbours`)

This document describes how slideio-processor measures the neighbourhood of each
object: how many objects lie within a radius of it, how many touch it, and how far
the nearest one is.

| | |
|---|---|
| Rule name | `object.neighbours` |
| Implementation | [src/workspace/rules/neighbours.cpp](../../src/workspace/rules/neighbours.cpp) (rule), [src/workspace/rules/detail/polygon_distance.cpp](../../src/workspace/rules/detail/polygon_distance.cpp) (distances) |
| Public API | `StageDefinition::objectRule` |
| Requirements | UR-SPA-1 |

## 1. Purpose

A pathologist's spatial questions start with neighbours: how many lymphocytes lie
within 10 µm of a tumour cell, how far the nearest stromal cell is, which cells
touch. `object.neighbours` records these figures on each object as measurements, so
that rules, scores, aggregate queries and exports use them like any other
measurement.

An object stage runs the rule over a selection of objects. The rule reads stored
polygons and no pixels.

## 2. The relation

The distance between two objects is measured **edge to edge**: the smallest
distance between their outlines. CellProfiler's `MeasureObjectNeighbors` answers
the same question within a distance by expanding the objects.

- The distance is 0 when the outlines cross, share an edge or share a vertex, and
  when one object lies inside the other.
- Every ring counts, holes included. An object inside another's hole is as far as
  the hole's edge.
- A vertex on an outline counts as inside it. A vertex just outside a diagonal
  edge is outside, and its distance is small and above 0.

The arithmetic is in double precision on the integer vertices, without a
tolerance. The result does not depend on the order of the two objects.

An object **counts** as a neighbour when its distance is at most the radius. An
object exactly at the radius counts. A fractional radius is not rounded. A
neighbour is **touching** when its distance is 0. An object is never its own
neighbour.

Objects are compared by their outlines, not by their centroids. A large and a small
cell that touch are neighbours at distance 0 although their centroids are far apart.

## 3. The figures

Each selected object gets these measurements. `<prefix>` is `neighbours` unless the
parameter `prefix` says otherwise.

| Measurement | Unit | Meaning | Asserted |
|---|---|---|---|
| `<prefix>.count` | dimensionless | neighbours within the radius | always |
| `<prefix>.touching` | dimensionless | neighbours at distance 0 | always |
| `<prefix>.distance` | level-0 pixels | smallest edge distance | when count is above 0 |
| `<prefix>.centroidDistance` | level-0 pixels | centroid distance to that nearest neighbour | when count is above 0 |
| `<prefix>.distance.um` | micrometres | `distance` times the pixel size | when count is above 0 and the pixel size is known |
| `<prefix>.centroidDistance.um` | micrometres | `centroidDistance` times the pixel size | when count is above 0 and the pixel size is known |

The nearest neighbour is the one at the smallest edge distance. A tie goes to the
smaller object id. `centroidDistance` is the distance to that object's centroid. It
is not the distance to the nearest centroid. The centroids are area-weighted and not
rounded, the same as the measured `centroid.x` and `centroid.y`.

Both distances are searched for **within the radius only**. An object without a
neighbour has no distance, and a threshold rule on it treats the measurement as
missing.

The CSV exporter pairs a measurement with its `.um` twin. The unit setting of the export
picks the pixel column, the micrometre column or both.

An object with an empty geometry gets nothing and counts as skipped.

## 4. The pool

The **pool** is the set of objects that can be neighbours.

| Parameters | Pool |
|---|---|
| none | the objects of the layer the stage selects |
| `layer` | the objects of that layer |
| `label` and `labelledBy` | the objects of the pool layer that the stage `labelledBy` put in the class `label` |

Only the layer of the stage's selection applies to the pool. A selection filtered by
region or label restricts the objects that get figures, not the objects that are
counted. Only objects of complete stages are counted
(`StageVisibility::CompletedOnly`).

`layer` names a layer that the stage declares with `readsLayer`. With a nucleus
layer as the pool of a cell layer, a cell's own nucleus is a touching neighbour at
distance 0.

### 4.1 A class

`labelledBy` names an `object.threshold_classes` stage that the stage declares with
`dependsOn`. `label` is one of that stage's `classes`, compared exactly. A pool
object counts when **that stage** asserted the class's bin index on it, in the
measurement `class`. The same label from another stage or from the object's producer
does not count. An object the classifier skipped does not count.

The class restricts the pool only. The objects that get figures can be of any class.

The classifier must have classified the objects of the pool layer. A classifier of
another layer gives count 0 and touching 0 on every object, without an error.

A class that no object has gives count 0 and touching 0 on every object. A label
that the store's vocabulary does not hold does the same, without a query. Neither is
an error.

`classMeasurement` names the measurement that holds the bin index. The only value
accepted with `label` is `class`, which is what `object.threshold_classes` asserts.

### 4.2 Example: lymphocytes near each cell

The stage `classify` has sorted the cells into `other` and `lymphocyte`. The stage
below counts, for every cell, the lymphocytes within 10 µm. The pixel size of the
slide is 0.25 µm, so the radius is 40 pixels.

```cpp
StageDefinition stage("lymphocytes");
stage.selectsObjects(ObjectQuery().layer(cells))
    .objectRule("object.neighbours", OperationParameters()
                                         .setDouble("radiusPx", 40.0)
                                         .setString("label", "lymphocyte")
                                         .setString("labelledBy", "classify")
                                         .setString("prefix", "lymphocytes"));
stage.dependsOn("classify");
```

Every cell gets `lymphocytes.count`. A cell with a lymphocyte in reach also gets
`lymphocytes.distance`.

## 5. Parameters

| Key | Type | Default | Meaning |
|---|---|---|---|
| `radiusPx` | double | required | the radius in level-0 pixels; finite and above 0 |
| `layer` | string | `""` | the pool's layer; empty for the layer the stage selects |
| `label` | string | `""` | the class of the objects to count; empty for every object |
| `labelledBy` | string | `""` | the `object.threshold_classes` stage that asserted the class |
| `classMeasurement` | string | `"class"` | the asserted measurement that holds the bin index |
| `prefix` | string | `"neighbours"` | the start of the measurement names; non-empty, no dot at the end |

`label` and `labelledBy` are set together or not at all. The refusals are listed in
SDS `06-algorithm.md` §6.11.

## 6. Choosing the radius

`radiusPx` is in level-0 pixels, like every radius in the catalog. Divide a distance
in micrometres by the pixel size:

| Distance | at 0.25 µm per pixel | at 0.5 µm per pixel |
|---|---|---|
| 5 µm | 20 | 10 |
| 10 µm | 40 | 20 |
| 25 µm | 100 | 50 |

The radius is measured from the outline, not from the centre. It does not include
the radius of the object.

## 7. Touching in an expanded cell layer

`segment.expand_cells` grows nuclei into cells that meet along shared borders. In
such a layer `touching` counts the cells that share a border or a corner, and
`distance` is 0 for every cell that has such a neighbour. The distance then says
little. The informative figures come from a labelled pool, for example the
lymphocytes among the cells, or from the nucleus layer.

For example, with the radius 40 and no class, a cell inside a sheet of expanded
cells has `touching` above 0 and `distance` 0. With `label` `lymphocyte` its
`distance` is the gap from its outline to the nearest lymphocyte's outline.

## 8. Cost

For each selected object the rule runs one R-tree query over the object's bounding
box, grown by `floor(radiusPx) + 1` on every side. The query may leave out an object
whose box only touches the searched box, so the growth is above the radius also when
the radius is a whole number.

A candidate whose bounding box is farther than the radius is dropped without a
polygon computation. For each other candidate the edge distance costs the product of
the two vertex counts.

The rule keeps no memory per object. It runs on one thread, like every object stage.
A radius far larger than the objects makes every object within it a candidate, which
can be thousands for each object. That is allowed and slow. The rule does not cap the
radius. The cancellation token is checked for every object and for every candidate.

## 9. Staleness

The stage record holds the rule and its parameters. The pool is on a staleness edge
in every case: it is the selection's layer, a layer declared with `readsLayer`, or a
class asserted by a stage declared with `dependsOn`. The figures therefore go stale
when the objects are produced again, when the classifier runs again or when a
parameter changes.

The result does not depend on the tile size of the stage that produced the objects,
given the same polygons, because the rule reads no tiles.

## 10. Tests

The tests are in `tests/workspace/test_object_neighbours.cpp` (suite
`ObjectNeighbours`) and `tests/workspace/test_polygon_distance.cpp` (suite
`PolygonDistance`).

| Statement | Tests |
|---|---|
| edge to edge, hand values | `PolygonDistance.SeparatedSquares`, `PolygonDistance.DiagonalCorners`, `ObjectNeighbours.CountsAndDistancesByHand` |
| zero distance | `PolygonDistance.SharedEdgeIsZero`, `SharedVertexIsZero`, `ContainedIsZero`, `CrossingIsZero`, `SpikeThroughASideIsZero`, `ObjectNeighbours.TouchingAlongAnEdgeIsCountedAtDistanceZero` |
| holes, diagonal edges, ring orientation, argument order | `PolygonDistance.InsideAHoleMeasuresToTheHole`, `VertexJustOutsideADiagonalEdge`, `RayThroughAVertex`, `OrientationDoesNotMatter`, `Symmetric` |
| the radius: exact, fractional, huge | `ObjectNeighbours.CountsAndDistancesByHand`, `AFractionalRadiusIsNotRounded`, `ARadiusBeyondAnyCoordinateFindsEveryObject` |
| box within the radius, outline beyond | `ObjectNeighbours.BoxWithinRadiusButOutlineBeyondIsNotCounted`, `PolygonDistance.BoxDistance` |
| never its own neighbour | `ObjectNeighbours.NeverCountsItself` |
| absent distances, units, prefix | `ObjectNeighbours.DistancesAbsentWithoutANeighbour`, `MicrometreTwinsWhenThePixelSizeIsKnown`, `PrefixNamesTheMeasurements` |
| the measured centroid | `PolygonDistance.CentroidOfMatchesMeasurementFinish` |
| another layer | `ObjectNeighbours.AnotherLayerAsThePool`, `AnUndeclaredOrUnknownLayerIsRefusedAtTheGate` |
| a class | `ObjectNeighbours.OnlyTheNamedClassCounts`, `TheSameLabelFromAnotherStageDoesNotCount`, `AClassNobodyHasGivesZeroEverywhere`, `ALabelTheVocabularyDoesNotHoldIsAnEmptyPool` |
| refusals | `ObjectNeighbours.CreateRefusals`, `ClassifierRefusals` |
| completed stages only, cancellation | `ObjectNeighbours.OnlyObjectsOfCompletedStagesAreAskedFor`, `ACancelledTokenStopsTheRun`, `CancellationAmongTheCandidatesStopsTheObject` |
| staleness with the classifier | `ObjectNeighbours.StaleWithTheClassifier` |
| nothing lost by the query and the box test | `ObjectNeighbours.AgreesWithAllPairs` |
| the same figures at two tile sizes | `ObjectNeighbours.IdenticalAtTwoTileSizes` |
| the catalog entry | `ObjectNeighbours.TheCatalogDescribesTheRule` |

## References

- CellProfiler, `MeasureObjectNeighbors` module.
- SDS `06-algorithm.md` §6.11.
- Design: `docs/superpowers/specs/2026-12-31-neighbour-queries-design.md`.
