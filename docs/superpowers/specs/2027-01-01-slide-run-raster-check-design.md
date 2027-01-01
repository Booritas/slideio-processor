# SlideRun checks an object stage's written raster against its rule — design

Date 2027-01-01. A follow-up of the density rasters design
(`2027-01-01-density-rasters-design.md`), from its final review.

**Intent.** A pipeline file whose object stage and rule disagree on the written raster is
refused by `SlideRun` before any stage runs, as an unknown rule or bad parameters already
are, rather than failing at the stage's own gate after earlier stages have done their work.

**Goals.** The three disagreements the runner's gate refuses (the stage writes a raster the
rule does not; the rule writes one the stage does not declare; the declared type or plane
count differs) are refused in step 1, before the workspace is created or opened, naming the
stage, the raster and the rule in SlideRun's voice.

**Non-goals.** The rule's `validate` refusals (no cell size, no pixel size, the memory bound)
need a workspace context and stay at the gate. The runner's gate keeps its own check for
workspaces driven without a file.

**Approach.** One: extend `validateOperations` (step 1 of `src/run/slide_run.cpp`) after
each rule is built: read the stage record's `writesRaster` name, look the declaration up in
the file's `rasters`, and compare with `OperationCatalog::ruleWritesRaster`. The alternative,
running the rule's `validate` without a workspace, is not possible through the interface.

**The parts.** Refusal texts, `InvalidArgumentError` with `ErrorContext::stageName` set as
the other step-1 refusals: `SlideRun: stage '<s>' writes the raster '<r>', which its object
rule '<rule>' does not write`; `SlideRun: stage '<s>' uses the object rule '<rule>', which
writes a raster the stage does not declare with writesRaster`; `SlideRun: stage '<s>' writes
the raster '<r>' of type <T> with <n> plane(s); its object rule '<rule>' writes <U> with <m>
plane(s)`. Documentation: the step-1 paragraph of `slide_run.hpp`, SDS 09 step 1, a
traceability row under UR-SPA-3, the density design's "As built". Tests in
`tests/run/test_slide_run.cpp`: the three refusals with the workspace directory absent
afterwards; the existing density file still runs.

**Left to the builder.** Where in step 1 the check sits relative to the `createRule` loop
(after it, so a bad parameter set is refused first, as today); the helper that reads the
record's `writesRaster`.

**As built.** The follow-up on two stages writing the same raster is done in
`2027-01-01-pipeline-file-raster-writers-design.md`:
`PipelineFile::fromJson` refuses a file in which two stages name one raster in
`writesRaster`, since a raster has one writer.
