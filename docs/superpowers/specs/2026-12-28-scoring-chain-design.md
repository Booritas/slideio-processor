# Phase 1, project A: the scoring chain

Date: 2026-12-28. Status: approved 2026-12-28.
Roadmap: `docs/roadmap-mcp.md` phase 1, items 1.6 (object rules), 1.7 (aggregate
queries), 1.1 (optical-density measurements) and 1.8 (scoring report kinds).
Builds on the cell-detection design (`2026-12-11-cell-detection-design.md`, §4.1 to
§4.3 and §6, which designed object stages and `object.threshold_classes` and are not
yet built), the phase 0 foundations (`2026-12-26-phase0-mcp-foundations-design.md`,
operation descriptions, workspace summary, imports) and the library's `main` at
f7fdf24. The Python bindings (`slideio-processor-python`, main a9c24ce) are part of
the project and get the last plan.

**Research use only. Not for diagnostic use.**

## 1. Intent

An agent driving the MCP server, and a person using the bindings, must be able to turn
a segmented, measured slide into the numbers pathologists ask for: how many cells of
each class a region holds, what fraction is positive, an H-score, an Allred score, and
the distribution of any measurement over any selection. Today the library stops at
per-object rows: `ObjectQuery` selects and counts, exports write every row, and the
cell operation writes per-compartment stain densities. Nothing classifies a cell,
nothing summarises ten million rows into one line, and nothing attaches a score to a
region. This design closes that gap in four parts, in the order a caller uses them:
classify cells by a measurement, summarise any selection, measure integrated density,
and score regions.

The user decided (2026-12-28): phase 1 is split into three projects (A the scoring
chain, B nucleus seeding, C cell compartments) and A goes first; **scores are stored
on the regions** as measurements asserted by a stage, not computed on demand only; a
cell belongs to a region when its anchor pixel lies inside the region's outline; the
slide-level numbers come from the aggregate query and are not stored; the score set is
positivity, H-score and Allred, with the definitions in §6.4.

## 2. Goals, non-goals, anti-goals

Goals:

- G1. A stage can select objects of a layer and run a rule over them, as the
  cell-detection design specifies (object stages); `object.threshold_classes` is the
  first rule. Rules describe themselves through the catalog like operations, so the
  MCP server lists them.
- G2. Any `ObjectQuery` can be summarised in the store without materialising rows:
  count, sum, mean, standard deviation, minimum, maximum, percentiles and a histogram
  of one measurement, grouped by producer label, by the labels a stage asserted, by
  parent, or by the regions of another layer; with density per mm² and area fraction
  where an area is defined.
- G3. Integrated intensity (the sum of a plane over an object, so integrated optical
  density on a deconvolved plane) is a measurement kind of `measure.intensity`, the
  segmenters and the cell operation's compartments.
- G4. A second rule, `object.score`, runs over a region layer and asserts per-region
  cell counts, positivity, H-score and Allred computed from the classes another stage
  asserted on a cell layer; the region layer's export and the viewer see them, and
  they go stale with their inputs.
- G5. The bindings expose all of it, and an IHC example runs tissue, nuclei, cells,
  classification, per-region scores and a slide summary end to end.

Non-goals:

- Slide-adaptive or reference-population cut-offs (a `prepare`-based rule; the seam
  exists, the rule does not).
- Membrane completeness and a membrane compartment (project C); a membrane marker
  scores the cytoplasm ring until then.
- Neighbour and distance queries (phase 2); density rasters (2.4).
- Stored slide-level scores. The slide total is a query; a caller who wants it stored
  declares a whole-slide region.
- Editing scores by hand, or scoring objects that are not in the store.
- The MCP server itself.

Anti-goals:

- A score whose inputs cannot be traced: every stored score is an assertion of a
  stage whose record names the cell layer, the classifying stage, the positive bin and
  the prefix, and the stage goes stale when any of them changes.
- A percentile or histogram computed from a sample: aggregates are exact over the
  selection, or they are refused.
- A rule that reads pixels. Rules read the store only; pixel work is an operation.
- Any OpenCV type in a public header; any PHI in a message or a test asset.

## 3. Constraints

- The requirements (`docs/requirements.md`, 0.27) govern; this design adds UR-STG-14
  (object stages), UR-CLS-1 (threshold classes), UR-CLS-2 (region scores), UR-RES-22
  (aggregate queries) and amends UR-SEG-5 (integrated intensity), as 0.28.
- Public API is added, never renamed or reordered; tuples crossing the binding boundary
  append fields (bindings CLAUDE.md).
- Object stages run under the gate's existing rules: validation before any change, a
  pre-run cancellation changes nothing, a re-run discards the stage's prior annotations
  only after validation (0.27).
