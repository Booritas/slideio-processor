# Cell scoring in the Python bindings Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** The bindings expose object stages, `object.threshold_classes`, `segment.expand_cells` and the new counters, and a worked IHC example runs tissue, nuclei, cells and scoring end to end on a slide and prints counts per class.

**Architecture:** The bindings flatten a Python `StageDefinition` dataclass into one native `_declare_stage` call; that call learns two optional arguments, a selection query and a rule, and stops requiring a pipeline. Rule parameters travel as JSON text, parsed natively with `OperationParameters::fromJson` (library plan `2026-12-11-object-stages.md`, Task 2). Counters append to the existing positional tuples. The example is a new script beside `nucleus_segmentation.py` that imports that script's helpers by path and declares the tissue, cells, nuclei layer hierarchy the parent edge needs.

**Tech Stack:** pybind11 3.1.0, Python 3.12 in the conda env `slideio`, pytest from an empty directory outside the checkout (`D:/Projects/slideio/sp-pytest-run`), the processor pinned as the git submodule `extern/slideio-processor`. Build: `$env:SLIDEIO_INSTALL_DIR='D:/Projects/slideio/slideio-processor/build/slideio-install/release'`, `SLIDEIO_PROCESSOR_PYTHON_TEST_HELPERS=1`, `python -m pip wheel . --no-deps -w dist`, install with `--no-deps --ignore-installed` (the env's dist-info lacks a RECORD). Repository `D:/Projects/slideio/slideio-processor-python`, branch `feat/cell-scoring` from `main`.

**Spec:** `D:/Projects/slideio/slideio-processor/docs/superpowers/specs/2026-12-11-cell-detection-design.md`, sections 5.1, 6, 7, 8 (bindings), 9, 11. The spec's section 7 is corrected here in three places the grounding found: `pixel.stain_deconvolution` takes `vectors` and `stainName<i>`, not a `stains` preset; `classes` is a comma-separated string (no string arrays exist); `setDoubleArray` takes a pointer and a count.

## Global Constraints

- Prerequisite: processor `main` holds both library plans merged; Task 1 pins that commit. Nothing here changes the library.
- Every store or workspace call runs with the GIL released; names, never ids, cross the boundary (CLAUDE.md "Workspaces and results").
- Positional tuples between C++ and Python: new fields are appended, never inserted; dataclass field order follows.
- Data protection: the example's manual carries the nucleus manual's note (slide paths and the slide id reach logs and exports; keep them under the deployment's HIPAA Security Rule and GDPR controls; choose a `--slide-id` that identifies no patient).
- Tests run against the installed wheel from outside the checkout; a wheel rebuilt under the same version needs `--ignore-installed`.
- Commit after every task; never push or merge without the user's say.

## Review Focus

1. A `StageDefinition` with neither a pipeline nor a rule, or with both, must be refused in Python with a message naming the stage, before any native call (Task 2 `test_object_stage_definition_rules`).
2. A workspace made by `nucleus_segmentation.py` (nuclei directly under the pixel layer) opened by the IHC example: the layer declaration must fail with the library's "another kind or parent" message rather than silently growing cells without edges (Task 4 `test_refuses_a_workspace_with_the_old_hierarchy`).
3. `ws.count(layer, label=...)` on a class name before the scoring stage ran raises "no label named"; the example must only count after the stage is Complete (Task 4 `test_counts_follow_the_stage`).
4. The `labels` CSV column must carry the asserted class so a reader can score from the export without the workspace (Task 4 `test_csv_has_the_class_label`).
5. A rerun of the example with new `--cutoffs` on the same workspace must rerun only the scoring stage (Task 4 `test_rerun_with_new_cutoffs_rescores_only`).

---

### Task 1: Pin the library and surface the new counters

**Files:**
- Modify: `extern/slideio-processor` (submodule pointer), `src/stages.cpp:179-231` (`StageRunRow`, `runStage`), `src/slide_run.cpp:23-36` (`toPython`), `slideio_processor/workspace.py:64-82` (`StageRunResult`), `slideio_processor/run.py:59-77` (`StageResult`), `README.md` "Counts" bullet (lines ~290-294)
- Test: `tests/test_run_stage.py` (`_COUNTS`, line ~558), `tests/test_slide_run.py` (`test_stage_result_has_the_counts`, line ~318)

**Interfaces:**
- Consumes: `StageRunner::objectsAnnotated()`, `objectsSkipped()`; `SlideRunResult::stageObjectsAnnotated(i)`, `stageObjectsSkipped(i)`.
- Produces: `StageRunResult` and `StageResult` gain `objects_annotated: int` and `objects_skipped: int` as their last two fields; the native tuples grow by two trailing ints.

- [ ] **Step 1: Pin**

```bash
git checkout -b feat/cell-scoring main
git -C extern/slideio-processor fetch origin main && git -C extern/slideio-processor checkout <sha of processor main with both plans>
git add extern/slideio-processor && git commit -m "build: pin slideio-processor to <short sha> (main: segment.expand_cells, object stages, object.threshold_classes)"
```

- [ ] **Step 2: Write the failing tests**

```python
# tests/test_run_stage.py
def test_counts_include_annotated_and_skipped(nuclei_workspace):
    result = nuclei_workspace.run_stage("nuclei")   # a pipeline stage counts nothing
    assert (result.objects_annotated, result.objects_skipped) == (0, 0)
# tests/test_slide_run.py: extend test_stage_result_has_the_counts with the two fields == 0
```

- [ ] **Step 3: Run them to verify they fail**

Run (from `D:/Projects/slideio/sp-pytest-run`): `python -m pytest <repo>/tests/test_run_stage.py <repo>/tests/test_slide_run.py -q -p no:cacheprovider`
Expected: AttributeError on `objects_annotated`.

- [ ] **Step 4: Implement, rebuild the wheel, install**

- [ ] **Step 5: Run the tests to verify they pass**

Run: `python -m pytest <repo>/tests -q -p no:cacheprovider`
Expected: all pass (330 before this plan, plus the new ones).

- [ ] **Step 6: Commit**

```bash
git add src slideio_processor README.md tests
git commit -m "feat: StageRunResult and StageResult carry objects_annotated and objects_skipped"
```

### Task 2: Object stages from Python

**Files:**
- Modify: `src/stages.cpp` (`DefinitionNames` 68-81, `declareStage` 92-114, `_declare_stage` 245-277 and its `py::arg` list), `slideio_processor/stages.py` (`StageDefinition` 386-448, `_declare` 481-494, a new `ObjectRule` dataclass beside `RefineAction`), `slideio_processor/__init__.py` (`__all__`), `README.md` "Workspaces" (a new "### Object stages" subsection after "### Refining objects")
- Test: `tests/test_stages.py`

**Interfaces:**
- Consumes: `StageDefinition::selectsObjects(const ObjectQuery&)`, `objectRule(const char*, const OperationParameters&)`, `OperationParameters::fromJson(const char*)`, `buildQuery` (`src/queries.cpp:64-88`).
- Produces, Python:
```python
@dataclasses.dataclass(frozen=True)
class ObjectRule:
    """A rule an object stage runs over its selection, by catalog name with its parameters."""
    name: str
    parameters: Mapping[str, Any] = MappingProxyType({})   # values as PipelineSpec.add accepts them (bool, int, float, str, list of numbers)
    def to_dict(self) -> dict: ...
    @staticmethod
    def threshold_classes(measurement: str, cutoffs: Sequence[float], classes: Sequence[str], missing: str = "skip") -> "ObjectRule":
        """object.threshold_classes; `classes` is joined with commas (a name must not contain one)."""
```
  `StageDefinition.pipeline` becomes `Optional[PipelineSpec] = None`; new fields `selects_objects: Optional[ObjectQuery] = None`, `object_rule: Optional[ObjectRule] = None`. `__post_init__` refuses, with `ValueError` naming the stage: a pipeline together with a rule or a selection (`"stage 'x': a pipeline and an object rule are exclusive"`), a rule without a selection or a selection without a rule (`"stage 'x': selects_objects and object_rule go together"`), neither (`"stage 'x': give a pipeline or an object rule"`), `writes_layers`/`writes_raster` on an object stage (`"stage 'x': an object stage writes no layer or raster"`), and applies `_raster_query`'s checks to `selects_objects` (layer required, no limit, no include_in_flight). `_declare` passes `spec` as `None` for an object stage plus `selects_objects=(query._native() tuple or None)` and `object_rule=(name, json.dumps(parameters)) or None`.
- Native: `_declare_stage(..., restrict_to_layer, selects_objects, object_rule)`; with `object_rule` given, `declareStage` skips `definition.pipeline(spec)`, calls `definition.selectsObjects(buildQuery(ws, args))` and `definition.objectRule(name, OperationParameters::fromJson(json))`; errors surface as today's exceptions.
- `StageInfo.record` for an object stage contains the two keys (no change needed; test it).

- [ ] **Step 1: Write the failing tests** (in `tests/test_stages.py`, with the `nuclei_workspace` fixture; the blob discs carry `centroid.x`)

```python
def test_object_stage_definition_rules():            # the four ValueError texts; ObjectRule.threshold_classes builds {"measurement":..., "cutoffs":[...], "classes":"a,b", "missing":"skip"}
def test_declare_and_run_an_object_stage(nuclei_workspace):
    rule = ObjectRule.threshold_classes("centroid.x", [200, 400], ["left", "middle", "right"])
    info = ws.declare_stage(StageDefinition("score", selects_objects=ObjectQuery(layer="nuclei"), object_rule=rule))
    assert '"objectRule"' in info.record and '"selectsObjects"' in info.record
    result = ws.run_stage("score")
    assert (result.objects_written, result.objects_annotated, result.objects_skipped) == (0, 9, 0)
    assert ws.count(layer="nuclei", label="left") == 3
def test_object_stage_redeclared_with_new_cutoffs_is_stale(nuclei_workspace):   # redeclare with [400, 500]: stage_info("score").stale is True; run; count("left") == 6
def test_object_rule_name_must_be_registered(nuclei_workspace):   # ObjectRule("pixel.gaussian_blur", {}) -> the library's "is a pixel operation, not an object rule" surfaces as InvalidArgumentError
```

- [ ] **Step 2: Run them to verify they fail**

Run: `python -m pytest <repo>/tests/test_stages.py -q -p no:cacheprovider`
Expected: ImportError on `ObjectRule`.

- [ ] **Step 3: Implement, rebuild, install**

- [ ] **Step 4: Run the tests to verify they pass**

Run: `python -m pytest <repo>/tests -q -p no:cacheprovider`
Expected: all pass.

- [ ] **Step 5: Commit**

```bash
git add src slideio_processor README.md tests
git commit -m "feat(stages): object stages: a StageDefinition may select objects and run an ObjectRule instead of a pipeline"
```

### Task 3: Cells from Python

**Files:**
- Test: `tests/test_expand_cells.py` (new)
- Modify: `README.md` "Workspaces" (a "### Growing cells" subsection: the layer hierarchy, the `nuclei` and `limit` bindings, the measurement names, `containsEdges`), `CLAUDE.md` "Workspaces and results" (one entry each for object stages and cells)

**Interfaces:**
- Consumes: `segment.expand_cells` through `PipelineSpec.add` (no binding change: parameters are ints and strings), `Workspace.declare_layer(name, parent=...)`, `StageRunResult.edges_asserted`.

- [ ] **Step 1: Write the failing tests** (a workspace on `blob_slide`; layers `cells` under the pixel layer and `nuclei` under `cells`; the nuclei stage is `support.workspaces.nuclei_definition()` with `writes_layers=("nuclei",)`)

```python
def test_cells_grow_from_nuclei_with_parent_edges(blob_slide, tmp_path):
    # cells stage: PipelineSpec().add("pixel.colour_convert", **{"from": "Rgb", "to": "Grey"}).add("segment.expand_cells", nuclei="nuclei", radiusPx=10, maximumNucleusSizePx=120, targetLayer="cells")
    # StageDefinition("cells", spec, writes_layers=("cells",), reads_layers_as_raster={"nuclei": ("nuclei", LayerRasterContent.OBJECT_ANCHOR)})
    # result.objects_written == 9 and result.edges_asserted == 9; ws.count(layer="cells") == 9
    # a cell record's measurements hold "nucleus.area", "cytoplasm.area", "nucleus.fraction", "nucleus.plane.0.mean", "cytoplasm.plane.0.mean", "cell.plane.0.mean"; nucleus.fraction between 0 and 1
def test_cells_without_edges_in_the_flat_hierarchy(blob_slide, tmp_path):   # nuclei beside cells, containsEdges=False: 9 cells, edges_asserted == 0
def test_cells_with_edges_refuse_the_flat_hierarchy(blob_slide, tmp_path):  # containsEdges default: StageError whose message contains "is not a proper ancestor"
```

- [ ] **Step 2: Run them to verify they fail or pass**

Run: `python -m pytest <repo>/tests/test_expand_cells.py -q -p no:cacheprovider`
Expected: pass once Task 1's pin is in; a failure here is a library or binding fault to fix before going on.

- [ ] **Step 3: Write the README and CLAUDE.md entries**

- [ ] **Step 4: Commit**

```bash
git add tests/test_expand_cells.py README.md CLAUDE.md
git commit -m "test: cells grow from nuclei through the bindings; docs for object stages and cells"
```

### Task 4: The IHC example

**Files:**
- Create: `examples/ihc_cell_scoring.py`, `examples/ihc_cell_scoring.md`
- Modify: `README.md` "Examples" (a bullet after `nucleus_segmentation.py` linking the manual)
- Test: `tests/test_example_ihc_cell_scoring.py` (new; the loader pattern of `test_example_nucleus_segmentation.py:8-26`)

**Interfaces:**
- Consumes: `examples/nucleus_segmentation.py` helpers, imported by path (`importlib.util.spec_from_file_location` on the sibling file): `driver_for`, `coarse_level`, `pixel_size_um`, `parse_roi`, `tissue_minimum_px`, `tissue_stage`, `nuclei_parameters`, `resolve_threshold`, `chain_halo_px`, `tile_size_px`, `print_progress`, `save_overlay`, `workspace_pixel_size`.
- Produces: a script with CLI `slide`, `--driver`, `--scene`, `--workspace` (required), `--out` (required), `--roi x,y,w,h`, `--pixel-size-um`, `--slide-id`, `--overlay`, the nucleus size options of the nucleus example it reuses (`--nucleus-diameter-um`, `--max-nucleus-size-um`, `--min-area-um2`, the threshold options), plus `--cell-radius-um` (5.0), `--compartment {nucleus,cytoplasm}` (nucleus), `--cutoffs` (comma-separated DAB optical-density values, ascending, default `0.2`), `--classes` (comma-separated names, one more than the cut-offs, default `negative,positive`), `--missing {skip,<class>}` (skip).
  Stages, in order, each skipped when Complete and not stale:
  1. `tissue` at `coarse_level(scene, 32.0)`, brightfield, as the nucleus example.
  2. `nuclei` at level 0 with the nucleus example's chain except the deconvolution: `.add("pixel.stain_deconvolution", vectors=HDAB, stainName0="Hematoxylin", stainName1="DAB")` with `HDAB = [0.650, 0.704, 0.286, 0.268, 0.570, 0.776]`; plane 0 (haematoxylin) is thresholded as before; `restrict_to_layer="tissue"`.
  3. `cells` at level 0: the same deconvolution, then `segment.expand_cells` with `nuclei="nuclei"`, `radiusPx = max(1, round(cell_radius_um / pixel_um))`, `maximumNucleusSizePx = max(2, round(max_nucleus_size_um / pixel_um))`, `limit="tissue"`, `targetLayer="cells"`; `reads_layers_as_raster={"nuclei": ("nuclei", OBJECT_ANCHOR), "tissue": ("tissue", MEMBERSHIP)}`, `writes_layers=("cells",)`. Tile size from `tile_size_px(halo)` with halo `maximumNucleusSizePx + 2 * radiusPx`, taking the smaller of this and the nuclei chain's.
  4. `score`: `selects_objects=ObjectQuery(layer="cells")`, `object_rule=ObjectRule.threshold_classes(f"{compartment}.plane.1.mean", cutoffs, classes, missing)`.
  Layers: `declare_layer("tissue")`, `declare_layer("cells", parent="tissue")`, `declare_layer("nuclei", parent="cells")`; the library's refusal on a workspace with another layout propagates (Review Focus 2).
  Output: `cells.geojson`, `cells.csv` (the `labels` column carries the class), `ihc_pipeline.json`; printed: cells total, count per class (via `ws.count(layer="cells", label=name)` after `score` is Complete), positive fraction = cells in the last class over scored cells for two classes, and for more than two an H-score `sum(k * count_k) / scored * 100`; `--overlay` draws cell outlines coloured per class from the GeoJSON `labels` property if the exporter writes one, else green.
- The manual mirrors `nucleus_segmentation.md`'s headings: Requirements, Quick start, What the script does (stages, the layer hierarchy, the compartments), Output, Choosing the cut-offs (calibrate per marker, scanner and protocol; DAB optical density; nuclear versus membrane markers), Size options, Workspace and re-runs (re-scoring reruns only `score`), Reusing the settings, Troubleshooting (the old-hierarchy workspace message; a label not found before scoring), Option reference.

- [ ] **Step 1: Write the failing tests**

An `ihc_slide` fixture: 600 x 600, white background, a pale tissue square (235, 225, 230) from (60, 60) to (540, 540), 25 nuclei of radius 6 on a grid inside it: 15 blue (70, 40, 120) and 10 brown (110, 60, 20); saved as a PNG as `stained_slide` is; run with `--pixel-size-um 1.0 --nucleus-diameter-um 10 --max-nucleus-size-um 20 --cell-radius-um 3`.

```python
def test_runs_end_to_end_and_scores(ihc_slide, tmp_path):      # out/cells.geojson exists; printed counts: 25 cells, positive == 10, negative == 15 (parse stdout or return value; expose a `summary` dict from main for the test)
def test_csv_has_the_class_label(ihc_slide, tmp_path)           # cells.csv labels column holds "positive"/"negative" per row
def test_rerun_with_new_cutoffs_rescores_only(ihc_slide, tmp_path)   # second main() with --cutoffs 9.0: only "score" reran (StageInfo of tissue/nuclei/cells Complete and not stale before the run; counts: positive 0)
def test_counts_follow_the_stage(ihc_slide, tmp_path)           # ws.count(layer="cells", label="positive") raises InvalidArgumentError before any run; after main(), it equals 10
def test_refuses_a_workspace_with_the_old_hierarchy(stained_slide_from_nucleus_test, tmp_path)   # run nucleus_segmentation.main on a workspace, then ihc main on the same path: error mentioning "another kind or parent"
def test_three_classes_print_an_h_score(ihc_slide, tmp_path)    # --cutoffs 0.2,0.4 --classes neg,weak,strong: summary has "h_score" between 0 and 200
```

- [ ] **Step 2: Run them to verify they fail**

Run: `python -m pytest <repo>/tests/test_example_ihc_cell_scoring.py -q -p no:cacheprovider`
Expected: the example file is missing.

- [ ] **Step 3: Write the script and the manual**

- [ ] **Step 4: Run the tests to verify they pass**

Run: `python -m pytest <repo>/tests -q -p no:cacheprovider`
Expected: all pass. Then run the script by hand once on a real IHC slide if one is available, with `--roi` and `--overlay`, and look at the overlay; record in the commit message that it was or was not run on a real slide.

- [ ] **Step 5: Commit**

```bash
git add examples/ihc_cell_scoring.py examples/ihc_cell_scoring.md README.md tests/test_example_ihc_cell_scoring.py
git commit -m "feat(examples): ihc_cell_scoring.py grows cells from nuclei and scores them by DAB cut-offs per compartment"
```

### Task 5: Follow-ups recorded, CI green

**Files:**
- Modify: `CLAUDE.md` (the follow-ups list, if it has one; else `README.md`'s last section): asserted labels and measurements are not readable per object from Python (`ObjectRecord` carries the producer's only); the `labelFilter` and `attachment` query filters are not exposed; an H-score report kind is a library follow-up.

- [ ] **Step 1: Write the notes**

- [ ] **Step 2: Run the whole bindings suite one last time and check the pins**

Run: `python scripts/check_pins.py` then `python -m pytest <repo>/tests -q -p no:cacheprovider`
Expected: pins consistent; all pass.

- [ ] **Step 3: Commit**

```bash
git add CLAUDE.md README.md
git commit -m "docs: cell scoring follow-ups"
```
