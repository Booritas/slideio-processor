# Object merging in `segment.refine_objects`: touching objects joined, objects within a distance unified, groups re-split

Roadmap `docs/roadmap-mcp.md` item 2.3. Builds on the refinement design
`2026-12-10-object-refinement-design.md`, whose §10 named merging as the
follow-up, and on the refusal recorded in SDS `06-algorithm.md` §6.10
("Not in v1: merging objects"). Requirements 0.36; the v1 catalog stays at
thirty-six operations.

## 1. Intent

A segmentation leaves two kinds of fault that selection and splitting cannot
mend: one nucleus cut into fragments by a threshold (the fragments touch, or a
thin gap of background lies between them), and a watershed that drew its lines
where the surface was flat, so that the pieces of a clump are wrong even though
their count is right. Both are mended by joining raw objects into a group and
treating the group as the unit: emitted whole, the group is the merged object;
given a chain, the group is re-split from scratch by the watershed, which sees
the whole clump instead of the fragments.

This is CellProfiler's SplitOrMergeObjects: merge touching objects, unify
objects within a distance, split by watershed. In this library it is a setting
of an action of `segment.refine_objects`, because the refinement already has
the pieces this needs: a query-selected set of raw objects whole in every
tile's context, a per-object block the chain evaluates on, join keys every
tile computes alike, and provenance to the raw objects.

Why now: 2.1 and 2.2 added the spatial relations; 2.3 is the last phase 2 item
that changes objects rather than describing them, and the bindings' nucleus
example has carried a known over-segmentation at every threshold since the
refinement shipped.

## 2. Goals, non-goals, anti-goals

**Goals**

- An action of `segment.refine_objects` may **merge**: the raw objects its
  selection names are grouped by a pixel relation, **touching** (the merge
  distance 0) or **within a distance** (the gap between the nearest pixels at
  most the merge distance), transitively, and the group replaces the single
  object as what the action works on. With no chain the group is emitted as
  one object; with a chain the chain runs on the group's pixels and the pieces
  are what the chain segments, as today for one object.
- Who may merge is decided by the stored facts the selection query evaluates,
  not by a rule inside the operation: an unselected raw object never joins a
  group, and the first action whose selection names an object owns it.
- The merged object is connected: two members with a gap between them are
  joined by a **bridge** of background pixels on the near-shortest paths
  between them, and nothing else is filled.
- Every emitted object carries a derived-from edge to **every** raw object it
  derives from: the provenance tag becomes a list.
- Identical results at every tile size, by the argument the refinement
  already makes, with the halo grown by the merge distance.
- An optional **continuity** criterion: two objects within the distance are
  joined only when the first input plane along the straight path between them
  stays above a fraction of the objects' own means, so a gap of pale
  background keeps two nuclei apart while a threshold's nick in one nucleus
  closes.

**Non-goals**

