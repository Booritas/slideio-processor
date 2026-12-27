# Phase 0 follow-ups: design

Date: 2026-12-27. Status: draft for the user's approval.
Parent: `2026-12-26-phase0-mcp-foundations-design.md` (phase 0). This document resolves
the follow-ups that the phase 0 plans (library plans 1 and 2, bindings plan) left behind.
Nothing here changes the phase 0 interfaces except by addition; two phase 0 behaviours
change and are listed under "Behaviour changes".

## Intent

Phase 0 shipped with a list of defects and gaps found during review that were deferred
so the plans could land. The user asked for all of them to be addressed. They span three
repositories: SlideIO (`D:/Projects/slideio/slideio`), the library
(`D:/Projects/slideio/slideio-processor`) and the Python bindings
(`D:/Projects/slideio/slideio-processor-python`). The bindings pin the library, which
pins SlideIO, so the work lands in that order.

## Decisions the user made (2026-12-27)

1. Staleness of an import stage stays **path-only** (spec 6.5). A file rewritten under
   the same path is re-imported only when the user runs the stage again or marks it stale.
   The README already documents this; nothing changes.
2. A re-import **validates the file before discarding** the stage's prior objects, so a
   failed re-import keeps the old objects.
3. The missing-`SamplesPerPixel` defect is **fixed in SlideIO**, and both pins move.
4. The Python package keeps `slideio==2.11.1`: after the SlideIO fix merges to master,
   the user **republishes the 2.11.1 wheels** from the fixed master to the `2.11.1`
   branch of `Booritas/slideio-dist` (the bindings load SlideIO from that wheel, and
   their CI's `scripts/check_pins.py --online` requires the branch's last commit to be
   no older than the nested SlideIO commit). Plan 3 waits for that publication; users
   with a cached 2.11.1 wheel keep the old behaviour until they reinstall.

## Goals

- Every follow-up below is closed by code, a test, and where behaviour changes, a
  requirement and traceability update.
- No phase 0 public API is renamed or reordered; fields are appended.
- The three repositories end on green suites with the pins advanced.

## Non-goals