- Exactness does not depend on the order objects are visited; aggregates are
  deterministic for a given store.
- Error messages name the operation or class as everywhere (`<Class>: ...`); paths may
  appear in messages (user decision 2026-11-23).
- SQLite 3.44.2 (window functions available, no percentile extension); rapidjson for
  JSON.
- One build or test suite at a time on the host.

## 4. What exists, and the gap in each item

| Item | Exists | Gap |
|---|---|---|
| 1.6 rules | `StageDefinition` with pipelines, imports, `readsLayer`, `annotatesLayer`, `dependsOn`; `AnnotationWriter::assertLabel/assertMeasurement`; `AnnotationStore` reads by object and stage; `OperationCatalog` with descriptions and `forEachParameter`; `OperationParameters::setDoubleArray`; the cell-detection design §4.1, §4.2, §6 | no `selectsObjects`/`objectRule`, no rule interface, no rule registry, no runner path, no `threshold_classes`, no `setStringArray` |
| 1.7 aggregates | `ObjectQuery` filters, `query_builder.cpp` spelling them as SQL, `ObjectStore::count`, `object_rtree`, `measurements` and `measurement_assertions` tables, `polygon_predicates.cpp` | no aggregate API, no grouping, no anchor-inside predicate |
| 1.1 OD | `pixel.stain_deconvolution` writes optical density per stain as Float32; `measure.intensity` and the segmenters' `IntensityMean` and `PlaneMean`; the cell operation's `<compartment>.plane.<i>.mean` | no integrated (summed) kind |
| 1.8 scores | everything above once built | no score rule, no score summary, no per-slide convenience |

## 5. Approaches considered

**Where scores live.** (i) On demand, as a report over a cell query and a region
layer, returning JSON or CSV. Always current, nothing new in the store, but invisible
to the viewer and to a GeoJSON export of the regions, and the cut-offs behind a number
are not recorded. (ii) Stored on the regions by an object stage whose rule computes
each region's score in `prepare`/`apply` and asserts measurements. Stale-tracked,
provenance-bearing, visible wherever the region is. Chosen by the user: (ii), with the
slide total from the aggregate query.

**Region membership.** (i) `ContainedBy`: a cell counts only when wholly inside the
region; cells on the edge belong to no region. (ii) `Intersects`: edge cells count for
every region they touch, so nested regions double-count. (iii) The cell's anchor pixel
(the top-most, then left-most vertex, which already defines object identity and
restriction admission, UR-STG-3) inside the region's outline, holes excluded. Chosen:
(iii), tested as `Polygon::contains` tests a pixel: the pixel's centre by the even-odd
rule, so a centre is never on an axis-aligned edge, and a centre exactly on a diagonal
edge shared by two regions is owned by one of them under the half-open convention the
implementation documents (the property pinned by test: among regions that share only
boundaries, every cell counts exactly once). Nested regions each count it.

**Aggregates: SQL or cursor.** (i) Walk a cursor and accumulate in C++: simple, but
percentiles need every value in memory and ten million rows take minutes through the
record codec. (ii) SQL over the schema, grouped, with window functions for exact
percentiles and `CASE`-free integer-division bins for histograms; region grouping as
one query per region through the existing polygon path. Chosen: (ii), with (i) kept
only where SQL cannot reach (the anchor-inside test, which runs in the cursor as the
polygon predicates do today).

**Where rules live.** (i) In the `algorithm` module beside operations: but the
built-in rules need the store's annotation reads, which `algorithm` does not link.
(ii) In `workspace`, registered in the same `OperationCatalog` through a parallel
factory interface so one `describe()` covers both. Chosen: (ii); the rule interface
itself is a `pipeline` header so the catalog can hold it, and the store reaches the
rule through an abstract context the runner implements.

**Integrated intensity.** (i) Let callers multiply the mean by the area: wrong at
non-integer level scales and unavailable to a threshold rule. (ii) A measurement kind.
Chosen: (ii).

## 6. Design

### 6.1 Object stages and rules (1.6)

The cell-detection design §4.1 and §4.2 stand, with these decisions where it left
choices:

