# Relating objects to regions (`object.relate`)

This document describes how slideio-processor relates the objects of one layer to the
regions of another: which region holds each object, and how far the object is from a
region's boundary.

| | |
|---|---|
| Rule name | `object.relate` |
| Implementation | [src/workspace/rules/relate.cpp](../../src/workspace/rules/relate.cpp) (rule), [src/workspace/rules/detail/region_index.cpp](../../src/workspace/rules/detail/region_index.cpp) (distances), [src/workspace/rules/detail/other_layer.cpp](../../src/workspace/rules/detail/other_layer.cpp) (class filter, parent edge) |
| Public API | `StageDefinition::objectRule` |
| Requirements | UR-SPA-2 |

## 1. Purpose

An invasive-margin analysis asks how many lymphocytes lie within 100 µm of the tumour
edge, inside it or outside it. It needs two things on each cell: the tumour region that
holds the cell, and the signed distance from the cell to the tumour boundary.

A segmentation stage restricted to a layer admits the objects inside its regions, but it
stores no parent edge. Parent edges otherwise come from `segment.expand_cells` and from a
tagging stage with a `Contains` tag. `object.relate` is the general way to attach objects
to regions after the fact, for regions that arrive later or are imported as annotations.
It is CellProfiler's `RelateObjects` with a boundary distance.

An object stage runs the rule over a selection of objects. The rule reads stored
polygons and no pixels. The stage names the regions' layer with `readsLayer`.

## 2. Containment

A region **holds** an object when it contains the object's **anchor pixel**: the pixel at
the vertex with the smallest y, then the smallest x. The centre of that pixel is tested by
the even-odd rule, so a hole is outside. It is the test that a restriction of a
segmentation and the grouping `AggregateQuery::groupByRegionsOf` apply.

Only the anchor decides. A cell that straddles a boundary is inside or outside as its
anchor is. When several regions hold an object, the one with the smallest object id is its
region. Overlapping regions are not refused.

Only regions of complete stages count (`StageVisibility::CompletedOnly`). No filter of the
stage's selection applies to the regions.

## 3. The parent edge

With `assignParent`, which is the default, an object that a region holds gets that region
as its parent. The edge is a real parent edge of the store, so an aggregate query grouped
by parent, the parent columns of the CSV export and a viewer see it.

The regions' layer must be an ancestor of the objects' layer, at any distance. For two
layers that are not related this way, set `assignParent` to false and take the distances
alone.

**The first parent wins.** An object has one parent at most. An object that already has a
parent keeps it, whichever stage asserted it, and still gets all its measurements. A
nucleus that `segment.expand_cells` attached to its cell stays with its cell.

**Re-parenting.** To give an object another parent, first re-run the stage that asserted its
edge in a way that no longer asserts it. Its discard removes the edge. For an
`object.relate` stage that means `assignParent` set to false, or other regions. For
`segment.expand_cells` it means `containsEdges` set to false. Then run the stage that
should set the parent. The staleness graph does not track edges, so nothing marks that
stage stale for you.

The edge of a stage that is not complete, a crashed one for example, is also kept. The
object is not attached again and gets its measurements. An edge that another stage commits
while this stage runs can still fail the run.

## 4. The figures

Each selected object gets these measurements. `<prefix>` is `region` unless the parameter
`prefix` says otherwise.

| Measurement | Unit | Meaning | Asserted |
|---|---|---|---|
| `<prefix>.inside` | dimensionless | 1 when a region holds the object, else 0 | always |
| `<prefix>.distance` | level-0 pixels | signed distance from the outline to the boundary | when a region is found within the cap |
| `<prefix>.centroidDistance` | level-0 pixels | signed distance from the centroid to the same boundary | as `distance` |
| `<prefix>.distance.um` | micrometres | `distance` times the pixel size | as `distance`, when the pixel size is known |
| `<prefix>.centroidDistance.um` | micrometres | `centroidDistance` times the pixel size | as `centroidDistance`, when the pixel size is known |

**The sign** is positive inside and negative outside. Both figures take the sign from the
anchor, the same test as `inside`. A centroid on the other side of the boundary from the
anchor still reports the anchor's side. A distance of 0 is written as 0, never as -0.

