# Score summary follow-ups Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A `ScoreSummary` names the classifier and the measurement it was computed from, and `Workspace::scoreSummary` refuses a `bins` or `classMeasurement` that does not fit an `object.threshold_classes` classifier, the way the `object.score` rule already does.

**Architecture:** Task 1 extends the pimpl `ScoreSummary` with two text fields that `scoreSummary()` fills from the store's stage name and its `classMeasurement` argument, written to the JSON when set. Task 2 moves the rule's classifier check into a shared helper under `src/workspace/detail/` and adds `Workspace::scoreSummary`, a thin member that runs the check against the stage's definition and calls the free function on `store()`, as `Workspace::aggregate` does. The bindings switch to the member in a later bindings task, after this plan is merged.

**Tech Stack:** C++17, MSVC Release build via `./build.sh`, GoogleTest via `./run-tests.sh [-R <regex>]` (Git Bash), rapidjson for the JSON.

**Spec:** `docs/superpowers/specs/2026-12-28-scoring-chain-design.md` §6.4 (the slide total) and SDS 07 §7.7a (`docs/superpowers/specs/sds/07-reporting.md`, `ScoreSummary` and `scoreSummary`); the plan-4 final review of the bindings named both follow-ups.

## Global Constraints

- Branch `feat/score-summary-followups` from `main` (29e9c65 + this plan's commit). Public API is added, never renamed or reordered. Public headers carry no `std::string`/`std::optional` in signatures (the ABI check): the new accessors return `const char*`.
- Build: `./build.sh` (Release; see `./build.sh --help`); tests: `./run-tests.sh -R <regex>` for a subset, `./run-tests.sh` for the suite (2145 tests on 29e9c65; 100 % pass). One build or test run at a time on the host (two cmake runs at once crash). `-Werror` is on in CI: no new warnings.
- Error texts start with the operation: `scoreSummary: ...`, `Workspace::scoreSummary: ...`, as the neighbours do; `InvalidArgumentError` for refusals.
- Documentation moves with the code in the same task: SDS 07 §7.7a (key table and the `scoreSummary` section), SDS 04's `Workspace` member list where `aggregate` is described, `docs/algorithms/scoring.md` §6, the design's §6.4 "as built" block, and `docs/traceability.md` when a test file is added.
- Commit by explicit paths; never push or merge.

## Review Focus

1. A summary built by `ScoreSummary::fromCounts` has no classifier: `classifier()` and `classMeasurement()` return `""` and `toJson` writes neither key, so the existing goldens hold (Task 1 `ToJsonGolden` unchanged, `FromCountsHasNoClassifier`).
2. `scoreSummary()` on a store whose stage has no name record still works and names what the store returns (Task 1: the store fixture asserts the name `"classify"`).
3. `Workspace::scoreSummary` with a classifier that is not `object.threshold_classes` (a Python rule or an imported stage) makes no check and returns the summary (Task 2 `OtherClassifiersAreNotChecked`).
4. `Workspace::scoreSummary` with an undeclared `classes` id refuses naming the operation, not with a crash in `definition()` (Task 2 `Refusals`).
5. The `object.score` rule's refusal texts do not change after the helper extraction (Task 2: the existing rule tests pass unchanged).

---

### Task 1: The summary names its classifier

**Files:**
- Modify: `include/slideio/processor/reporting/scores.hpp` (accessors after `allred()` ~201; the `toJson` doc ~203-213; `scoreSummary` doc ~220-249), `src/reporting/scores.cpp` (`Impl` ~24-35; `toJson` ~145-180; `scoreSummary` ~184-225), `docs/superpowers/specs/sds/07-reporting.md` (key table ~714-726; `scoreSummary` section ~731-760), `docs/algorithms/scoring.md` (§6 ~138-150), `docs/superpowers/specs/2026-12-28-scoring-chain-design.md` (§6.4 as-built block: one numbered item).
- Test: `tests/reporting/test_scores.cpp` (`ToJsonGolden` ~228; `ScoreSummaryStore` fixture ~262-; `NamesTheStage` ~381).

**Interfaces:**
- Consumes: `StageStateReader::name(StageId) -> const char*` (`include/slideio/processor/storage/stage_state_reader.hpp:76`) through `store.stageStates()`.
- Produces: `const char* ScoreSummary::classifier() const noexcept;` (the stage name `scoreSummary()` read, `""` otherwise) and `const char* ScoreSummary::classMeasurement() const noexcept;` (the measurement, `""` otherwise); `Impl` gains `std::string classifier, classMeasurement;`. `toJson` appends, after `allred`, `"classifier"` and `"classMeasurement"` as strings, each only when non-empty. `scoreSummary()` fills both.

- [ ] **Step 1: Write the failing tests**

```cpp
TEST(ScoreSummary, FromCountsHasNoClassifier) {   // classifier() and classMeasurement() are "", JSON has neither key (reuse four(4,2,2,6) and json())
TEST_F(ScoreSummaryStore, NamesTheClassifierInTheJson) {
    const ScoreSummary s = scoreSummary(store(), allCells(), classify, 4, 1);
    EXPECT_STREQ("classify", s.classifier());
    EXPECT_STREQ("class", s.classMeasurement());
    const std::string text = json(s);
    EXPECT_NE(std::string::npos, text.find("\"allred\":7.0,\"classifier\":\"classify\",\"classMeasurement\":\"class\"}"));   // adjust the allred figure to the fixture's
}
```

- [ ] **Step 2: Run them to verify they fail** — `./run-tests.sh -R ScoreSummary`. Expected: compile error on `classifier()`.
- [ ] **Step 3: Implement** the accessors, the two `Impl` fields (copied by the existing copy constructor since `Impl` is copied whole), the two `toJson` keys, and the fill in `scoreSummary()` (`store.stageStates().name(classes)`; copy before `aggregate()` returns). Update the three docs and the design block.
- [ ] **Step 4: Build and run the suite** — `./build.sh && ./run-tests.sh`. Expected: all pass, no new warnings.
- [ ] **Step 5: Commit**

```bash
git add include/slideio/processor/reporting/scores.hpp src/reporting/scores.cpp tests/reporting/test_scores.cpp docs/superpowers/specs/sds/07-reporting.md docs/algorithms/scoring.md docs/superpowers/specs/2026-12-28-scoring-chain-design.md
git commit -m "feat(reporting): a ScoreSummary names its classifier and class measurement; toJson writes them"
```

### Task 2: `Workspace::scoreSummary` checks the classifier

**Files:**
- Create: `src/workspace/detail/classifier_check.hpp` and `.cpp`.
- Modify: `src/workspace/rules/score.cpp` (`checkClassifier` ~116-133 uses the helper), `include/slideio/processor/workspace/workspace.hpp` (member after `aggregate` ~390), `src/workspace/workspace.cpp` (after `Workspace::aggregate` ~684), `CMakeLists.txt` or the sources list that builds `src/workspace/detail/*.cpp`, `docs/superpowers/specs/sds/04-workspace.md` (where `Workspace::aggregate` is described), `docs/superpowers/specs/sds/07-reporting.md` (`scoreSummary` section: one paragraph pointing at the member), `docs/algorithms/scoring.md` §6, the design §6.4 as-built block, `docs/traceability.md` if a new test file is added.
- Test: `tests/workspace/test_object_score.cpp` (has a workspace fixture with a `classify` stage; ~551 calls the free function).

**Interfaces:**
- Consumes: `Workspace::stages().definition(StageId) -> const StageDefinition&` (throws for an unknown stage: check what, and wrap it); `StageDefinition::hasObjectRule()`, `objectRuleName()`, `objectRuleParameters()`; `OperationParameters::getDoubleArray("cutoffs", nullptr, 0)` (returns the count); Task 1's `scoreSummary()`.
- Produces: in `classifier_check.hpp`, namespace `slideio::processor::detail`: `std::string classifierMismatch(const StageDefinition& classifier, const char* classifierName, const char* classMeasurement, int32_t bins);` — returns `""` when the definition has no object rule or its rule is not `object.threshold_classes` or both fit; else the text the rule uses today after the parameter name: for classMeasurement `is "<m>" but stage "<name>" asserts "class"`, for bins `is <bins> but stage "<name>" produces <cutoffs+1> bins`, prefixed with the parameter name and a space (`classMeasurement is ... ` / `bins is ...`). The rule's `checkClassifier` calls it and passes the text to its `refuse(parameter, rest)` so its messages stay byte-identical (split on the first space if needed, or give the helper two outputs: parameter and text; the implementer chooses, the rule tests decide).
  `ScoreSummary Workspace::scoreSummary(const ObjectQuery& cells, StageId classes, int32_t bins, int32_t positiveFrom, const char* classMeasurement = "class", const CancellationToken& token = CancellationToken());` — refuses `InvalidArgumentError("Workspace::scoreSummary: classes is not a declared stage")` when `classes` is invalid or unknown, `InvalidArgumentError("Workspace::scoreSummary: " + mismatch)` when the helper returns text, then returns `slideio::processor::scoreSummary(*store(), cells, classes, bins, positiveFrom, classMeasurement, token)`. Doc comment in the style of `aggregate`'s (throws, thread-safety ThreadSafe, UR-CLS-2).

- [ ] **Step 1: Write the failing tests** (in `tests/workspace/test_object_score.cpp`, with its fixture: a `cells` layer, a `classify` stage running `object.threshold_classes` with three cut-offs, i.e. four classes)

```cpp
TEST_F(<Fixture>, WorkspaceScoreSummaryMatchesTheFreeFunction)   // same figures and classifier() == "classify"
TEST_F(<Fixture>, WorkspaceScoreSummaryRefusesAMismatchedClassifier) {
    EXPECT_THROW_MSG(ws.scoreSummary(cells, classify, 2, 1), InvalidArgumentError, "Workspace::scoreSummary: bins is 2 but stage \"classify\" produces 4 bins");
    EXPECT_THROW_MSG(ws.scoreSummary(cells, classify, 4, 1, "grade"), InvalidArgumentError, "Workspace::scoreSummary: classMeasurement is \"grade\" but stage \"classify\" asserts \"class\"");
}
TEST_F(<Fixture>, OtherClassifiersAreNotChecked)   // an import stage (or a stage without an object rule) as `classes`: no refusal; every cell unclassified
TEST_F(<Fixture>, WorkspaceScoreSummaryRefusals)   // StageId() and an undeclared id -> "Workspace::scoreSummary: classes is not a declared stage"; bins 3 -> the free function's "scoreSummary: bins must be 2 or 4"
```
(use the file's existing throw-message helper; the exact helper name is in the file)

- [ ] **Step 2: Run them to verify they fail** — `./run-tests.sh -R ObjectScore` (or the fixture's name). Expected: compile error on `scoreSummary` member.
- [ ] **Step 3: Implement** the helper, switch the rule to it, add the member, the docs.
- [ ] **Step 4: Build and run the suite** — Expected: all pass; the rule's existing refusal tests pass unchanged.
- [ ] **Step 5: Commit**

```bash
git add src/workspace/detail/classifier_check.hpp src/workspace/detail/classifier_check.cpp src/workspace/rules/score.cpp include/slideio/processor/workspace/workspace.hpp src/workspace/workspace.cpp <sources list> tests/workspace/test_object_score.cpp docs/superpowers/specs/sds/04-workspace.md docs/superpowers/specs/sds/07-reporting.md docs/algorithms/scoring.md docs/superpowers/specs/2026-12-28-scoring-chain-design.md
git commit -m "feat(workspace): Workspace::scoreSummary checks bins and classMeasurement against a threshold_classes classifier, as object.score does"
```

### After the merge (bindings repo, not this plan)

Pin the new library main; `_score_summary` in `src/aggregates.cpp` calls `workspace->scoreSummary(...)`; README documents the `classifier` and `classMeasurement` keys and the two new refusals; one test each.