```cpp
// pipeline/object_rule.hpp
class LabelResolver {                       // implemented by the runner over the vocabulary
public:
    virtual ~LabelResolver();
    virtual LabelId find(const char* name) const = 0;      // invalid when absent
    virtual LabelId add(const char* name) = 0;             // registers a workspace-local label
    virtual const char* nameOf(LabelId label) const = 0;
};

class ObjectView {
public:
    const ObjectRecord& record() const noexcept;
    ObjectId id() const noexcept;
    /// A measurement by name, as built (plan 1): the producer's value only, with
    /// no fallback to asserted values; false when absent.
    bool measurement(const char* name, double& out) const;
    /// The measurement `name` asserted by `stage`; false when absent.
    bool assertedMeasurement(const char* name, StageId stage, double& out) const;
};

class RuleContext {                          // what a rule may read; implemented by the runner
public:
    virtual ~RuleContext();
    virtual ObjectSource& objects() const = 0;            // the store's query interface (query() is not const)
    virtual ObjectView view(const ObjectRecord& record) const = 0;
    virtual LabelResolver& labels() = 0;
    virtual StageId stageNamed(const char* name) const = 0;   // invalid when absent
    virtual LayerId layerNamed(const char* name) const = 0;   // invalid when absent
    /// Another stage's rule, from its record: false when the stage has no rule.
    // As built (plan 1): the public-header ABI check forbids std::string and std::optional.
    // name is valid for the context's life; pixelSizeMicrometres is false when unknown.
    virtual bool stageRule(StageId stage, const char*& name, OperationParameters& parameters) const = 0;
    virtual bool pixelSizeMicrometres(double& out) const = 0;
    virtual const CancellationToken& cancellation() const = 0;
};

class ObjectRule {
public:
    virtual ~ObjectRule();
    virtual const char* name() const noexcept = 0;
    /// Parameters and declarations, at the gate, before anything changes; it
    /// must not write (labels are registered in prepare()).
    virtual void validate(const RuleContext& context, const StageDeclarationView& stage) = 0;
    /// After the gate and the re-run discard, before apply(): registers labels,
    /// sees the whole selection, computes what apply() needs.
    virtual void prepare(RuleContext& context, const ObjectQuery& selection) = 0;
    /// True when the object was annotated; false when skipped.
    virtual bool apply(const ObjectView& object, AnnotationSink& sink) = 0;
};

class ObjectRuleFactory {                    // registered in OperationCatalog beside OperationFactory
public:
    virtual ~ObjectRuleFactory();
    virtual const char* name() const = 0;                    // "object.<rule>"
    virtual std::unique_ptr<ObjectRule> create(const OperationParameters&) const = 0;
    virtual const char* description() const = 0;
    virtual void forEachParameter(void (*visit)(const ParameterDescriptor&, void*), void*) const = 0;
    virtual const char* correctnessReference() const = 0;
};
```

`OperationCatalog` gains `registerRuleFactory`, `isRule(name)`, `createRule(name,
parameters)`; `describe(name)` and the catalog JSON cover rules with `"kind":
"objectRule"` and no tile fields; `forEachParameter(name, ...)` dispatches to either.
A `PipelineSpec` naming an `object.*` name and an `objectRule` naming a pixel or
segment operation are refused at the gate by name, with messages that say which kind
was expected. Rules are registered by the `workspace` module at static initialisation,
as `algorithm` registers operations; `StageDeclarationView` is a read-only view of the
stage's declared layers, dependencies and names, so a rule can check that what its
parameters name was declared (6.4).

`StageDefinition::selectsObjects(const ObjectQuery&)` and `objectRule(const char*,
const OperationParameters&)` as designed; `selectsObjects` implies `annotatesLayer`
of the selection's layer, and the selection must name exactly one layer. The stage
record gains `selectsObjects` (canonical query text, as `readsLayerAsRaster` spells a
query) and `objectRule`; the record version is bumped and the previous reader fills
both empty. `OperationParameters` gains `setStringArray`/`getStringArray`, and
`ParameterType::StringArray` joins the descriptor types; the phase 0 oracle test
covers the new type.

`StageRunner::run()` dispatches on `hasObjectRule()`. The object path: at the gate,
the selection's layer exists and is semantic; the rule is in the catalog and accepts
its parameters; `rule.validate(context, stage)`. Then the existing re-run preparation
(`discardAnnotationsOfStage`) and: `prepare(context, selection)`; one pass over the
selection with a cursor, `apply(view, writer)` per object, the writer batched as
today, the cancellation token checked every batch; counters `objectsAnnotated()` and
`objectsSkipped()` on the runner and `stageObjectsAnnotated(i)`/`stageObjectsSkipped(i)`
appended on `SlideRunResult`. Progress reports objects visited over the selection's
count. Object stages run single-threaded.

Staleness: an object stage reads its selection's layer (so it is downstream of that
layer's producer and of any stage the selection names by `stage`), every layer it
declares with `readsLayer`, and every stage in `dependsOn`; it annotates its layer. A
rule whose parameters name a layer or a stage requires the stage to declare them
(`readsLayer`, `dependsOn`); the gate refuses otherwise, naming the parameter and the
missing declaration, so the staleness graph is never narrower than what the rule
reads.