**Which boundary.** For an object inside, the boundary is that of its own region, even when
another region's boundary is nearer. For an object outside, it is that of the nearest region,
by the outline's distance. A tie goes to the smaller object id. `centroidDistance` is
measured to the same region, which need not be the region nearest to the centroid.

**The outline's distance** is the smallest distance between the object's outline and the
region's rings, the outer ring and the holes alike. It has no containment test. It is 0
when the outlines touch or cross, so a cell that the boundary cuts has distance 0. An
object in a hole is outside, and its distance is to the hole's edge. The centroid is
area-weighted and not rounded, the same as the measured `centroid.x` and `centroid.y`.

**The cap.** With `maximumDistancePx`, no distance is recorded beyond it, inside or
outside. A distance exactly at the cap is kept. The outline's distance decides for both
figures: with a cap of 10, a cell at distance 10 keeps its centroid distance of 15, and a
cell at distance 20 loses both. The cap does not change `inside` or the parent edge.

An object with an empty geometry gets nothing and counts as skipped. A region with an
empty geometry never counts.

## 5. Which regions count

| Parameters | Regions that count |
|---|---|
| none | every object of the layer `regions` |
| `label` | those whose own label is `label` |
| `label` and `labelledBy` | those that the stage `labelledBy` put in the class `label` |

The filter applies to containment and to distance alike.

**The region's own label** is the one its producer or an import gave it, such as `Tumour`
from the classification of a QuPath GeoJSON file. A label of the same name that a
classifier asserted does not count. A label that no region has, or that the vocabulary
does not hold, is not an error: every object is outside, without a parent and without a
distance.

**A classifier's class.** `labelledBy` names an `object.threshold_classes` stage that the
stage declares with `dependsOn`. `label` is one of that stage's `classes`, compared
exactly. A region counts when **that stage** asserted the class's bin index on it, in the
measurement `class`. The classifier must have classified the regions' layer. A classifier
of another layer leaves every object outside, without an error.

### 5.1 Example: cells at the invasive margin

The layer `tumour` holds imported annotations and is an ancestor of the layer `cells`.
The stage relates every cell to it and keeps distances up to 100 µm. The pixel size of the
slide is 0.25 µm, so the cap is 400 pixels.

```cpp
StageDefinition stage("margin");
stage.selectsObjects(ObjectQuery().layer(cells))
    .readsLayer(tumour)
    .objectRule("object.relate", OperationParameters()
                                     .setString("regions", "tumour")
                                     .setString("prefix", "tumour")
                                     .setDouble("maximumDistancePx", 400.0));
```

Every cell gets `tumour.inside`. A cell within 400 pixels of the boundary also gets
`tumour.distance`, above 0 inside the tumour and below 0 outside.

## 6. Parameters

| Key | Type | Default | Meaning |
|---|---|---|---|
| `regions` | string | required | the name of the regions' layer |
| `label` | string | `""` | the class of the regions that count; empty for every region |
| `labelledBy` | string | `""` | the `object.threshold_classes` stage that asserted the class |
| `classMeasurement` | string | `"class"` | the asserted measurement that holds a region's bin index |
| `prefix` | string | `"region"` | the start of the measurement names; non-empty, no dot at the end |
| `assignParent` | bool | `true` | give an object without a parent the region that holds it |
| `maximumDistancePx` | double | absent | the cap in level-0 pixels; finite and above 0 |

`labelledBy` needs `label`. The refusals are listed in SDS `06-algorithm.md` §6.11.

## 7. The search and its cost

Before the first object, one pass over the regions finds whether any region counts and
the box around those that do. When none counts, no object costs a query.

For each object:

1. **Containment.** One R-tree query for the regions whose boxes meet the anchor pixel.
2. **Inside.** The distance to the boundary of the holding region.
3. **Outside.** A widening search. The object's box grows by 1, 2, 4 pixels and so on
   until the query returns a region that counts. One more query, grown by the nearest
   distance found, then makes the answer exact.

The search stops early in these cases. When the grown box covers the box around the
regions, one pass over the regions is exact. With a cap, the search gives up once it has
looked beyond the cap. Without a cap, after 65536 pixels it reads the whole layer once.

**The region index.** A distance reads the region's segments near the object, not all of
them. The rule lays a uniform grid of square cells over the region. The cell side starts
at the mean segment length and doubles until the grid has no more cells than the region
has segments, and at least 4 cells are allowed. The rule keeps the indices of the last 8
regions. Objects come in store order, so mostly region by region.

