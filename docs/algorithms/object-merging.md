# Merging objects (`segment.refine_objects`)

This document describes how slideio-processor joins the fragments of one object, or
objects that lie close together, into one object, and how it segments such a group
again.

| | |
|---|---|
| Operation name | `segment.refine_objects`, the action key `mergeDistancePx` |
| Implementation | [src/algorithm/detail/refine_merge.cpp](../../src/algorithm/detail/refine_merge.cpp) (gap, path, bridge), [src/algorithm/segment/detail/refine_groups.cpp](../../src/algorithm/segment/detail/refine_groups.cpp) (grouping), [src/algorithm/segment/refine_objects.cpp](../../src/algorithm/segment/refine_objects.cpp) (operation) |
| Public API | `RefineAction::mergeDistancePx`, `RefineAction::minimumBridgeIntensityFraction` |
| Requirements | UR-SEG-18 |

## 1. Purpose

A segmentation leaves two kinds of fault that selection and splitting cannot mend. A
threshold cuts one nucleus into fragments that touch, or that a thin gap of background
separates. A watershed draws its lines where the surface is flat, so the pieces of a
clump are wrong even though their count is right. Joining the raw objects into a group,
and treating the group as one object, mends both. It is CellProfiler's
`SplitOrMergeObjects`.

Merging is a setting of an action of the refinement. The action's query selects the
objects that may merge. An object the query does not select never joins a group. The
first action whose selection names an object owns it.

## 2. The gap

The gap between two objects is the fewest background pixels that a path between them
crosses, moving only horizontally and vertically.

| Two objects | Gap |
|---|---|
| share a pixel side (touching) | 0 |
| meet only at a corner | 1 |
| have one straight background pixel between them | 1 |
| have one diagonal background pixel between them | 3 |

`mergeDistancePx` is the largest gap that merges, in pixels of the run's level. At 0 only
touching objects merge. A user who thinks in straight-line distance sets a slightly
larger value.

## 3. When two objects are related

Two objects that an action owns are related when all of these hold:

- **The gap** is at most `mergeDistancePx`.
- **The path is clear.** The path is the digital line between the two nearest pixels.
  Each of its pixels must be background that is nearer to one of the two objects than
  to any third one. A third object on or near the path keeps the two apart, even when
  another way round exists.
- **The path is not dark**, when `minimumBridgeIntensityFraction` is above 0. The lowest
  sample of the first input plane along the path must be at least that fraction of the
  mean sample of each object within 2 pixels of the path; the smaller of the two means
  decides. A value above 0 needs a `mergeDistancePx` of 1 or more; 0 switches the test
  off.

Groups are transitive. If A is related to B and B to C, all three form one group.

## 4. The bridge

Objects related across a gap are joined by a bridge of background pixels: the path, and
the pixels around it that are nearest to one of the two objects and lie about as close to
both as the nearest pair is apart. Only the part of it connected to the path or to the
objects is filled. Nothing else is filled: a notch in a single object stays open. Two
objects that touch need no bridge. Where two objects meet at a corner, both pixels beside
the corner are filled. Bridges of different groups never share a pixel.

The group's pixels and bridges together are its mask. Every later step works on the mask
as it would on a single object. The mask is one connected region, with one exception. A
raw layer segmented at a finer level than the run's can hold an object that falls into
several 4-connected parts at the run's level. Such a member keeps its parts, so its group
can leave as several objects, each linked to the same source objects.

For merge distances up to 2046 the bridge is exact. Above that its rim may differ by a
pixel, identically at every tile size.

## 5. The two workflows

### 5.1 Merge only

An action with a `mergeDistancePx` and no chain emits each group whole. A group of one
object passes through unchanged. Without `mergeDistancePx` an empty chain still removes
the selected object.

```cpp
RefineAction action;
action.select("fragments").mergeDistancePx(0);
```

Here `fragments` is the binding of a query that selects, say, small objects. Selected
objects that touch become one object each.

### 5.2 Merge, then split again

An action with a chain runs the chain on the group's mask. Merging touching objects with
`mergeDistancePx` 0 and then splitting by a distance-transform watershed with the neck
test redraws the borders inside a clump from the whole clump.

```cpp
action.select("clumps")
    .mergeDistancePx(0)
    .addOperation("pixel.distance_weight", distanceParameters)
    .addOperation("segment.watershed", watershedParameters)
    .maximumNeckRatio(0.85);
```