`object.threshold_classes` as the cell-detection design §6: `measurement`,
`cutoffs` (double array), `classes` (string array), `missing`, plus `source` (string,
default `""`): empty, the measurement is the producer's and an object without it is
missing; a stage name, the measurement is the one that stage asserted, and the stage
must be in `dependsOn` (the gate refuses otherwise). This keeps every value a rule
reads on a staleness edge. As built (plan 1), `ObjectView::measurement` has no
producer-then-latest resolution: it reads the producer's value only. It asserts the bin's label and
the measurement `class` (Dimensionless, the bin index). Creating the rule checks its
values, the class names included (as built; `validate` checks only `source`); the run
registers the classes the vocabulary lacks as workspace-local labels
after the gate and before the pass, as the mask import does, so a refusal or a
pre-run cancellation leaves no label behind. `prepare` is empty.

### 6.2 Aggregate queries (1.7): `storage/aggregate_query.hpp`

```cpp
enum class Statistic : int32_t { Count, Sum, Mean, StdDev, Min, Max, Percentile, Histogram, Density, AreaFraction };
enum class GroupBy : int32_t { None, ProducerLabel, LabelsOfStage, Parent, RegionsOf };

class AggregateQuery {
public:
    AggregateQuery& selection(const ObjectQuery& query);        // required
    AggregateQuery& measurement(const char* name);              // required for every statistic but Count, Density, AreaFraction
    AggregateQuery& statistic(Statistic s);                     // repeatable; Count is always included
    AggregateQuery& percentile(double p);                       // repeatable, 0 <= p <= 100; implies Percentile
    AggregateQuery& histogram(const double* edges, int32_t count);  // ascending, >= 2 edges; implies Histogram
    AggregateQuery& groupByProducerLabel();
    AggregateQuery& groupByLabelsOf(StageId stage);             // the labels that stage asserted
    AggregateQuery& groupByParent();
    AggregateQuery& groupByRegionsOf(LayerId layer, const ObjectQuery& regions = ObjectQuery()); // anchor-inside
    AggregateQuery& includeUngrouped(bool include);             // objects in no group: a group with an invalid key (default true)
};

class AggregateGroup {                       // value class, binding-friendly
public:
    GroupBy kind() const noexcept;
    LabelId label() const noexcept;          // ProducerLabel, LabelsOfStage
    ObjectId object() const noexcept;        // Parent, RegionsOf
    int64_t count() const noexcept;
    int64_t measured() const noexcept;       // objects with the measurement
    double sum() const; double mean() const; double stdDev() const; double min() const; double max() const;
    int32_t percentileCount() const; double percentileAt(int32_t) const;   // the requested p's, in order
    int32_t binCount() const; int64_t binAt(int32_t) const;                // histogram counts, edges as given
    int64_t belowFirstEdge() const; int64_t aboveLastEdge() const;
    double areaSquareMicrometres() const;    // the group's area: the region's, or the selection polygon's; NaN when undefined
    double densityPerSquareMillimetre() const;   // count / area; NaN when area undefined or no pixel size
    double areaFraction() const;             // sum of the objects' `area` / the group's area; NaN as above
};

class AggregateResult {
public:
    int32_t groupCount() const noexcept;
    const AggregateGroup& groupAt(int32_t index) const;
    void toJson(std::string& out) const;     // the agent's form; keys and units documented
};

/// pixelSizeMicrometres: the level-0 pixel size, which the store does not know
/// (the slide's calibration lives on the Workspace); absent, density and area
/// fraction are NaN.
AggregateResult aggregate(const Store& store, const AggregateQuery& query,
                          std::optional<double> pixelSizeMicrometres, const CancellationToken& token = {});
// Note from plan 1: the public-header ABI check forbids std::optional, so plan 2 must take
// this as the same `bool ...(double&)` form as 6.1, or as a value with an explicit sentinel.
// workspace/workspace.hpp: forwards pixelSizeMicrons() (the override or the slide's).
AggregateResult Workspace::aggregate(const AggregateQuery& query, const CancellationToken& token = {}) const;
```

**As built (plan 2).** The sketch above and the semantics and bullets below are the
design as written before plan 2; where they differ from this block, this block holds.
SDS 03 §3.13 is the reference. Three decisions, as planned (plan 2):

1. **Measurement source, as planned (plan 2).** The value of an object is its
   producer's measurement of that name when it has one; otherwise it is the value
   asserted by the visible stage that completed most recently
   (`completed_at_ms DESC, id DESC`), a `Running` stage ranking first under
   `IncludeInFlight` (`status = Running DESC` ahead of both). Visible means as in the
   selection's `visibility()`. A value only a stage asserted therefore counts.
2. **Pixel size on the query, as planned (plan 2).**
   `AggregateQuery::pixelSizeMicrometres(double)` carries it, so `aggregate()` takes
   no optional. `Workspace::aggregate` fills it with the workspace's pixel size when
   the query leaves it unset. Without it the area and density are NaN; the area
   fraction needs no pixel size.