Limits of the cost:

- The store decodes a region's whole polygon for every object whose query returns it.
  The index cache saves only the building of the index.
- A query deep inside a large region walks many empty cells. Their number is bounded by
  the number of segments.
- An object with very many vertices whose box spans most of a region's outline
  approaches the cost of all pairs of segments.

The rule runs on one thread, like every object stage. The cancellation token is checked
for every object, for every query of the search and for every candidate region.

## 8. Staleness

The stage record holds the rule and its parameters. The stage reads the objects' layer
and the regions' layer, and depends on a classifier with `dependsOn`. It goes stale when
the objects or the regions are produced again, when the classifier runs again or when a
parameter changes. A re-run discards the stage's measurements and parent edges first, and
asserts them anew.

With `assignParent` the objects' layer descends from the regions' layer in the hierarchy.
When the regions are produced again, the stage that wrote the objects is therefore stale
too. `object.relate` runs again only after that stage has.

The result does not depend on the tile size of the stage that produced the objects, given
the same polygons, because the rule reads no tiles.

## 9. Tests

The tests are in `tests/workspace/test_object_relate.cpp` (suite `ObjectRelate`) and
`tests/workspace/test_region_index.cpp` (suite `RegionIndex`).

| Statement | Tests |
|---|---|
| hand values: both figures, holes, straddling cells | `ObjectRelate.CountsAndDistancesByHand`, `TheAnchorsSideGivesTheSign` |
| the nearest region, ties, far regions | `ObjectRelate.TheFirstRegionTheSearchMeetsNeedNotBeTheNearest`, `OfTwoRegionsEquallyNearTheSmallerIdMeasures`, `ARegionBeyondTheWidestSearchIsFound` |
| overlapping regions | `ObjectRelate.OfOverlappingRegionsTheSmallestIdHolds` |
| the cap, units, prefix | `ObjectRelate.TheCapDropsFarDistancesOnBothSides`, `MicrometreTwinsWhenThePixelSizeIsKnown`, `PrefixNamesTheMeasurements` |
| the parent edge | `ObjectRelate.AssignParentFalseWritesNoEdge`, `ARegionLayerFurtherUpCanBeTheParent` |
| the first parent wins | `ObjectRelate.AParentOfACompleteStageStays`, `AnEarlierParentSurvives`, `AnEdgeOfAnUnfinishedStageStaysAndCostsNoOtherEdge`, `AnUnfinishedEdgeOfAnotherCellIsNotTheCellsOwn` |
| the class filters | `ObjectRelate.TheRegionsOwnLabelCounts`, `TheRegionsOwnLabelAndAnAssertedOneAreToldApart`, `OnlyRegionsOfTheClassifiersClassCount`, `ALabelNobodyHasGivesOutsideEverywhere` |
| no region, no query | `ObjectRelate.AnEmptyRegionsLayerGivesOutsideEverywhere`, `WithoutARegionToFindNoObjectCostsAQuery` |
| refusals | `ObjectRelate.Refusals`, `ClassifierRefusals` |
| staleness, re-run | `ObjectRelate.StaleWithTheRegionsProducerAndRerunReplacesTheEdges`, `StaleWithTheClassifier` |
| cancellation | `ObjectRelate.ACancelledTokenStopsTheRun`, `CancellationAmongTheCandidatesStopsTheObject` |
| nothing lost by the search and the index | `ObjectRelate.AgreesWithBruteForce`, `RegionIndex.AgreesWithBruteForceOnRandomPolygons` |
| the index: holes, touching, outside the box, size | `RegionIndex.AHoleRingCounts`, `TouchingAndCrossingGiveZero`, `OutlineOutsideTheBox`, `AThousandQueriesAgainstAHundredThousandSegmentsFinishFast` |
| the same figures at two tile sizes | `ObjectRelate.IdenticalAtTwoTileSizes` |
| the catalog entry | `ObjectRelate.TheCatalogDescribesTheRule` |

## References

- CellProfiler, `RelateObjects` module.
- SDS `06-algorithm.md` §6.11.
- Design: `docs/superpowers/specs/2026-12-31-region-relation-design.md`.