The chain's pieces are emitted as the refinement emits them for one object. A split that
fails the neck test keeps the whole group as one object. A chain that labels nothing
removes the group.

### 5.3 Links to the sources

Every result carries a derived-from edge to every raw object it came from. A merged
object has one edge per member. A piece has an edge to each member it shares a pixel
with. A piece that lies in a bridge alone has an edge to every member.

## 6. Size limit

A group whose mask is wider or higher than `maximumObjectSizePx`, or that would need
pixels beyond the tile's context to be judged, is oversize. `oversizeObjects` then keeps
each member as it was, drops them all, or fails the run. The members can each fit while
their group does not. The declared size is what makes the result the same at every tile
size.

## 7. The counts

The run reports how many raw objects disappeared into merged ones: members less one for
each group of two or more that is not oversize, also when a chain then removes the group.
It is `Pipeline::mergedObjectCount()`, `StageRunner::mergedObjects()` and
`SlideRunResult::stageMergedObjects()`.

The other three counts treat a group as follows. Removed and kept-whole count a group
once. Oversize counts every member.

One limit applies to the oversize count. When the raw layer was segmented at a finer level
than the run's, an oversize object can be missed by this count at some tile sizes. The
objects themselves and the other counts do not change with the tile size.

## 8. What is not covered

- **Unselected neighbours** never join a group, and one lying between two selected
  objects keeps them apart.
- **Merging per parent region**, as CellProfiler's per-parent merge does, is not offered.
- **Absorbing** objects of a second selection into a neighbour is not offered. Select
  both, merge the touching ones and split them again.
- **Merging across layers or stages** is not offered.

## 9. Tests

The tests are in `tests/algorithm/test_refine_merge.cpp` (suite `RefineMerge`),
`tests/algorithm/test_refine_objects.cpp` (suite `RefineObjects`),
`tests/algorithm/test_working_set_segment.cpp` (suite `WorkingSetSegment`),
`tests/workspace/test_refine_stage.cpp` (suite `WorkspaceRefine`) and
`tests/run/test_slide_run.cpp` (suite `SlideRun`).

| Statement | Tests |
|---|---|
| the gap and the path | `RefineMerge.GapCountsFourConnectedBackground`, `PathIsBresenhamHorizontalFirst` |
| a clear path, a dark path | `RefineMerge.PathVerdicts`, `ContinuityUsesTheShoulders`, `RefineObjects.UnselectedNeighbourNeverJoins`, `ContinuityKeepsADarkGapApart` |
| the bridge and the groups | `RefineMerge.BridgeIsPathPlusRestrictedLens`, `GroupsAreTransitiveOverCandidates`, `RefineObjects.UnifyWithinDistanceBridgesTheGap`, `CornerContactIsGapOne` |
| the outcomes and edges | `RefineObjects.MergeTouchingEmitsOneObjectWithEveryEdge`, `GroupOfOneInAMergingActionPassesThrough`, `MergeThenSplitRedrawsTheClump`, `PieceInABridgeTakesTheWholeGroup`, `FirstOwningActionWins` |
| the size limit and the count | `RefineObjects.GroupOversizePolicies`, `MergedCountIsMembersMinusGroups` |
| the same result at three tile sizes | `RefineObjects.MergeTilingInvariantAtThreeSizes`, `MergeAndSplitTilingInvariantAtThreeSizes`, `MergeWithContinuityTilingInvariantAtThreeSizes`, `RestrictionAdmitsAGroupWhereItsFirstPixelIs`, `MergeTilingInvariantWhenRawLayerIsFiner` |
| the count and the links in a stored run | `WorkspaceRefine.MergingStageLinksEveryMemberAndStoresTheCount`, `SlideRun.ReportsMergedObjectsPerStage` |
| the working set | `WorkingSetSegment.RefineObjectsMergeBoundedOnPairs`, `RefineObjectsMergeBoundedOnAdversarialInputs`, `RefineObjectsMergeSplitBoundedOnPairs`, `RefineObjectsMergeSplitBoundedOnTouchingBlocks`, `RefineObjectsMergeSplitBoundedOnSpacedBlocks` |

## References

- CellProfiler, `SplitOrMergeObjects` module.
- SDS `06-algorithm.md` §6.7.
- Design: `docs/superpowers/specs/2026-12-31-object-merging-design.md`.