- Merging children of one parent (CellProfiler's per-parent merge). A parent
  region is usually far wider than `maximumObjectSizePx`, so the group would
  be oversize by construction; it wants an object-driven path (refinement
  design §4, approach 3). Recorded as a follow-up.
- A second selection of objects that may be absorbed without propagating
  (a fragment joining the whole nucleus beside it). The item's own workflow
  covers the case: select both, merge touching, re-split by the chain with
  the neck test. A `mergeWith` selection can be added later without undoing
  anything here.
- Merging objects of two different layers, or across stages.
- Filling concavities: a notch in a single object is not a gap between two
  objects and stays open.

**Anti-goals**

- A result that depends on the tiling, on which tile sees a group first, or
  on the order raw objects were stored.
- A bridge pixel claimed by two groups, or a merged object that comes out in
  two parts.
- A merge that an unselected neighbour decides.

## 3. Approaches considered

1. **Merging as a setting of an action (chosen).** Each action may carry a
   merge distance; its selection is the set that may merge; the group is the
   unit the action's chain works on. Falls out of the rule the owner approved
   on 2026-12-31 (groups form only among the objects the action's selection
   names) and keeps every existing action unchanged: an action without a
   merge distance behaves exactly as before, including "no chain removes".
2. **Merging as a setting of the operation.** One distance and one merge
   selection; groups form first, then actions apply to groups and single
   objects alike. Simpler to spell, but a group whose members fall under
   different actions needs a tie rule, and the criterion cannot differ
   between fragments and clumps. Rejected by the owner on 2026-12-31.
3. **A separate operation, `segment.merge_objects`.** Ruled out by the
   roadmap's "in refine-objects" and by losing merge-then-split in one pass
   and one lineage hop.
4. **Merging as a workspace rule over the store.** An object rule can
   measure and assert edges but cannot produce objects (SDS 06 §6.11), and
   the store holds outlines, not pixels, so a re-split would be impossible.

## 4. Definitions

All geometry is on the run's level, in level pixels, inside one tile's
halo'd context; the raw objects are read from the anchor raster as today
(refinement design §6.3).

**Gap.** The gap between two raw objects X and Y is the fewest background
pixels a 4-connected path from a pixel of X to a pixel of Y must cross: for
the pixel pair with the smallest Manhattan distance |Δx| + |Δy|, the gap is
|Δx| + |Δy| − 1. Two 4-adjacent pixels have gap 0: **touching** is
4-adjacency, the connectivity of everything this operation does (its layer
is 4-connected, its pieces and its tracer are 4-connected). Two pixels that
meet only at a corner have gap 1, one straight background pixel between two
objects is gap 1, one diagonal background pixel (centres offset by (2, 2)) is
gap 3. The gap counts the pixels a bridge must fill, which is why the merge
distance is measured in it rather than in `object.neighbours`' Euclidean
outline distance (a call after the builder check, §11).

**Nearest pair.** The pair of pixel centres (x ∈ X, y ∈ Y) at the smallest
Manhattan distance, X being the member with the smaller anchor; ties broken
by the row-major smaller x, then y.

**Path.** The 4-connected digital segment from x to y (Bresenham, each
diagonal step split into a horizontal step then a vertical one), without its
two end pixels; it has exactly gap pixels. A touching pair has an empty path.

**Shoulders.** The pixels of X within Chebyshev distance 2 of a path pixel,
and likewise Y's: each has at least its end pixel there.

**Related.** X ~ Y for an action with merge distance *d* when all hold:

1. both are named by the action's selection and owned by it (no earlier
   action's selection names them);
2. gap(X, Y) ≤ *d*;
3. **unobstructed**: every path pixel is background (anchor −1) whose nearest
   raw object, by Euclidean centre distance with ties to the smaller anchor,
   is X or Y;
4. **continuous**, when the action's `minimumBridgeIntensityFraction` *f* is
   above 0 and the path is not empty: the minimum of input plane 0 over the
   path pixels is at least *f* × the smaller of the two shoulder means of
   plane 0. The shoulders, not the objects' whole means: a whole mean would
   read pixels up to 2*S* away and break the tile argument of §6.

A pair that fails item 3 for its one path is unrelated even if another
background route exists: the path is fixed by the nearest pair, so every tile
decides alike and the rule stays local.

**Bridge.** For every related pair (X, Y) of a group with gap above 0: the
path pixels, together with the **lens**, the background pixels p whose
nearest raw object is X or Y (ties to the smaller anchor) with
dX(p) + dY(p) ≤ g + 1, where dX, dY are exact Euclidean distances from p's
centre to the nearest centre of X and Y and g is the nearest pair's
Euclidean centre distance, **restricted to the lens pixels 4-connected to
the path or to a member's pixel through lens or path pixels**: a lens pixel
cut off from them (the lens runs along the whole facing boundary and can hold
a pixel whose four neighbours are outside it) is not filled. The path makes
the bridge connected; the restriction keeps it in one piece; the
nearest-object condition makes bridges of different groups disjoint. A
touching pair has no bridge.

**Mask.** A group's mask is the union of its members' pixels and its bridges.
Everything the refinement does to "the object" is done to the mask: the
bounding box, the oversize test, the block, the chain, the pieces, the
absorption, the neck test (the distance transform is the mask's), the join
keys, the counts.

## 5. The operation, amended

### 5.1 Action keys

Two keys join `select`, `operations`, `minimumPieceAreaPx` and
`maximumNeckRatio`:

| Action key | Type | Default | Range and meaning |
|---|---|---|---|
| `mergeDistancePx` | int | absent | absent (or −1, which spells it): no merging; 0 to `maximumObjectSizePx`: the action merges the objects its selection names, touching (0) or with a gap of at most this many level pixels |
| `minimumBridgeIntensityFraction` | double | 0 | 0 to 1, only with `mergeDistancePx` 1 or more: the continuity criterion of §4; 0 switches it off |

`RefineAction` gains `mergeDistancePx(int32_t)` and
`minimumBridgeIntensityFraction(double)`; the factory spells both into the
`actions` JSON when set, `mergeDistancePx` as itself and the fraction only
when above 0, so by-name and typed creation agree and an action without
merging round-trips unchanged. Refusals, `InvalidArgumentError` naming
`actions` and the action's index: a distance below −1 or above
`maximumObjectSizePx`; a fraction outside 0 to 1; a fraction above 0 with
the distance absent or 0 (nothing to test: a touching pair has no path).
These checks live where the action keys are checked today, in the factory's
action check (`checkAction`, which is given `maximumObjectSizePx` for the
purpose); the operation has no `validate()` of its own, and the raster and
input checks stay in `apply()`.

### 5.2 Outcome of a merging action

| Action | Group | Outcome |
|---|---|---|
| no chain | one member | emitted unchanged (not removed: in a merging action an empty chain means "emit the group whole") |
| no chain | several | the mask emitted as one object, the merged object |
| chain | any | the chain evaluates on the mask's block; the pieces, absorption, neck test and outcomes are the refinement's (design §6.3 steps 3 to 6), with the mask in place of the object; `Whole` emits the mask as one object |

The removal of an object by an empty chain stays what it is for an action
without `mergeDistancePx`.

### 5.3 What one tile does, amended

Step 1 of refinement design §6.3 (extent) and step 2 (select) swap roles
and a grouping step joins them:

1. **Select and own.** For each raw object with a pixel in the context, the
   first action whose selection holds the object's anchor at any of its
   pixels owns it; no action, none. (Today's `actionOf`, applied to every
   object, not only those in the tile rect, because a group may reach
   objects whose pixels are outside the tile.)
2. **Group.** For each merging action, in order, the relation ~ of §4 over
   the objects it owns, by union-find; each component is a group. A
   non-merging action's objects are groups of one. Only groups with at least
   one pixel in the tile rect go on; the others served to decide the groups.
3. **Extent.** A group is **oversize** when any pixel of its mask lies on the
   context's border inside the level, or the mask's bounding box exceeds the
   size in width or height, or, during grouping, a relation test (the
   obstruction, nearest-object and shoulder tests of §4) or the bridge's
   nearest-object test would have read a pixel beyond the context. By `oversizeObjects`: Keep emits each member
   unchanged under its raw-anchor key with bit 62 set (today's oversize
   emission, member by member: no tile holds the group whole), Drop emits
   nothing, Fail throws naming the first member's anchor and the mask's box.
4. **Block, pieces, outcome, emit** as design §6.3 steps 3 to 6 with the
   mask in place of the object. The join key of a merged object or a piece is
   the packed level-0 corner of the **mask's** first pixel in row-major
   order; bridge pixels count, and a bridge pixel belongs to exactly one
   group (§4), so keys stay distinct. Only the tile rect's pixels are
   traced.

A raw object whose rasterisation has several 4-connected parts is one member;
its parts are in the mask as they are in the object today.

### 5.4 Provenance

The tag of an emitted region becomes a **list of packed anchors**, sorted
and without duplicates, where today it is one anchor or −1:

- a piece: the anchors of the members whose pixels it shares; a piece
  sharing no member's pixel (it lies in a bridge) takes the whole group's
  anchors, so no emitted object is untagged while its group is;
- a merged object emitted whole, or a group kept `Whole`: every member's
  anchor;
- an object of a non-merging action, or passed through: its own anchor, as
  today.

The run asserts one derived-from edge per anchor of the list. Fragments of one
seam-merged object must carry the same list; a difference is the
`InternalError` the merger already throws for disagreeing tags, now comparing
lists.

### 5.5 Counts

A fourth count beside removed, kept-whole and oversize:
`OperationContext::countMergedObjects(n)`, the number of raw objects that
disappeared into groups: Σ (members − 1) over groups of two or more that
were not oversize, counted once by the tile that admits the mask's first
pixel (`admitsAnchor`, as the other counts), so the total is tile-invariant.
`Pipeline::mergedObjectCount()`, `StageRunner` and `SlideRunResult` expose it
beside the three. The three existing counts over a group: removed and
kept-whole count one per group (at the mask's first pixel), oversize counts
one per member at its raw anchor, as today, since no tile need hold an
oversize group whole. The bindings' example arithmetic becomes
added = refined − (raw − removed − merged).

### 5.6 Halo, memory, validation

When no action merges the halo stays *S* + *h* (the tests pin it). When one
does, it becomes *S* + 2*D* + 4 + *h*, with *S* = `maximumObjectSizePx`, *D*
the largest `mergeDistancePx` over the merging actions and *h* the largest
action chain's halo. Why 2*D* + 4 (§6 argues it): a bridge pixel lies within
*D* + 2 of a member's centre, and the nearest-object test around it looks
another *D* + 2 out.

Per-tile scratch grows by, for one group at a time: two exact distance
transforms as float over the mask's block (*S* + 2)², the union-find and
per-object tables (16 bytes per raw object in the context, bounded by the
context's pixel count), and the pair search's candidate list. Declared by the
factory in `workingSetBytesPerTile()`, measured by the meter as the other
figures are, and recorded in SDS 06 §6.2's table.

The refusals of §5.1 join the factory's checks; `apply()`'s checks are unchanged.

## 6. Why it is exact at any tile size

The refinement's argument (design §6.5) is about a raw object; here it is
about a group's mask, and the step to re-establish is that **every tile
computes the same groups** from its context.

Let a group's mask have bounding box at most *S* and let one of its pixels
lie in a tile's rect. Every member pixel is within Chebyshev *S* − 1 of that
pixel. A path pixel lies within the bounding box of its pair; the obstruction
test around it reads the raw objects within its nearest-object distance,
which is at most the distance to X or Y, at most *D* + 1 (the path's pixels
are at Manhattan distance at most *D* from an end pixel); the shoulders are
within 2 of a path pixel. A lens pixel p has dX(p) + dY(p) ≤ g + 1 ≤ *D* + 3
(g, the Euclidean distance of the nearest pair, is at most its Manhattan
distance, which is the gap + 1), so p lies within *D* + 2 of a member's
centre, and the nearest-object test around p reads within another *D* + 2.
So every pixel any test reads is within *S* − 1 + 2*D* + 4 of the tile pixel,
inside a halo of *S* + 2*D* + 4 + *h* clear of the border. Every raw object
within *D* of a member has a pixel in the context, so no member is missed, no
outside object is missed by an obstruction test, and the relation, the
groups, the bridges, the mask and the chain's block are functions of the
same pixels in every such tile.

Let instead the true group's mask exceed *S*, or reach the border of some
tile's context. A tile that holds the whole mask sees its box exceed *S*. A
tile that does not holds a member cut by the border (a member within gap *D* of a
visible member has a pixel within Manhattan *D* + 1 of it, hence inside the context,
and a member not wholly inside lies on the border), or a test that reads
beyond the border, and both are oversize by §5.3 step 3. So every tile calls
the group oversize, and under Keep every tile emits the members it holds
under their raw-anchor keys, which the merger assembles as it assembles any
oversize object today.

Bridges of different groups are disjoint because a background pixel's
nearest raw object is one object (ties to the smaller anchor), so no pixel is
marked twice and the first-pixel keys are distinct. The merged mask is
4-connected because each related pair's path is in the bridge, the path is
4-connected and unobstructed by definition of ~, and every other bridge pixel
is 4-connected to the path or a member through the bridge; so the tracer,
which is 4-connected, emits the mask as one region, and a corner-only
contact, gap 1, gets its corner pixel filled rather than leaving two parts.

The remaining hazards are the refinement's: ties at the meeting of watershed
basins, settled by the flood's fixed order, and the tiling-invariance suite
as the evidence.

## 7. Framework changes

- **Provenance lists.** `OperationContext::emitObject(record, provenance)`
  and the six-argument `emitSeamFragment` take a `ProvenanceTags` value (a
  sorted, duplicate-free list of packed anchors; one tag allocates nothing;
  −1 or an empty list means none) where they took `int64_t`;
  `ObjectSink::emitTagged`/`emitTaggedOwned`, `SeamMerger`'s components and
  fragments, `ObjectFinishContext::provenance`, the finishing sink's buffer
  (one (stored id, anchor) pair per anchor) and `Pipeline::runInto`'s edge
  assertion follow. `detail::emitRegions` takes the lists per region. The
  single-tag spellings stay as convenience overloads so no other producer
  changes. `Operation`'s vtable does not change; `ObjectSink`'s does (no
  published binaries, as before), so the test sinks that override it
  (`tests/algorithm/support/harness.cpp`, `tests/pipeline/test_object_finishing.cpp`)
  are edited with it while the watershed and expand-cells test bodies stay.
  A producer that admits at the tag (`admitAtTag`: its edge is not
  derived-from; `SeamMerger::emit` and `TileObjectFilter` unpack the tag's
  anchor to judge admission) must carry exactly one tag; a list of several on
  such a producer is an `InternalError` naming the producer. The storage's
  `derived_from` table already accepts several sources per object, so the
  store format does not change.
- **The count.** `OperationContext::countMergedObjects`, the per-run total
  through `Pipeline`, `StageRunner`, `SlideRunResult`, beside the three
  refinement counts and the dropped pixels.

## 8. Verification

New and amended tests, all under `tests/algorithm/test_refine_objects.cpp`
and the pipeline tests, synthetic rasters with hand-computed answers:

- **Relation.** Touching by an edge is gap 0 and merges at distance 0; a
  corner-only contact and one straight background pixel are gap 1, merge at
  distance 1 and not at 0, and the corner contact's merged object is one
  4-connected region with the corner pixel filled; one diagonal background
  pixel is gap 3; a third raw object on the path obstructs; a background
  pixel on the path nearer to an unselected object obstructs; the continuity
  fraction keeps two discs apart over a dark gap and joins them over a bright
  one, judged against the shoulders; an unselected object touching two
  selected ones never joins and never bridges them.
- **Bridge.** Two discs at gap 3 merge into one 4-connected object whose
  pixel count is the two discs plus the path plus the lens; a lens pixel not
  4-connected to the path or a member is left out (the reviewer's case: a
  pixel whose four neighbours are outside the lens); a disc's notch is not
  filled; two pairs whose lenses would overlap get disjoint bridges, decided
  by the nearest object.
- **Outcomes.** Merge-only emits one object with both anchors as derived-from
  edges and the mask's first pixel as its key; a group of one in a merging
  action with no chain passes through; merge touching then watershed with the
  neck test re-splits a two-disc clump into the two discs, each with one edge
  to the raw object it shares pixels with, and a piece lying in a bridge
  carries the whole group's edges; the first action owning an object wins
  over a later merging action; each `oversizeObjects` policy on a group whose
  mask exceeds the size while every member fits; the merged count equals
  members minus groups and is identical at three tile sizes.
- **Tiling.** The suite's three-size comparison against the whole-image
  reference, with groups whose members lie in different tiles, a bridge
  crossing a seam, a group whose mask touches a context border at one size
  only (oversize at every size), the raw layer segmented at a finer level,
  and a restriction admitting part of a group.
- **Framework.** Seam fragments with different lists throw `InternalError`
  naming the key; one edge per anchor is asserted and
  `provenanceEdgeCount()` counts them; a single-tag producer is unchanged
  (the existing watershed and expand-cells edge tests pass with their bodies
  untouched); the halo is *S* + *h* when no action merges.
- **Memory.** The meter's figures for the new scratch, recorded in SDS 06
  §6.2.

## 9. Documentation and traceability

- `docs/requirements.md`: **UR-SEG-18 (Should)**, merging of the objects of
  a layer selected by query, touching or within a distance, into one object
  or re-split by a chain, identical at three tile sizes, every result linked
  to every source by derived-from; "Changes in 0.36"; UR-SEG-11's note "A
  merge of two objects into one is not part of this requirement" points to
  UR-SEG-18; the catalog closure entry: still thirty-six operations.
- SDS `06-algorithm.md`: §6.2 action table and memory figures; §6.7
  `segment.refine_objects` (the group, the relation, the bridge, the key,
  the count); §6.10 "Not in v1: merging objects" becomes "Merging objects,
  since 0.36" and says what is still out (per-parent, a second selection).
  SDS `05-pipeline.md` §5.1 (the tag in the operation contract), §5.5 (the
  edges asserted and the count) and §5.7 (the merger's agreement rule).
- `docs/algorithms/object-merging.md`: the relation, the bridge and the two
  workflows (merge-only; merge touching then re-split) for users.
- `docs/traceability.md`: rows for UR-SEG-18; `docs/roadmap-mcp.md` row 2.3
  done, and rows 2.1 and 2.2 say the bindings are shipped (they still say
  "bindings follow").
- README: nothing; it has no refinement section.

## 10. Follow-ups, named

- **Bindings.** `RefineAction(merge_distance_px=..., minimum_bridge_intensity_fraction=...)`,
  `SlideRunResult.merged_objects`, the example's `--merge` (merge touching
  raw nuclei then re-split with the neck test) and its summary arithmetic,
  manual and README; the pin bump. A plan of its own after the library
  merges, as for 2.1 and 2.2.
- **Per-parent merging** and a **`mergeWith` selection** (one-hop
  absorption), both named in §2.
- **`ExportSpec` parent switch** (from 2.2) is unrelated but still open.

## 11. Calls made after the builder check

A fresh reviewer read the design against the code and asked four questions;
each was settled here rather than brought to the owner, because none changes
what gets built, only how it is defined. Listed so the owner can check them:

1. **The gap is counted in 4-connected background pixels** (Manhattan),
   not in `object.neighbours`' Euclidean outline distance. The reviewer
   showed two faults with the Euclidean form: a corner-only contact had gap 0
   and no bridge, so the 4-connected tracer would have emitted the "merged"
   object in two parts; and one diagonal background pixel was gap √2 while
   the text and the tests called it 1. In the 4-connected count a corner
   contact is gap 1 and gets its corner pixel filled, and every statement
   agrees. Cost: a user thinking in Euclidean terms sets a slightly larger
   distance (a diagonal one-pixel gap is 3, not 1); the manual says so.
2. **The continuity criterion compares against the shoulders**, the
   objects' pixels within 2 of the path, not their whole means. A whole mean
   reads pixels up to 2*S* from the tile and would break the tile argument.
3. **The lens is restricted to its pixels 4-connected to the path or a
   member.** The reviewer built a case with a stray lens pixel that would
   have been stored as a one-pixel object.
4. **The halo formula applies only when an action merges**; otherwise it
   stays *S* + *h*, as the tests pin. The reviewer also had the refusals
   placed in the factory's action check (the operation has no `validate()`),
   the `admitAtTag` producers required to carry one tag, and the counts over
   a group fixed as §5.5 now says.

## 12. Left to the builder

- The pair search inside a context (bucketing by bounding boxes grown by
  *D* + 1, or scanning each owned object's grown box in the object map), the
  nearest-pair search and the exact distance transforms' layout; the
  definitions of §4 bind, the method does not.
- The `ProvenanceTags` representation, provided one tag allocates nothing
  and the merger's comparison is by value.
- Test raster layouts, provided each named case of §8 is covered and the
  three-size comparison includes the seam-crossing bridge.

## 13. As built

What the implementation settled, where the sections above are silent or differ.

- **`ProvenanceTags`** (`src/pipeline/detail/provenance_tags.hpp`) holds one tag in
  an `int64_t` and two or more in a sorted vector, so one tag allocates nothing;
  equality is by value.
- **Sinks and refusals.** The list forms of `ObjectSink` degrade by default: no tag
  to `emitKept` or `emitOwned`, one to the single-tag form, two or more to
  `emitKept` or `emitOwned` with the tags dropped. The tile filter and the seam
  merger refuse an admit-at-tag producer with two or more tags. `emitRegions` has a
  list overload.
- **Bridge.** A corner contact fills both corner pixels. The lens is exact for merge
  distances up to 2046; above that its rim may differ by a pixel, identically at
  every tiling. No bridge is marked when the two objects' boxes together exceed *S*
  or a member is on the context's border, the group being oversize anyway.
- **Continuity.** The test compares against the shoulder means of §4, not the
  objects' whole means as §2's goal words it.
- **Members in parts.** A member with several 4-connected parts at the run's level keeps
  them (§5.3), so its group can leave as several objects carrying the same tag list.
- **Counts.** The merged count is taken at the mask's first pixel also when a chain
  then removes the group.
- **Halo.** *S* + *h* without merging, *S* + 2*D* + 4 + *h* with it.
- **Memory.** Per tile, when *D* is above 0, (*S* + 2*D* + 4)² × 49 bytes are added.
  The per-pixel figure stays 328, with 287, 425 (`PlaneMean`) and 100 (every object
  removed) measured on non-merging inputs, previously 285, 422 and 95. The per-tile
  declaration is as little as 1.4 times the measured peak, when every pixel is an
  object of one group, and 7 to 39 times on merge-and-split inputs, whose slack is the chain's
  block. SDS 06 §6.2 records the figures.
- **Known limit, predating merging.** With a raw layer finer than the run's level, a
  raw object's anchor pixel need not be one of its run-level pixels, and the
  oversize count of such a member can be missed at a tile size whose seam separates
  the two. The other three counts are unaffected.
- **README.** §9's line was dropped: the README has no refinement section.