3. **`Store&` and a reduction in C++, as planned (plan 2).**
   `aggregate(Store& store, const AggregateQuery& query, const CancellationToken&
   token)`. There are no window functions and no `GROUP BY`: one statement returns
   the rows ordered by group key and value, and the statistics are reduced from them
   in C++. One group's values are buffered only when percentiles are asked for.

Also as built:

- `AggregateGroup::labelName()` gives the label's name, and
  `AggregateResult::toJson(char* buffer, int32_t capacity)` writes into a caller's
  buffer and returns the length, in place of `std::string&`.
- `Workspace::aggregate` is a non-const member, since `aggregate()` takes a `Store&`.
- `areaFraction` is 0 for an empty group that has an area and NaN for any group
  without one. It is also NaN when the group has objects but none carries an `area`
  measurement.
- The one statement of decision 3 is one per region under `RegionsOf`, plus one for
  the objects in no region unless `includeUngrouped(false)`.
- Under `RegionsOf` every region gives a group, also one that holds no object.
- The regions are read in a snapshot taken just before the objects' snapshot: a
  commit between the two can change the objects but not the regions.
- The token is checked before the store is read, every 4096 rows and after each
  region; SQLite's sort before the first row is not interrupted.
- A test seam, `detail::setAggregateRegionHookForTesting`, lets a test cancel between
  two regions. It exists only in a build with test seams.

Semantics:

- `Count` counts the selection's objects; every other statistic runs over the objects
  that have the measurement as their producer wrote it; a value only a stage asserted
  does not count, as `ObjectView::measurement` reads it (6.1, as built (plan 1));
  `measured()` says how many.
- Exact: mean and standard deviation in double over the values (population deviation,
  as the intensity kinds), percentiles by the nearest-rank method on the sorted values
  (documented), histogram counts for `edges[i] <= v < edges[i+1]`, with the two
  overflow counts.
- Grouping: `ProducerLabel` keys by `objects.label_id`; `LabelsOfStage` keys by every
  label that stage asserted on the object, so an object with two counts in both groups
  (documented) and one with none is ungrouped; `Parent` keys by the parent's
  `ObjectId`; `RegionsOf` keys by each region of `layer` (filtered by `regions`) whose
  outline contains the object's anchor pixel, nested regions each counting it.
- Area: the region's outline area less its holes (`Polygon::area()`, level-0 square
  pixels) when `RegionsOf`, else the selection's `withinPolygon` polygon's area when it
  has one, else undefined. The geometry, not an `area` measurement, because imported
  regions carry none and a segmented region's pixel count differs from its polygon by
  O(perimeter). Density and area
  fraction need the workspace's pixel size; without it they are NaN and `toJson` says
  `"unit": "per_square_pixel"` is not offered, only absent fields.
