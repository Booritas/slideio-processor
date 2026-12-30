# Propagation seed step Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A propagation step whose origin is a nucleus pixel costs only its length, in the helper, the reference, the tests and every statement of the rule.

**Architecture:** One conditional in `detail::propagateLabels`'s relaxation (and the test reference), new tests pinning it at the helper and the operation, re-measured expectations where tests drew dark nuclei, and the seven document sites.

**Tech Stack:** C++17, GoogleTest via `./run-tests.sh -R`, MSVC locally (GCC/Clang -Werror on CI).

**Spec:** `docs/superpowers/specs/2026-12-30-propagation-seed-step-design.md`; base rule `docs/superpowers/specs/2026-12-30-cell-propagation-design.md` §4.

## Global Constraints

- Branch `feat/propagation-seed-step` over main a196cce. Build/test: `./run-tests.sh -R '^algorithm\.(ExpandCells|PropagateLabels)\.'` and `-R '^workspace\.ExpandCellsStage\.'`; one run at a time. Commit by explicit paths; never stage `build.log`, `tmp/`, `docs/algorithms/tissue-detection.md`; no push, merge or branch change.
- Rule: cost(p → q) = Δd when p is a nucleus (seed) pixel; otherwise √(Δd² + (w · ΔI)²) with the existing non-finite and weight-0 cases. Distance mode byte-identical; no parameter change.
- Every changed expectation is explained in the commit message with the old and new cost.
- AI-generated code is human-reviewed before merge; say so in reports.

## Review Focus

- A seed whose own sample is NaN: still a seed, still cost 0, steps out cost Δd (the existing `PropagateLabels` NaN-on-a-seed test must still pass unchanged).
- A nucleus pixel adjacent to another nucleus's pixel: no relabelling (seeds keep their anchor); the new rule adds no path through a foreign nucleus.
- Weight 0 unchanged (octagon test).
- The dim-gap test's border: unchanged if its nuclei were drawn at the cytoplasm's value; if not, the new border is re-derived from the rule, not from a run.

---

### Task 1: Helper, reference, tests

**Files:**
- Modify: `src/algorithm/detail/propagate_labels.cpp` (relaxation), `src/algorithm/detail/propagate_labels.hpp` (comment), `tests/algorithm/test_propagate_labels.cpp` (reference + test), `tests/algorithm/test_expand_cells.cpp` (new test; re-measured pins), `tests/workspace/test_expand_cells_stage.cpp` (re-measured pins if any)

- [ ] **Step 1: Failing tests.** `PropagateLabels.SeedStepCostsItsLength`: 7×7 flat plane 0.0, one seed at (3,3) with `plane = 1000.0`, weight 1, maximum 1.5: the 4 side neighbours are labelled (cost 1), the diagonals (√2 ≈ 1.41) too, nothing at distance 2; with the old rule nothing but the seed. Also assert `referenceLabels` equals the helper on this input. `ExpandCells.PropagationDarkNucleusGrowsLikeAPaleOne`: one disc nucleus of radius 4 in a flat plane of 1.0, run once with the plane at 1.0 on the nucleus and once at 1000.0 there, at weights 0, 1, 1000 (radius 12): the cell pixel sets are equal (and the nucleus means differ, proving the planes differ).
- [ ] **Step 2: Run** both filters; the two new tests fail.
- [ ] **Step 3: Implement.** In the relaxation: `const bool differs = weighted && seeds[pixel] == -1;` (as built: no finite check, since a popped pixel that is not a seed always has a finite sample); same clause in `referenceLabels`. Header comment: "A step out of a seed pixel costs d: the seed's own sample is not compared." Re-run; re-measure any pin that changes (the stage test's discs are 235 grey levels darker than the tissue, so at weight 0.01 the first step cost 2.35 → 1; the "falls from 100 at a disc's rim" texture test; the working-set "propagation-sparse" input; the tiling test at weight 20 on the sine texture if nuclei were drawn on it): for each, derive the new expectation from the rule where the test is closed-form, else explain the measured change in the commit.
- [ ] **Step 4: Run** `^algorithm\.(ExpandCells|PropagateLabels)\.`, `^workspace\.ExpandCellsStage\.`, `^algorithm\.ws\.WorkingSetSegment\.`: pass.
- [ ] **Step 5: Commit** the five files → `fix(algorithm): a propagation step out of a nucleus costs its length; dark nuclei grow like pale ones`.

### Task 2: Documents

**Files:**
- Modify: `docs/superpowers/specs/2026-12-30-cell-propagation-design.md` §4, `include/slideio/processor/algorithm/segment/segment.hpp` (~1659, ~1959), `src/algorithm/segment/expand_cells.cpp` (~793 descriptor), `docs/superpowers/specs/sds/06-algorithm.md` (~2825), `docs/algorithms/cell-propagation.md` §2 and §3, `docs/requirements.md` (UR-SEG-16 ~1023), `docs/traceability.md` (rows for the two new tests, in the files' declared-ID format)

- [ ] **Step 1:** Each site states the origin clause in its own voice (one sentence), and §3 of the algorithm note explains why: a nucleus is a seed, its stain is not the landscape; the weight rule w ≈ R / (2 · contrast) concerns the cytoplasm's contrast only. The 0.92/0.051 measurement may be cited as the motivating case, labelled synthetic and from the bindings' example.
- [ ] **Step 2:** `./run-tests.sh -R '^algorithm\.ExpandCells\.'` (header compiles); `grep -n "costs its length\|costs d" ` over the sites finds each.
- [ ] **Step 3: Commit** → `docs: propagation's step out of a nucleus costs its length, at every statement of the rule`.
