# Relating objects to regions: `object.relate` (roadmap 2.2) — design

Date 2026-12-31. Library. Follows `object.neighbours` (roadmap 2.1, main dab7f5a,
`docs/superpowers/specs/2026-12-31-neighbour-queries-design.md`, `docs/algorithms/neighbours.md`).

## 1. Intent

Roadmap 2.2 asks for two things a store already half has: the distance from each object to the
boundary of a region in another layer, as a measurement, and the assignment of objects to the
regions that contain them (CellProfiler's RelateObjects, invasive-margin analyses: how many
lymphocytes lie within 100 µm inside or outside the tumour edge).

Today parent edges come from `segment.expand_cells` (each nucleus to its cell) and from a
tagging stage with a `Contains` tag (`EmitEdge::Contains`); a segmentation stage restricted to a
layer admits the objects whose anchor pixel lies in a region but stores no edge (corrected
after Task 4: the first text of this design said it did). `summarise` groups by `parent` (the
edges) or by `regions_of` (anchor inside, computed at query time), and the CSV export carries
`parent_id`. What does not exist: attaching objects after the fact to
regions that arrive later or are imported as annotations, and any distance to a boundary. Object
rules assert labels and measurements only.

The user decided (2026-12-31):

- **Real parent edges**, not a region id as a measurement, so that `group_by="parent"`, the
  exports and the viewer see the assignment. Membership is the anchor pixel inside the region,
  as the restriction and `regions_of` define it.
- **Both distances**: the signed distance from the object's outline to the nearest region
  boundary, and the signed distance from the object's centroid to it.
- **One rule** doing both, with the parent assignment switchable off.
- **Both class filters**: `label` alone names the regions' own label (the class an import or
  a producer gave them, such as "Tumour" from QuPath); `label` with `labelledBy` names a
  classifier's bin, as in `object.neighbours`.

## 2. Goals, non-goals, anti-goals