- Content-based staleness (decision 1).
- Resampling label masks to a level (phase 0 rule stays: exact size only).
- Any MCP server code (phase 1).
- SlideIO CI filter changes (its CI runs a subset of suites; the new test runs locally
  and in the processor's own tests through the pin).

## Anti-goals

- A fix that silently changes what a stage admits or writes without a requirement line
  and an acceptance test (the restriction fix below is exactly such a change and is
  therefore documented in UR and SDS).
- Hiding a failure: validate-before-discard must not turn a parse error into a
  silently kept-old-objects state without an error reaching the caller.

## Part A: SlideIO

**A1. SamplesPerPixel default.** `src/slideio/imagetools/tifftools.cpp` reads
`TIFFTAG_SAMPLESPERPIXEL` with `TIFFGetField` into a count initialised to 0 (around line
517-521, copied to `dir.channels` around line 596). When the tag is absent, the directory
reports 0 channels, and a greyscale TIFF written by Pillow with its defaults is refused
by the processor's label-mask import. The TIFF specification's default is 1. Fix: read
the tag with `TIFFGetFieldDefaulted` (or initialise the count to 1 and keep the plain
read), so an absent tag means one sample per pixel. `drivers/ndpi/ndpitifftools.cpp`
already falls back to 1 and is untouched.

Regression test in `src/tests/main/test_tifftools.cpp`, next to the existing
`scanTiffDir` tests that write a temporary TIFF with `TIFFSetField`: write an 8-bit
single-strip greyscale TIFF without setting `TIFFTAG_SAMPLESPERPIXEL`, scan it, assert
`channels == 1`. A second assertion opens it through `slideio::openSlide(path, "")` (the
GDAL driver name) and checks `getNumChannels() == 1`, which is the path the processor
uses.

Branch `fix/tiff-samples-per-pixel-default` from `master` (1ddadb4c). Build and test as
`.github/workflows/build-validation.yml` does: `python install.py -a conan -c release`,
`-a configure-only`, `-a build-only`, then `./run-tests.sh release`. Merging to master
and pushing are the user's call; the processor pins the fix commit either way.

## Part B: the library (slideio-processor)

**B1. Pin SlideIO** at the A1 commit (`extern/slideio`, from c56bd092; five upstream
commits since, all driver fixes). `./build.sh --rebuild-slideio`, full suite green.
`docs/requirements.md` UR-RES-21's "Limit: sample types" note gains one sentence: a TIFF
without `SamplesPerPixel` is read as one channel from this pin on.

**B2. Validate an import before discarding.** Today `StageRunner::execute()` discards
the prior output (`discardPriorOutput`, `stage_runner.cpp` ~922) and only then parses a
GeoJSON file (`GeoJsonImporter::import`, `geojson_import.cpp` ~220, whose pre-pass
resolves every label under Strict) or resolves a mask's declared labels
(`resolveMaskLabels` ~855). A malformed file or an unknown Strict label therefore
leaves the stage Failed with no objects.

Change: move the checks that need no write into `prepare()`:
- GeoJSON: a read-only `GeoJsonImporter::validate(store, path, policy, token)` that
  walks the file with the SAX reader exactly as the pre-pass does (parse errors,
  unsupported geometry counting, Strict label resolution against the vocabulary) but
  registers nothing and reads the policy from its argument, not the stored one. Called
  from `prepare()` beside `checkImportFile` (~250). `import()` keeps its own pre-pass
  (the file is read three times; acceptable, it is streamed).
- Label mask: `resolveMaskLabels` splits into a read-only Strict check, called from
  `prepareMaskImport` (~356), and the Permissive registration, which stays in
  `runMaskImport`.
- The error is a `StageError` in the refusal form `rethrowForStage` gives ("stage \"<name>\"
  cannot run: <cause>"), the cause naming the file and the label as today.
- The validation walk checks the cancellation token per feature like the import pass.
  A cancellation during validation raises `CancelledError` and leaves the status and
  objects as they were (nothing was started, so no Cancelled outcome is recorded); the
  runner's class comment says so, and a test with a token cancelled before `run()`
  pins it. A cancellation after the discard records Cancelled as today.

Behaviour change: a refusal in `prepare()` leaves the stage's status and objects as they
were (Pending on a first run, Complete with the old objects on a re-run), as a missing
file already does. The stage records no Failed outcome for it. Two tests change their
expectation (`ImportStage.StrictUnknownLabelFailsTheStageNamingIt`,
`StrictUnknownMaskLabelFailsTheStageNamingIt`: status unchanged, error names the label);
two tests are added: a re-run on a malformed GeoJSON file keeps the Complete status and
the old objects; a re-run with a new unknown Strict label keeps them too (model:
`AMissingFileFailsBeforeTheOldObjectsAreDiscarded`). Still failing after the discard, by
design and documented in the runner's class comment: a file that changes between
`prepare()` and `execute()`, unreadable mask pixels, writer-level faults.

Requirements: UR-RES-20's sentence "A file that is missing or cannot be opened shall be
refused before the objects of an earlier import are discarded" becomes "A file that is
missing, cannot be opened or parsed, or names a label a strict stage does not accept,
shall be refused before the objects of an earlier import are discarded", and its
acceptance line "an unknown label fails a strict stage with the stage, the file and the
label named" becomes "an unknown label is refused by a strict stage, before any discard,
with the stage, the file and the label named". UR-RES-21 inherits it ("on the terms of
UR-RES-20"). Traceability rows updated; "Changes in" entry; requirements version bump.

**B3. SlideRunResult counters.** `SlideRunResult` gains `stageLabelsRegistered(int32_t)`
and `stageFeaturesSkipped(int32_t)`, filled from `StageRunner::labelsRegistered()` /
`featuresSkipped()` where `stageObjectsImported` is filled (`slide_run.cpp` ~303-316;
`slide_run_result.cpp` Impl::Stage, accessors, `addStage`). Skipped stages report 0.
Out-of-range index behaves as the existing accessors do. Tests in
`tests/run/test_slide_run.cpp` next to the import assertions (~725-745). The phase 0 design's "three counters on the stage result" sentence (lines 375-376) and the
traceability intro for `tests/run` are now true; UR-API-2 holds no accessor list and is
not edited.

**B4. Consistent catalog descriptions.** `OperationCatalog::writeParameters`
(`operation_catalog.cpp` ~74-103), `StageRunner` (~519) and `workspace_summary.cpp`
(~173) read a factory with `parameterCount()` then `parameterAt(i)` in separate calls.
A factory whose descriptor set is swapped between the calls (the Python bindings swap a
snapshot on class redefinition) can answer with a mix of two sets or throw.

Change: `OperationFactory` gains one non-pure virtual, and `OperationCatalog` a by-name forwarder
`forEachParameter(const char* operation, visit, context)` (the catalog exposes no factory
getter):

```cpp
virtual void forEachParameter(void (*visit)(const ParameterDescriptor&, void*),
                              void* context) const;
```

whose default implementation loops `parameterCount()`/`parameterAt(i)` (third-party
factories keep working; no STL in the signature, UR-API-2). The three call sites switch
to it through a small internal helper. A factory that can swap its set overrides it to
pin one set for the whole visit. `parameterCount`/`parameterAt` stay public (the SDS
documents them). Residual, accepted: `writeDescription` reads the description, halo and
the other scalar fields through separate factory calls, so a redefinition that lands
during one `describe()` can still pair one declaration's text with the other's
parameters; both are valid schemas and the race is the caller's. Only the parameter
list (the part that could throw or mix keys) is pinned. This adds a virtual to an exported class: an ABI change, noted in the
"Changes in" entry; the library has no ABI promise before 1.0.

**B5. Restriction dilation at level 0.** A stage restricted to a layer admits objects
whose anchor lies up to one pixel of the run's level outside the layer's objects even when the layer was
written at level 0: `stage_runner.cpp` ~258-260 sets `halfStep = scaleOfLevel(coarsest
level) / 2`, which is 0.5 at level 0, and `layer_sources.cpp` ~131-174 dilates by
`ceil(halfStep / levelScale)` = 1. The SDS prose (`docs/superpowers/specs/sds/01-core.md`
~1718-1724 and `04-workspace.md` ~1340-1348) says the radius is 0 at level 0; the SDS
code sketch (`04-workspace.md` ~1106) matches the code. A probe confirmed it: a square
ending one row above a disc's top row admits the disc.

Change: `halfStep` is 0 when the layer's coarsest analysis level is 0 and unchanged
otherwise (a formula such as `(scale - 1) / 2` was rejected: level scales are ratios of
level widths, so real slides give 4.001 and the radius would drop at coarse levels).
Coarse-level behaviour does not move. The SDS sketch is corrected to the prose. Test: a level-0 restriction layer
whose object ends one row above an anchor does not admit it; one row later, it does
(`tests/workspace/`, next to the existing restriction tests). Requirement: UR-STG-3
(`docs/requirements.md`, the acceptance line about a `cells` stage restricted to a
`background` stage) gets the sentence "a
stage run at level 0 and restricted to a layer written at level 0 admits exactly the
anchors inside that layer's objects" in its acceptance (a stage run at a coarser level
keeps the rule that a touched mask pixel admits, so an anchor outside the object but in
the same coarse pixel is still admitted; that is unchanged and stays undocumented), and a "Changes in" entry names the fix. The user accepted this is a
behaviour change: a few edge objects stop being admitted.

**B6. Spec wording.** `2026-12-26-phase0-mcp-foundations-design.md` lines ~368-369:
"overrides it for one run" becomes "overrides it for every run of that `SlideRun`
object" (the library stores the override and never clears it; bindings ruling R7).

## Part C: the bindings (slideio-processor-python)

**C1. Pin** the library at the Part B commit; rebuild; suite green. Precondition: the
republished 2.11.1 wheels are on slideio-dist (decision 4); the plan's first step runs
`python scripts/check_pins.py --online` and stops if it fails.

**C2. `StageResult`** gains `labels_registered` and `features_skipped` after
`objects_imported` (B3); `toPython` appends them; test in `tests/test_slide_run.py`.

**C3. Python factory** overrides `forEachParameter` (B4): take the current snapshot
once, visit its descriptors. `parameterCount`/`parameterAt` remain. The parked
"describe() may mix two declarations" finding closes; a test redefines a class in a
thread while `describe()` loops and asserts every result is one of the two declared
schemas.

**C4. Import behaviour** (B2): `tests/test_import_stage.py` Strict-unknown-label tests
expect `StageError` with the status unchanged (PENDING on a first run) and no Failed
outcome; the fix-wave test "a failed re-import discards the old objects" becomes "a
failed re-import keeps the old objects and the Complete status"; README and the
`run_stage` docstring describe the new rule and the residual after-discard cases.

**C5. README** label-mask note: SlideIO at the new pin reads a Pillow greyscale TIFF
without `SamplesPerPixel`; the `tiffinfo={277: 1}` tip stays as advice for older
SlideIO builds.

**C6. Deferred review minors** (from the task reviews; each a small, self-contained
change, grouped by file):
- `operation.py`: parameter keys checked with `_is_text` (lone surrogates refused with
  `InvalidArgumentError`); duplicate `choices` refused; a non-empty `label_values` given
  with a pipeline is refused by `StageDefinition` (today validated then dropped).
- `python_operation.cpp`: `checkValue` refuses a key without a descriptor instead of
  accepting silently (unreachable today; a defensive `InvalidArgumentError`).
- `workspace.py`: `_mutation` renamed to `_exclusive` (it guards `describe()` reads
  too); the `StageInfo` docstring says a format 1 or 2 store opened read-only gives
  `outcome == ""` and `counters is None`; `StageRunResult` docstring says the import
  counters are 0 before a run and after a failed one; `roi_from_geojson` docstring says
  later polygon features are ignored; re-wrap the two long lines Task 4 left.
- `run.py` / `slide_run.cpp`: one shared busy-message constant for `run()` and
  `import_path` ("SlideRun: a run of this object is in progress"); drop the GIL
  `call_guard` on `import_path` (two string copies); `StageResult` docstring unchanged
  otherwise.
- README: an import stage's relative path is recorded as given and resolves against
  the working directory of the process that runs the stage.
- Tests: `test_run_stage_progress_raises` asserts `CANCELLED`; the Task 6 refusal
  cases match the Python messages (`got ''`); `objects_imported == 0` for a pipeline
  stage; the busy test joins the worker and asserts its run succeeded; rename
  `test_import_path_overrides_the_file_for_one_run`; a described `unit` reaches
  `x-unit`; a LABELS class with parameters lists `targetLayer` last; declaration cases
  match the key `'m'`; `roi_from_geojson` tests for a hole's flag and for a
  FeatureCollection whose first feature is a point (refused naming "polygon").
- Known loss: a handful of Minor findings from the Task 2, 5 and 7 reviews were deleted
  with the ledger before this list was written (two test-coverage items, three import
  items, one error-prefix item). They are not recoverable and are not pursued.

## Approaches considered

- **Catalog consistency (B4):** (a) a visitor virtual with a default loop (chosen:
  no STL, no ownership question, third-party factories unaffected); (b) a
  pointer-plus-count virtual (rejected: the array must outlive a swap, so a factory
  could never free an old set); (c) a bindings-only thread-local pin set in
  `parameterCount` and read by `parameterAt` (rejected: hidden state across calls).
- **Validate-before-discard (B2):** (a) validation in `prepare()` (chosen: matches
  the missing-file rule and keeps `execute()` as it is); (b) import into a scratch
  layer and swap (rejected: the store has no layer swap, and provenance edges would
  need rewriting).
- **Restriction (B5):** fix the code to the prose (chosen) versus fix the prose to the
  code (rejected: a one-pixel margin at full resolution admits objects with no pixel
  inside the restriction, which no user would expect).

## Constraints

- Build and test commands: SlideIO as in its CI workflow; library `./build.sh
  --skip-slideio` (or `--rebuild-slideio` for B1) then `./run-tests.sh`; bindings the
  wheel-rebuild-then-pytest command in its CLAUDE.md. One build or suite at a time.
- Message conventions and the GIL rule of the bindings CLAUDE.md; the library's
  `-Werror` CI; no STL in exported signatures (UR-API-2).
- No merge or push without the user's say; branches per repository.

## Left to the builder

- Exact names of the internal helper for B4 and of the validation functions in B2.
- Where the level-0 restriction test lives among the existing restriction tests.
- The order of C6 items within the bindings plan.

## Order of work

Plan 1: Part A (one task). Plan 2: Part B (B1 first, then B2-B6). Plan 3: Part C.
Each plan is written and executed subagent-driven once the previous one's commit exists.