- Implementation: one SQL statement per non-region query, built by `query_builder.cpp`
  from the selection as today plus `GROUP BY` and window functions for percentiles
  (`ROW_NUMBER() OVER (PARTITION BY key ORDER BY value)` against each group's count),
  histograms by a `CASE` over the edges (at most 1024 edges); `RegionsOf` runs the
  selection once per region with `withinPolygon(region, AnchorInside)` added, through
  the cursor's polygon predicate. The token is checked between regions and between SQL
  steps.
- Refusals (`InvalidArgumentError`, `AggregateQuery: ...`): no selection; a statistic
  needing a measurement without one; a percentile outside 0 to 100; unsorted or too
  many edges; a selection with `limit`, which has no meaning for an aggregate; a
  `RegionsOf` layer that is not semantic; `RegionsOf` with a selection that already
  has `withinPolygon` (an `ObjectQuery` holds one polygon; filter the regions through
  the `regions` argument instead, by `intersecting` or by a polygon of their own).

`SpatialPredicate` gains `AnchorInside`; `query_builder.cpp` prefilters by the
polygon's box as today and `object_cursor.cpp` tests the anchor with the existing
point-in-polygon routine (holes excluded). `ObjectQuery`'s canonical text, the stage
record and `filtered_object_source.cpp` carry the new value.

### 6.3 Integrated intensity (1.1)

`MeasurementKind::IntensityIntegrated`, name `intensity.<c>.integrated`: the sum of
the plane's samples over the object's pixels at the analysis level, multiplied by the
square of the level scale, so it is the integral over level-0 pixel area; unit
`Intensity` (documented as intensity times level-0 square pixels), NaN samples
skipped as for the mean. Opt-in: neither `standard()` nor `geometryOnly()` selects it.
`measure.intensity` and the segmenters that carry the intensity kinds take it through
their `measurements` parameter. The cell operation adds
`nucleus.plane.<i>.integrated`, `cytoplasm.plane.<i>.integrated` and
`cell.plane.<i>.integrated` when its `measurements` selection names the kind, absent
when the compartment has no sample. On a deconvolved plane this is integrated optical
density; the mean on that plane, which exists today, is the mean optical density that
H-score bins are set on.

### 6.4 Region scores (1.8): `object.score`

| Key | Type | Default | Meaning |
|---|---|---|---|
| `cells` | string | required | the cell layer's name; the stage must `readsLayer` it |
| `classes` | string | required | the name of the stage that asserted `class` on the cells; the stage must `dependsOn` it |
| `classMeasurement` | string | `"class"` | the asserted measurement holding the bin index |
| `bins` | int | required, 2 or 4 | how many bins the classifier produced (`cutoffs.size() + 1`) |
| `positiveFrom` | int | `1` | the first bin that counts as positive; `1 <= positiveFrom < bins` |
| `prefix` | string | required, non-empty, no dot at the end | measurement names are `<prefix>.<figure>` |
| `minimumCells` | int | `1` | a region with fewer classified cells gets the counts only |

`validate`: the parameters; `cells` names a declared, read, semantic layer other than
the selection's; `classes` names a declared dependency; `bins` matches the dependency's
record when that stage is a `threshold_classes` stage (its `cutoffs` length plus one),
refused otherwise with both numbers. `prepare` is empty. `apply`, for each region:

1. Select the cells: `ObjectQuery().layer(cells).withinPolygon(region outline,
   AnchorInside)` with the stage's visibility, and nothing else: the region
   selection's other filters (its stage, labels, measurements) describe regions and do
   not carry over to the cells.
2. For each cell read `classMeasurement` asserted by `classes`; count per bin
   (`n_b`), and the cells without it (`unclassified`). `N = Σ n_b`.
3. Assert on the region, all Dimensionless: `<prefix>.cells` = N,
   `<prefix>.unclassified`; and when `N >= minimumCells`:
   `<prefix>.positive` = Σ_{b >= positiveFrom} n_b; `<prefix>.positivity` = positive / N;
   with `bins == 4`: `<prefix>.h_score` = Σ_b b × 100 × n_b / N (0 to 300);
   `<prefix>.allred` = proportion score + intensity score, where the proportion score
   is 0 for none, 1 for under 1/100, 2 for 1/100 to 1/10, 3 for over 1/10 to 1/3, 4 for
   over 1/3 to 2/3, 5 for over 2/3 positive, and the intensity score is 0 with no positive
   cell, else the mean bin of the positive cells rounded half up, clamped to 1 to 3
   (Allred, Harvey, Berardo and Clark 1998; the intensity score from binned cells is this
   design's definition and is documented as such).
4. Return true when any figure beyond the counts was asserted, else false (the
   region is counted skipped).

The cancellation token is checked between regions. Per-region cost is the cells in the
region's bounding box; a thousand annotations over ten million cells is bounded by
the sum of their boxes.

The slide total: `reporting/scores.hpp` offers
`ScoreSummary scoreSummary(const Store&, const ObjectQuery& cells, StageId classes,
int32_t bins, int32_t positiveFrom, const char* classMeasurement = "class")`, the same
arithmetic as step 3 over any selection (an ROI polygon, a label, the whole layer),
with `toJson`. The rule and the summary share one implementation.

**As planned (plan 3).** The text above is the design as written before plan 3;
where it differs from this block, this block holds. SDS 06 §6.11 and SDS 07 §7.7a
are the references. Six decisions, as planned (plan 3):

1. **How the summary counts, as planned (plan 3).** Through `aggregate()`, not a
   cursor of point reads: a histogram with edges `0, 1, ..., bins` over
   `classMeasurement`, restricted to the named stage by the new
   `AggregateQuery::assertedBy(StageId)`. One SQL pass, exact, and the input is
   traceable to the stage the caller named. The rule counts per region by point
   reads. The "one implementation" is `ScoreSummary::fromCounts`, and a test pins
   that the two counting paths agree.
2. **`scoreSummary` takes `Store&`, as planned (plan 3)**, as `aggregate()` does,
   and a trailing `const CancellationToken& = {}`.
3. **A class value is its bin by `floor`, as planned (plan 3):** 1.5 is bin 1. A
   value below 0, at or above `bins`, or absent from the named stage is
   unclassified. A NaN class value cannot occur, since the annotation writer
   refuses non-finite values.
4. **`validate` checks `cells` by declaration only, as planned (plan 3):** declared
   in the workspace, named with `readsLayer`, and not the selection's layer. The
   rule context cannot tell a layer's kind; a non-semantic layer holds no objects
   and scores every region as empty.
5. **Allred by integers, as planned (plan 3).** Proportion score from `positive`
   and `N`: 0 when `positive == 0`; 1 when `100 x positive < N`; 2 when
   `10 x positive <= N`; 3 when `3 x positive <= N`; 4 when
   `3 x positive <= 2 x N`; 5 otherwise. The plan had 33 % and 66 % for the last two
   bounds; the final review corrected them to the thirds of Allred 1998, so exactly
   one third scores 3 and exactly two thirds scores 4. Intensity score: 0 when
   `positive == 0`, else `clamp(floor(meanBin + 0.5), 1, 3)` with `meanBin` the mean
   bin of the positive cells. No floating comparison decides a boundary.
6. **`ScoreSummary::toJson` keys, as planned (plan 3):** `bins`, `positiveFrom`,
   `minimumCells`, `cells`, `unclassified`, `counts` (`bins` integers), `positive`,
   then `positivity`, `hScore`, `allred` only when they are numbers. The table is
   in SDS 07 §7.7a.

Also as planned (plan 3):

- `scoreSummary` also refuses an invalid stage id, which `assertedBy` would read as
  unset.
- The rule also refuses a `minimumCells` above 2147483647.
- The rule checks the cancellation token every 4096 cells inside a region, not only
  between regions.
- `validate` refuses a `classMeasurement` other than `"class"` when the classifier
  runs `object.threshold_classes`.

7. **The summary names its classifier, as built.** The `ScoreSummary` that
   `scoreSummary` returns carries the classifier stage's name and the class
   measurement, as `classifier()` and `classMeasurement()`. `toJson` writes them
   after `allred`, each only when it is not empty, so a saved total says what it was
   computed from.
8. **`Workspace::scoreSummary` checks the classifier, as built.** It refuses a `bins`
   or `classMeasurement` that does not fit an `object.threshold_classes` stage, with
   the check `object.score` uses, then calls the free function. The free function
   takes a `Store&`, which does not know a stage's rule, and stays unchecked.

### 6.5 Bindings

Following the cell-scoring bindings plan's spellings where it had them, re-based on
this design (that plan, `2026-12-11-cell-scoring-bindings.md`, is superseded):

- `StageDefinition(selects_objects=ObjectQuery(...), object_rule=ObjectRule(...))`,
  `pipeline` optional; `ObjectRule(name, parameters)` with constructors
  `ObjectRule.threshold_classes(measurement, cutoffs, classes, missing="skip")` and
  `ObjectRule.score(cells, classes, bins, prefix, *, positive_from=1,
  class_measurement="class", minimum_cells=1)`; `StageResult.objects_annotated`,
  `objects_skipped` appended.
- `SpatialPredicate.ANCHOR_INSIDE`.
- `Workspace.summarise(query=None, *, measurement=None, statistics=("count",),
  percentiles=(), bins=None, group_by=None, regions=None, **filters) -> dict`, the JSON
  form as a dict; `group_by` one of `"label"`, `("labels_of", stage)`, `"parent"`,
  `("regions_of", layer)`; and `Workspace.score_summary(query, classes, bins, *,
  positive_from=1) -> dict`.
- `"integrated"` in the measurement selection strings; `describe_operation` lists the
  rules.
- A new IHC example (`examples/ihc_scoring.py` with its manual): tissue, nuclei
  (the nucleus example's stages under a `cells` layer), cells with `H-DAB`, a
  `threshold_classes` stage with three cut-offs on `nucleus.plane.1.mean`, a
  `score` stage over the tissue layer with prefix `ki67`, then `summarise` grouped by
  the classes and `score_summary` for the slide, printed; the data-protection note the
  nucleus manual carries.

## 7. Verification

Object stages (`tests/workspace/test_object_stage.cpp`, `tests/run/test_slide_run.cpp`,
`tests/pipeline/test_operation_catalog.cpp`): the cell-detection design §8 list, plus:
a rule naming an undeclared layer or stage is refused at the gate naming both,
`source` included; `source` reads the named stage's assertion and not the producer's
value of the same name; a pre-cancelled token leaves the stage as it was and registers
no label; a refused run registers no label; the catalog JSON lists the two rules
with `"kind": "objectRule"` and every parameter, through the phase 0 oracle; the
record round-trips a `StringArray`.

Aggregates (`tests/storage/test_aggregate_query.cpp`): on a store of known objects,
every statistic against values computed by hand, including a percentile on an even
and an odd count and a histogram with values on the edges; each grouping, including an
object with two labels of one stage counted twice and an unlabelled one ungrouped;
`RegionsOf` with nested regions, two regions sharing an edge with cells whose
anchors lie along it (each counted exactly once), and a cell whose anchor centre lies
on a shared diagonal edge (counted once, pinned); an imported region without an
`area` measurement gets a density; density and area fraction with and
without a pixel size; every refusal; cancellation between regions; the JSON form
against a golden string; a selection of a million synthetic objects summarised within
a documented time.

Integrated intensity (`tests/algorithm/test_measure_intensity.cpp`,
`test_expand_cells.cpp`, the tiling harness): the sum against a hand count on a
synthetic plane at level 0 and at a level with scale 2; tile-size invariance; absent
compartment.

Scores (`tests/workspace/test_object_score.cpp`): a region layer of three regions,
one nested, over cells with hand-set bins: every figure against values computed by
hand, including H-score 0, 300 and a fractional one, the Allred table's boundaries at
1/100, 1/10, 1/3, 2/3 and the rounding of the intensity score; `minimumCells`
withholding; `bins` mismatch refused; staleness when the classify stage re-runs; the
summary equals the whole-layer region's figures.

Bindings: wheel builds; pytest covers each new method, `summarise` dict shape,
`score_summary`, the example on the test slides.

## 8. Documentation and traceability

- Requirements 0.28: UR-STG-14, UR-CLS-1, UR-CLS-2, UR-RES-22; UR-SEG-5 amended with
  integrated intensity; a "Changes in 0.28" paragraph; `docs/traceability.md` rows.
- SDS: 01 (`SpatialPredicate`), 03 (aggregate query, new section), 04 (definition,
  record version, runner object path, staleness of object stages), 05 (rule interface,
  catalog of rules, `StringArray`), 06 (`threshold_classes`, `score`, the integrated
  kind), 07 (`scores.hpp`), 08 (diagrams), 09 (`SlideRunResult`).
- `docs/algorithms/scoring.md`: the class rule, the region membership rule, the three
  score definitions with their references and the binned-intensity caveat.
- Roadmap 1.1, 1.6, 1.7, 1.8 marked done when merged; bindings README and the example
  manual.

## 9. Order of work

Four plans, each ending on a green suite and a merge the user decides:

1. Library: object stages, the rule interface (with `RuleContext::stageRule`, which
   plan 3 needs) and catalog, `threshold_classes`, `StringArray`, counters, record
   version, requirements UR-STG-14 and UR-CLS-1.
2. Library: `AnchorInside`, `AggregateQuery`, integrated intensity, UR-RES-22 and the
   UR-SEG-5 amendment.
3. Library: `object.score`, `scoreSummary`, `docs/algorithms/scoring.md`, UR-CLS-2.
4. Bindings: everything in §6.5 and the example, pinning the library after plan 3.

## 10. Left to the builder

- The stage record's exact JSON keys and version number; `sameDeclaration` compares by
  field so existing stages stay current.
- How `describe()` represents a rule's `kind` and which tile fields it omits, within
  the phase 0 JSON shape.
- The SQL for percentiles and histograms, within the stated exactness; whether
  `RegionsOf` with many regions batches the region cursor.
- Where the point-in-polygon routine for `AnchorInside` is shared with
  `polygon_predicates.cpp`.
- `ObjectView::measurement` resolution across several asserting stages: producer
  first, then the most recent stage, as stated; its implementation. As built (plan 1): not
  implemented, `ObjectView::measurement` reads the producer's value only (6.1).
- The JSON key names of `AggregateResult::toJson` and `ScoreSummary::toJson`, kept in
  one documented table. As planned (plan 3): the tables are SDS 03 §3.13 and
  SDS 07 §7.7a.

## 11. Calls made after the builder check

A reviewer read the draft as a builder and asked eight questions; none needed the
user, and each is settled above as follows.

1. **The membership point.** `Polygon::contains` semantics: the anchor pixel's centre
   by the even-odd rule, with exclusive ownership on shared edges pinned by test (§5).
2. **Which cells a score reads.** Only the cell layer inside the region, with the
   stage's visibility; the region selection's other filters do not carry over (§6.4).
3. **A selection polygon with region grouping.** Refused; the regions are filtered
   through the `regions` argument (§6.2).
4. **Staleness of a classified value.** `threshold_classes` gains `source`: an asserted
   measurement is read only from a named stage that is a declared dependency (§6.1).
   A selection's own label or measurement filters are not staleness edges, as for a
   layer read through a query today; a caller adds `dependsOn`.
5. **The pixel size for density.** An explicit argument at store level, forwarded by
   `Workspace::aggregate` (§6.2).
6. **A region's area.** Its polygon's area, never a measurement (§6.2).
7. **Labels at the gate.** `validate` is read-only; `prepare` registers (§6.1).
8. **Reading the classifier's record.** `RuleContext::stageRule` ships in plan 1
   (§6.1, §9). `RuleContext::objects()` returns a non-const source, since `query()` is
   not const.
