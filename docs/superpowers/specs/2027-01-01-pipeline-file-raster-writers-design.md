# A pipeline file refuses two stages writing one raster — design

Date 2027-01-01. A follow-up of the SlideRun raster-check design
(`2027-01-01-slide-run-raster-check-design.md`), from its final review.

**Intent.** Under ruling S47 a raster has one live writer until that stage's output is
discarded, so a pipeline file in which two stages name the same `writesRaster` can never run
to completion: the second stage is refused at its own gate after the first has run. Such a
file is refused when it is loaded instead, before any stage runs.

**Goals.** `PipelineFile::fromJson` refuses a file in which two stage records name the same
raster in `writesRaster`, in the parser's voice, naming the raster and both stages. The
refusal holds wherever the file is loaded (SlideRun, the bindings, the viewer).

**Non-goals.** Layers keep several writers by design (the registry's WriterIndex). The
runner's gate keeps its ownership check (`checkRasterOwnership`) for workspaces driven
without a file and for a raster written by a stage of an earlier run.

**Approaches.** Two: in the parser (chosen), beside its other structural refusals (repeated
names, undeclared references), so every loader sees it; or in SlideRun's step 1 next to the
check shipped in 0ec272b, narrower for no gain, since nothing needs a file with two writers
to be loadable.

**The parts.** The refusal: `PipelineFile: raster '<r>' is written by stages '<a>' and '<b>';
a raster has one writer` (the first two writers in file order), `InvalidArgumentError` as the
parser's other refusals, raised while the second stage is parsed. Documentation: the refusal
list in `pipeline_file.hpp`'s `fromJson` comment, SDS 09's "Refused by fromJson" paragraph,
the UR-SPA-3 traceability row of `test_pipeline_file.cpp`, the SlideRun raster-check design's
"As built" (the follow-up is done). Tests in `tests/run/test_pipeline_file.cpp`: the refusal
with its text; two stages writing different rasters still load and round-trip.

**Left to the builder.** Where the parser keeps each stage's written raster name (a member
of its StageEntry, or a scan of the records); the test fixture's shape.

## As built

`fromWorkspace` shares the stage path, so it refuses a workspace with two writers of one
raster as well (ruled during the task review): a file `fromJson` would refuse must not be
produced, and `fromJson(toJson(x))` must stay an equal file. The cost is that an abandoned
declaration blocks the export until one stage is redeclared with another raster (or with
none, when its rule or pipeline writes no raster), as the header and SDS 09 say.