Goals: a store-based rule whose figures do not depend on the tile size; the same containment
rule as the rest of the library; figures that survive the usual re-runs (staleness through the
regions layer's producer, the classifier and the parameters); refusals at declaration for what
the store would refuse at run.

Non-goals: assigning a parent to an object that already has one (the store keeps the first
parent, see §5); a distance transform raster (the halo clips it); overlap fractions between
layers (roadmap 2.5); children counts on the regions (`summarise(group_by="parent")` gives them).

Anti-goals: a figure that changes with the tile size; a silent wrong parent; a distance that
differs from what `edgeDistance` would say for the same outlines.

## 3. Constraints

- Parent edges: `EdgeWriter::assertParent(child, parent)` requires both layers semantic and the
  parent's layer a proper ancestor of the child's (`LayerRegistry::parent` chain); the table
  `parent_edges` has `child_rowid` as its primary key: one parent per object. The writer's
  insert is `ON CONFLICT DO NOTHING`, after which the writer throws `InvalidArgumentError` and
  rolls the batch back unless the existing edge is the same parent from the same stage (so a
  second parent, or the same parent from another stage, fails the batch: the rule must look
  before it asserts, §5 step 2). A stage's edges are discarded when it re-runs
  (`discardPriorOutput`).
- A rule reaches the store through `RuleContext` and writes through `AnnotationSink`
  (`assertLabel`, `assertMeasurement`); no edge sink today. `RuleContext` is implemented by
  `StageRuleContext` and by three test fakes.
- `Polygon::anchor()` is the vertex with the smallest y, then x; `SpatialPredicate::AnchorInside`
  and the restriction test it as a pixel index through `Polygon::contains(Point64)` (the pixel's
  centre, even-odd rule, holes excluded).
- `ObjectQuery::intersecting(Rect64)` over the R-tree returns at least every object whose box
  meets the rectangle; a box that only touches may be left out (neighbours ruling).
- Geometry helpers from 2.1: `detail::edgeDistance`, `detail::boxDistance`
  (`src/workspace/rules/detail/polygon_distance.hpp`), `detail::centroidOf`
  (`src/algorithm/detail/polygon_centroid.hpp`).
- Public headers take no `std::string` or `<optional>`; GCC and Clang build with `-Werror`.

## 4. Approaches considered

**Where the assignment lives.** (a) Real parent edges (chosen): visible to `group_by="parent"`,
the exports and the viewer; constrained to the layer hierarchy and needs an edge sink for rules.
(b) A region id as a measurement: works between any two layers; invisible to the parent
machinery; a second way to say the same thing.

**What the distance is.** (a) Signed outline distance (chosen, with b): the smallest distance
between the object's outline and a region boundary, 0 when the boundary crosses the object;
consistent with 2.1. (b) Signed centroid distance (chosen, with a): what QuPath and
CellProfiler report; a cut cell gets a small value instead of 0.

**How many rules.** (a) One rule `object.relate` (chosen): containment computed once, one stage
per question, the assignment switchable off for layers that are not ancestors. (b) Two rules,
`object.assign_parent` and `object.boundary_distance`: smaller each, the same containment twice,
two stages. (c) A distance transform of the region layer as a raster: the halo clips far
boundaries; rejected.

## 5. The rule `object.relate`

Registered in `builtin_rules.cpp` beside `object.neighbours`; source
`src/workspace/rules/relate.cpp`; `correctnessReference` `docs/algorithms/relate.md`.

**Parameters** (read with `detail::BagReader`, refusals by name as `score.cpp`):

| Key | Type | Default | Meaning |
|---|---|---|---|
| `regions` | text | required, non-empty | the layer whose objects are the regions; the stage must declare it with `readsLayer` |
| `label` | text | `""` | a class of the regions: alone, the regions' own label (`ObjectRecord::label()`, the producer's or the import's, exact to the record, not any asserted label); with `labelledBy`, the classifier's bin |
| `labelledBy` | text | `""` | an `object.threshold_classes` stage that asserted the class; optional with `label`, refused without it; must be in `dependsOn`; its `classes` must hold `label` |
| `classMeasurement` | text | `"class"` | must be `"class"` when `label` is set (as `object.neighbours`) |
| `prefix` | text | `"region"` | measurement prefix, non-empty, not ending in a dot |
| `assignParent` | bool | `true` | assert a parent edge to the containing region |
| `maximumDistancePx` | real | absent | when set, finite and > 0: no distance is recorded beyond it, inside or outside; a distance exactly at the limit is kept |

**Validation** (before the run): the regions layer exists and is declared with `readsLayer`;
it is not the selection's layer; with `assignParent` it is a proper ancestor of the selection's
layer in the layer hierarchy (walked through the registry; the message names both layers and
says to set `assignParent` to false for distances alone); with `labelledBy` the classifier
checks of `object.neighbours`; with `label` alone the label must exist in the vocabulary
(`labels().find`), else every object is outside and unattached, as an unknown class does in
`object.neighbours` (my call: an import may legitimately hold no region of a class).

**Per object** (the selection is the stage's `selectsObjects`, `CompletedOnly`; the cancellation
token checked every object):

1. The object's anchor `a = geometry.anchor()`. Query the regions layer with
   `intersecting(Rect64{a.x, a.y, 1, 1})` and keep the candidates that pass the class filter
   and whose polygon `contains(a)`. The containing region is the one with the smallest
   ObjectId when several contain it (overlapping regions are a data error, not refused).
2. `inside` = 1 when a containing region exists, else 0. With `assignParent` and a containing
   region: when the object has no parent yet (`context.parentOf(object.id(), existing)` is
   false, and no stage that is not Complete left it a parent row, which `parentOf` does not
   see; as built the rule asks the store once per run whether such rows exist and only then
   looks per object), `edges.assertParent(object.id(), region.id())`; when it has one, from
   this or any other stage, the edge is left as it is and the object still gets its
   measurements (my call: `EdgeWriter::assertParent` queues the edge and the batch's commit
   throws and drops the whole batch on an existing row, so a refusal cannot be caught per
   object; the rule must look first; a parent `segment.expand_cells` gave a nucleus stays).
   The algorithm document says that the first parent wins and how to re-parent (re-run the
   stage that asserted the edge without it, or a store change, see §10).
3. The nearest boundary. Inside: the boundary distance is the smallest distance from the
   object's outline to the containing region's rings (outer ring and holes alike), computed by a
   new helper `detail::outlineDistance(const Polygon& a, const RegionIndex& b)`: the smallest
   segment-to-segment distance over every ring of both, with no containment test (so an
   object inside a region gets the distance to its boundary, not 0; it is 0 only when the
   outlines touch or cross). `RegionIndex` is a region's rings with a uniform grid over its
   segments, built once per region and kept in a small LRU cache in the rule (my call: a
   million cells against a tumour outline of 100,000 vertices cannot scan every segment per
   cell; the cache holds a few regions, say 8, since cells arrive in store order and so mostly
   region by region; the grid cell size starts about the region's perimeter over its vertex count and doubles until the grid has no more cells than segments, as built).
   The query for an object's outline walks only the grid cells its segments' boxes touch,
   widening until the candidate set's lower bound exceeds the best found. Outside: the smallest `outlineDistance` over the regions of the
   class found by a widening search: query the regions layer with the object's box grown by
   `g` for `g = 1, 2, 4, ...`, stop at the first query returning a candidate, take `d0 = min
   outlineDistance` over them, then query once more with the box grown by `ceil(d0) + 1` and
   take the minimum over every candidate with `boxDistance <= d0` (exact: no region beyond that
   box can be nearer). The widening stops at `maximumDistancePx` when set, else when the grown
   box covers the regions layer's bounding box (the store's `ObjectStore::extent(layer)` or,
   absent such a call, the level's extent from the workspace); no candidate then means no
   distance. Inside, the same cap applies: a boundary farther than `maximumDistancePx` is not
   recorded (my call: one rule for both sides; `inside` still says where the object is; the outline distance decides for both figures, as built).
4. Measurements on the object: `<prefix>.inside` (Dimensionless, always); when a boundary was
   found within reach: `<prefix>.distance` = the boundary distance, positive inside and negative
   outside (0 when the outline touches or crosses the boundary), `<prefix>.centroidDistance` =
   the distance from the unrounded area-weighted centroid (`centroidOf`) to the same nearest
   region's rings (point to segment minimum over every ring), with the same sign (my call: one
   inside flag per object, from the anchor, the containment the parent uses; a straddling cell
   whose centroid lies on the other side still reports the anchor's side); `.um` twins
   (Micrometres, times the pixel size) when `pixelSizeMicrometres()` is known. Beyond
   `maximumDistancePx`, or with no region, no distance measurement at all.

Tie for the nearest region outside: the smaller ObjectId. An object with an empty geometry is
skipped (counted skipped). A region with an empty geometry is never a candidate.

**Staleness**: as `object.neighbours`: the stage reads the regions layer, so the regions' producer
re-running marks it stale (and, with `assignParent`, the objects' layer lies beneath the regions
layer, so the objects' writer goes stale too: the relate stage runs again only after that writer
has, as built); `dependsOn` the classifier; parameter changes replace the stage.
Re-running discards the stage's edges and annotations first.

## 6. The interface addition

`RuleContext` gains one pure virtual:

```cpp
/// The sink for parent edges of this run. Edges it accepts are attributed to the stage and
/// discarded with it. A child that already has a parent row, visible or not, makes the
/// batch's commit throw and drop every pending edge (see EdgeWriter::assertParent), so a rule
/// looks first: parentOf() for Complete stages' edges, and an AttachedOnly query under
/// IncludeInFlight for the rest.
virtual EdgeSink& edges() = 0;
```

one for the hierarchy:

```cpp
/// The parent layer of a semantic layer; an invalid LayerId for the pixel layer or an unknown
/// id. Lets a rule check at validation what EdgeWriter::assertParent would refuse at the run.
virtual LayerId parentLayer(LayerId layer) const = 0;
```

and one to read an edge:

```cpp
/// The parent of an object through a visible edge of any stage; false when unattached.
virtual bool parentOf(ObjectId child, ObjectId& out) const = 0;
```

`StageRuleContext` implements all three over the store (`store.edges().writerForStage(stage)`, bound
by `runObjects` beside the annotation writer and flushed with it; `store.layers().parent`). The
three test fakes implement them (a `NullEdgeSink` that counts or refuses, `parentOf` false). `AnnotationSink` is
unchanged. `ObjectRule::apply` keeps its signature; a rule that writes edges keeps the context
pointer it received in `prepare`, as `neighbours.cpp` does. This is a public header change of
the pipeline layer; `public_headers_abi` is unaffected (`LayerId` and references only).

## 7. Tests

`tests/workspace/test_outline_distance.cpp` (or in `test_polygon_distance.cpp`): a point inside a
square gets the distance to the nearest side; nested squares give the gap between the outlines;
touching and crossing outlines give 0; holes count; argument order does not matter.

`tests/workspace/test_object_relate.cpp` over GeoJSON-imported squares as in the neighbours
tests: a `regions` layer declared above `cells` holding R1 (0,0)-(100,100) with a hole
(40,40)-(60,60) and R2 (200,0)-(300,100); cells: A (10,10)-(20,20) inside R1 (distance 10,
centroid distance 15, parent R1), B (45,45)-(55,55) inside the hole (inside 0, distance -5...
the hole's ring is the nearest boundary, negative; parent none), C (120,40)-(130,50) outside
between the regions (distance -20 to R1's right side, parent none), D (95,10)-(105,20)
straddling R1's edge (anchor (95,10) inside: inside 1, distance 0, centroid distance 0 from
the centroid (100,15) on the boundary... use (94,10)-(104,20): anchor inside, centroid (99,15),
distance 0, centroid distance 1, parent R1), E (400,400)-(410,410) far away (distance about
-316 to R2's corner (300,100): the exact figure derived in the test). With
`maximumDistancePx` 50: E has `inside` 0 and no distance. With `assignParent` false: no edges,
same measurements. A class filter: regions classified by area, only the class named counts for
containment and distance. Refusals: regions layer undeclared, not an ancestor with
`assignParent`, the selection layer itself, `labelledBy` without `label`, bad `prefix`,
`maximumDistancePx` ≤ 0. The parent of a nucleus that `segment.expand_cells` attached to its
cell stays and the nucleus still gets its measurements (an earlier stage's edge survives the
rule; a second relate stage over the same layer does not fail). A class filter by the regions' own
label: regions imported from GeoJSON with two classes, only the named class counts for
containment and distance; an unknown label gives outside and unattached everywhere. Staleness: the regions' producer
re-running marks the stage stale; a re-run replaces the edges. Micrometre twins with a pixel
size and none without. Two tile sizes give identical figures and edges. An all-pairs check over
random polygons for the nearest-boundary search against a brute-force minimum.

## 8. Documents

`docs/algorithms/relate.md` (new); SDS 06 §6.11 subsection; SDS 05 for the rule interface
addition (`RuleContext::edges`, `parentLayer`); requirements §9c UR-SPA-2 (Must) and "Changes
in 0.35"; traceability rows; roadmap 2.2 done; README.

## 9. Left to the builder

The exact search-box arithmetic (the `g` sequence and the final exact query), the layer-extent
source for the unbounded widening, the grid cell size and the cache size of `RegionIndex`, the
test fakes' edge sink, the order of the per-object steps in code, the derivations of every test
figure.

## 10. Follow-ups

- Bindings: `ObjectRule.relate(regions, *, label, labelled_by, class_measurement, prefix,
  assign_parent, maximum_distance_px)`; `ObjectQuery` has no attachment filter in Python yet
  (needed to select the unattached objects); an example.
- Re-parenting (replacing an earlier parent) needs a store change; not here.
- A selection with an attachment filter does not go stale when another stage's edges change
  (the dependency graph knows layers and `dependsOn`, not edges); pre-existing, documented.
- `object.neighbours` could take `label` alone as the pool's own label the same way.
