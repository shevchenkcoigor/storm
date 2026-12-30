# CLAUDE.md

This file provides guidance to Claude Code when working with this repository.

**📚 Full Documentation**: [docs/README.md](docs/README.md)

## Project Overview

Storm is a C++26 ORM library for SQLite using compile-time reflection to automatically map C++ structs to database tables without macros.

**Performance**: 96-108% efficiency vs raw SQLite (Release builds). See [benchmarks/README.md](benchmarks/README.md).

**Key Features**: Compile-time SQL generation, single-level (Connection-level) statement caching, thread-local caching, type-erased JOINs, pure C++26 reflection for WHERE clauses.

## Behavioral Guidelines

Behavioral guidelines to reduce common LLM coding mistakes. Merge with project-specific instructions as needed.

**C++ coding standards**: When writing, reviewing, or refactoring C++ code, follow the rules in [`.claude/agents/rule-standards.md`](.claude/agents/rule-standards.md) (C++ Core Guidelines — RAII, immutability, type safety, concepts, Rule of Zero/Five, etc.).

**Tradeoff:** These guidelines bias toward caution over speed. For trivial tasks, use judgment.

### 1. Think Before Coding

**Don't assume. Don't hide confusion. Surface tradeoffs.**

Before implementing:
- State your assumptions explicitly. If uncertain, ask.
- If multiple interpretations exist, present them - don't pick silently.
- If a simpler approach exists, say so. Push back when warranted.
- If something is unclear, stop. Name what's confusing. Ask.

### 2. Simplicity First

**Minimum code that solves the problem. Nothing speculative.**

- No features beyond what was asked.
- No abstractions for single-use code.
- No "flexibility" or "configurability" that wasn't requested.
- No error handling for impossible scenarios.
- If you write 200 lines and it could be 50, rewrite it.

Ask yourself: "Would a senior engineer say this is overcomplicated?" If yes, simplify.

### 3. Surgical Changes

**Touch only what you must. Clean up only your own mess.**

When editing existing code:
- Don't "improve" adjacent code, comments, or formatting.
- Don't refactor things that aren't broken.
- Match existing style, even if you'd do it differently.
- If you notice unrelated dead code, mention it - don't delete it.

When your changes create orphans:
- Remove imports/variables/functions that YOUR changes made unused.
- Don't remove pre-existing dead code unless asked.

The test: Every changed line should trace directly to the user's request.

### 4. Goal-Driven Execution

**Define success criteria. Loop until verified.**

Transform tasks into verifiable goals:
- "Add validation" → "Write tests for invalid inputs, then make them pass"
- "Fix the bug" → "Write a test that reproduces it, then make it pass"
- "Refactor X" → "Ensure tests pass before and after"

For multi-step tasks, state a brief plan:
```
1. [Step] → verify: [check]
2. [Step] → verify: [check]
3. [Step] → verify: [check]
```

Strong success criteria let you loop independently. Weak criteria ("make it work") require constant clarification.

---

**These guidelines are working if:** fewer unnecessary changes in diffs, fewer rewrites due to overcomplication, and clarifying questions come before implementation rather than after mistakes.

## Critical Safety Rules

**⚠️ NEVER violate these rules:**

1. **NEVER delete `.git`** - Do not run `rm -rf .git`
2. **NEVER push without approval** - Ask before `git push` (exception: user says "commit and push")
3. **NEVER skip the pre-commit hook** - Do not use `--no-verify`; `commit.sh` enforces format and tests automatically (clang-tidy, the 100% coverage gate, sanitizers, benchmarks and SonarCloud are CI-only: #793, #910 — tidy runs on the PR's changed lines (only when C++ or the tidy plumbing changed, #913) as the `clang-tidy` job of `ci.yml` via `run_clang_tidy.py --diff --base`, plus the weekly full-tree sweep; run `./scripts/tidy/run_clang_tidy.py --diff` locally before pushing if you want the feedback early). **First, check the hook is even wired**: `git config --get core.hooksPath` must print `.githooks`. It is local config a clone never carries, no CI job can observe it, and an unwired clone commits with every check silently skipped — indistinguishable from a clone where they all passed (#651). Set it with `git config core.hooksPath .githooks`; a Claude Code session gets it from the `SessionStart` hook, and a `cmake --preset` also sets it, but only when Storm is the top-level project with its own `.git` (`cmake/git-hooks.cmake`, #995; which is no help in a session that has no toolchain to configure with)
4. **NEVER work directly on `develop` for issue-linked tasks** - Always create `feature/<N>-<description>` branch first (see [Branching Rules](#branching-rules))
5. **ALWAYS show files before commit** - Run `git status --short`, get user approval, then commit
6. **ALWAYS benchmark after code changes** - Use Release builds; revert if ANY slowdown
7. **NEVER run sanitizer builds locally — CI runs them** - `ninja-asan-ubsan` (memory + UB) and `ninja-tsan` (data races) run in CI on every PR that touches `src/`, `tests/`, `fuzz/`, or cmake files — **and** on any PR touching CI's own plumbing (`.github/workflows/`, `scripts/`, `.githooks/`, `CMakePresets.json`, `commit.sh`), which forces a full run so that plumbing cannot skip the very jobs it configures. Only a PR touching none of those (docs-only, say) skips them — the jobs are skipped outright at the job level (#639), so no `storm-ci` image is pulled and no postgres service starts. That is safe only because the sole required check is `CI gate`: a matrix job skipped by a job-level `if:` never reports its per-matrix check names (#638), so never re-require a per-job or per-matrix context without restoring step-level gating. The gate fails closed — a broken `changes` job runs everything rather than silently skipping. The `ci-gate` job (branch-protection context exactly **`CI gate`**, NOT `CI / CI gate` as the PR checks list renders it) is the single always-running required check (develop's ruleset requires exactly it, #711) — it passes when every other job is success-or-skipped, so branch protection never has to name a context a skipped job cannot report. `ci.yml`'s `ci-gate` comment carries the migration history; performing it out of order strands either every open PR or every docs-only one. `scripts/ci/detect_changes.py` does the path/extension classification, the `changes` job in `ci.yml` adds the plumbing rule; check results with `gh pr checks <PR#>`. The heavy jobs do NOT run on the post-merge **push to `develop`** (#700): `develop` merges through a **merge queue** (#711), whose `merge_group` run already tested the exact merged tree (before the queue, `strict` branch protection did the same via the PR's merge ref), so a nightly `schedule` run (03:00 UTC, also `workflow_dispatch`-able) is develop's net instead — keep the queue (or `strict`) on, it is what makes that skip safe. A new push to a PR cancels that PR's previous run (`concurrency`, one group per PR; develop/nightly runs are never cancelled). A red nightly alerts: `ci.yml`'s `nightly-alert` job (#720, `scripts/ci/nightly_alert.py`) opens, or comments on, the one open issue titled `CI nightly schedule run failed`, naming the failed jobs and linking the run; `gh run list --workflow ci.yml --event schedule` shows the history. Every job above restores `.cache/CPM` with a `cpm-` restore-key fallback, so none of them ever fetches a pinned dependency from the network (how #697's deleted upstream tag stayed green); the `cold CPM configure (#702)` job is the one that does — `ninja-release` + `ninja-python` configured with no CPM cache, covering all six pins, on the nightly and on PRs touching any `CMakeLists.txt` / `*.cmake` or the plumbing above (`run_cold_cpm`, job-gated like the heavy jobs). A red nightly there with no in-repo change means an upstream ref moved or vanished. Fix or revert if CI reports new violations. Do NOT build or run sanitizer presets locally.
8. **ALWAYS update docs AND agent files after changes** - Code + docs + `.claude/agents/*.md` commit together. If you change a feature, preset, command, or pattern described in any agent file, update that agent file too.
   - **Agent `description:` MUST stay on ONE physical line** — write newlines as literal `\n` escapes (see `reviewer.md`). A description spanning real lines breaks the YAML frontmatter parse and Claude Code drops the agent **silently**: it never appears in the available-agents list and cannot be dispatched, with no warning. This shipped twice (#543 — `storm-sql-reviewer`, `storm-buildsystem-reviewer`, both undispatchable from merge). Enforced by `scripts/ci/check_agent_frontmatter.py`, run by `commit.sh` on any staged agent file and by CI's `script-guards` job (#708).
9. **ALWAYS write thorough unit tests BEFORE implementing** - Every feature or fix needs comprehensive tests first (see [Testing Checklist](#thorough-testing-checklist)). Workflow: (1) write tests → (2) run — new tests MUST fail (proves they test real behavior) → (3) implement → (4) run again — ALL tests must pass
10. **SonarCloud gate MUST pass before merging** - Zero issues on new code; no exceptions, even for minor issues (see [SonarCloud Gate](#sonarcloud-gate-mandatory-before-merge))
11. **NEVER use `throw` for compile-time errors in `consteval` functions** - Use `requires` constraints instead. Define a concept that checks the condition and constrain the template. The `throw "string literal"` trick works but fires late with a poor error message. `requires` fires at the call site with a clear constraint violation. Use `std::unreachable()` after the loop body if needed to satisfy the return type.
12. **NEVER close an issue without verifying all subtasks** - Before closing, read the issue body and confirm every "Definition of done" checkbox was genuinely completed. Only check off items that were delivered. If some are intentionally skipped, ask the user first.
13. **ALWAYS run the relevant reviewer agent(s) before every commit that touches code** - After staging (`git add`) and BEFORE `git commit`, dispatch the reviewer(s) matching the staged diff and address their findings. The pre-commit hook checks mechanics (format, tests); the reviewer agents check design and correctness. Applies to ALL code commits, including inline fixes and SonarCloud-fix commits; docs-only commits are exempt.
    - `storm-code-reviewer` - any `src/`, `tests/`, or other C++ change. Dispatch on every code commit. Reviews the **C++** — RAII, concepts, module structure, hot-path patterns. Must return a YES/NO verdict on each design/duplication item (one source of truth, reuse, simplicity, one responsibility, compile-time checks, swapped parameters); a YES goes to `storm-orm-developer`, then a short re-review (#1006).
    - `storm-sql-reviewer` - any `src/orm/statements/**`, `src/orm/schema.cppm`, or `src/db/*_statement.cppm` change. Dispatch alongside `storm-code-reviewer`. Reviews the **generated SQL text and bind sequence** (text↔bind agreement, column-name derivation, set semantics, sizer↔writer agreement, dialect matrix) — a blind spot `storm-code-reviewer` structurally cannot see since that code compiles cleanly and looks idiomatic even when the SQL it emits is wrong (#501, #506, #500).
    - `storm-buildsystem-reviewer` - any `cmake/**`, `CMakePresets.json`, `.github/workflows/**`, `commit.sh`, `.githooks/**`, or `scripts/**` change. Reviews CMake + presets + CI + hooks as one coupled system (cross-file consistency, cold-path correctness) — runs **alongside**, not instead of, `storm-code-reviewer` when a commit touches both.
    - `storm-python-reviewer` - any `scripts/**/*.py`, `.claude/hooks/*.py`, `benchmarks/scripts/*.py`, or `python/*.py` change. Reviews the **Python itself** — fail-closed gates, pure-decision/thin-I/O split, types that carry the invariant, fakes-not-mocks tests, the 3.9+ stdlib-only floor (#879). Runs **alongside** `storm-buildsystem-reviewer` (which owns how `scripts/**` couples to CMake/CI/hooks), never instead of it.

**Doc conventions:**
- ASK before creating new `.md` files
- UPPERCASE doc filenames — `GETTING_STARTED.md`, not `getting-started.md`

## Quick Start

### CMake Presets

| Preset | Build type | Tests | Coverage | Bench | Sanitizer | Tools | Use for |
|---|---|---|---|---|---|---|---|
| `ninja-debug` | Debug | ✓ | ✓ | — | — | ✓ | Development, coverage |
| `ninja-release` | Release | ✓ | — | ✓ | — | ✓ | CI, benchmarking |
| `ninja-prod` | Release | — | — | — | — | — | Production artifact |
| `ninja-asan-ubsan` | Debug | ✓ | — | — | ASAN+UBSAN | — | Memory safety + undefined behavior (**CI only** — rule 7) |
| `ninja-tsan` | Debug | ✓ | — | — | TSAN | — | Data race detection (**CI only** — rule 7) |
| `ninja-msan` | Debug | ✓ | — | — | MSAN | — | Uninitialized memory reads (**CI only** — rule 7) |
| `ninja-fuzz` | Release | — | — | — | ASAN + libFuzzer | — | libFuzzer harnesses in `fuzz/`; CI's `fuzz` job builds it and smoke-runs each harness for 2000 inputs with a fixed seed (#531); `fuzz.yml` fuzzes every harness weekly with a persisted corpus (#941) |

### Build & Test
```bash
# Debug (tests + coverage on by default)
cmake --preset ninja-debug && cmake --build --preset ninja-debug
ctest --preset ninja-debug          # 8 parallel gtest shards, ~13-22s depending on load; ./build/debug/tests/storm_tests is one process, ~38s, for --gtest_filter (#994; docs/internals/testing/TESTING.md#local-test-suite-speed)

# Release dev (tests + bench on by default)
cmake --preset ninja-release && cmake --build --preset ninja-release

# Production (library only, no extras)
cmake --preset ninja-prod && cmake --build --preset ninja-prod
```

### CMake Module Structure
```
cmake/
├── zmij.cmake            # CPM fetch of zmij, header only: shortest text of a double at compile time (#1094)
├── pyyaml.cmake          # storm_require_pyyaml(): configure-time check that the found Python can import yaml (#703)
├── libcxx.cmake          # LIBCXX_ROOT validation, global -nostdinc++ flags, apply_clang_flags()
├── db.cmake              # find_package SQLite3 + PostgreSQL, link_sqlite/link_postgresql helpers
├── git-hooks.cmake       # configure-time core.hooksPath writer: top-level Storm with its own .git only (#995)
├── cpm-cache.cmake       # storm_verify_cpm_cache(): configure-time check for a CPM checkout left empty by an interrupted clone (#705)
├── cpm.cmake             # CPM.cmake bootstrap: includes the vendored CPM_<version>.cmake, records its version + SHA256 (#851)
├── CPM_0.40.5.cmake      # upstream CPM.cmake byte for byte, NOT formatted; bump with scripts/update_cpm.py
├── cmake-scripts.cmake   # Global CPM fetch of StableCoder/cmake-scripts (used by format + sanitizers)
├── coverage.cmake        # Coverage compile/link flags (must include before tests)
├── coverage-targets.cmake# Coverage cmake targets: coverage, coverage-html, coverage-clean
├── tests.cmake           # GoogleTest via CPM + add_subdirectory(tests)
├── bench.cmake           # add_subdirectory(benchmarks)
├── sanitizers.cmake      # USE_SANITIZER option + cmake-scripts integration (include before the first target, #1154)
├── format.cmake          # clang-format/cmake-format targets (see docs/internals/building/FORMATTING.md)
└── tools.cmake           # ENABLE_TOOLS option + add_subdirectory(tools) (storm-schema CLI)
```

### GitHub Issue Workflow
- **Before starting**: Read the issue body with `gh issue view <N>`. Check for a **"Definition of done"** section or checkbox subtasks (e.g., `- [ ] Each error path has a test`).
- **Verify context**: Before planning or making changes, cross-check the issue description (file paths, line numbers, API references, assumptions) against the actual codebase. If anything is outdated or wrong, **report discrepancies to the user** before proceeding.
- **Track subtasks**: Use those checkboxes as your acceptance criteria. **Before committing**, check off all verified subtasks: `gh issue edit <N> --body "..."` with `- [x]` replacing `- [ ]`. Do not defer this to after the commit or merge.
- **Close when done**: After all subtasks are checked off, close the issue with `gh issue close <N>`.
- **Superpowers skills (`brainstorming`, `writing-plans`, `executing-plans`)**: for issue-linked work, use the GitHub issue body as the spec/plan/results record instead of writing new files under `docs/superpowers/specs/`, `docs/superpowers/plans/`, or `docs/superpowers/results/` — the issue description and its checkboxes already serve that role (see rule #12 and "Track subtasks" above). Only fall back to `docs/superpowers/` for ad-hoc work with no linked issue. Note: `docs/superpowers/` is gitignored (not committed) — it's a local scratch area only.

### Branching Rules
- **ALWAYS start a feature branch in a git worktree, NOT in the default project folder** — create the branch in its own `git worktree` under `../worktrees/<branch-name>/` (relative to the main repo dir `storm_develop`, i.e. a sibling of the repo, NOT inside it) so the main working directory stays clean and on `develop`. Do all work for the branch inside that worktree. Run `git worktree remove` after the branch is merged.
- **GitHub Issue work**: Create and link a feature branch using `gh issue develop <N> --name feature/<N>-<short-description> --base develop --checkout` — this creates the branch, links it to the issue in GitHub. Then add it as a worktree (`git worktree add ../worktrees/<branch-name> feature/<N>-<short-description>`) and work from there instead of checking it out in place.
- **Create pull request**: After pushing a feature branch, ALWAYS create a PR with `gh pr create --base develop` including `Closes #<N>` in the body to auto-link and auto-close the issue on merge.
- **After creating a PR**: Wait 30 seconds, then run `/sonarcloud-status`. If there are **zero issues** on new code, check CI jobs with `gh pr checks <PR#> --watch`. Only merge after **both** the SonarCloud gate AND every CI check `gh pr checks <PR#>` reports passes (`gh pr merge --squash`) — read the list from that command rather than from a hardcoded set of job names, which drifts with the matrix. With the merge queue on (#711), `gh pr merge --squash` only **queues** the PR: wait until `gh pr view <PR#> --json state -q .state` prints `MERGED` before any of the after-merge steps below — they act on a merge that has not happened yet otherwise. If ANY SonarCloud issues or CI failures, fix them all, push, and re-check until clean.
- **Close issue after merge**: After the PR's state is `MERGED`, make sure the issue is closed — `Closes #<N>` usually closes it; if not, `gh issue close <N>`. Do NOT wait to be asked, and do not close it while the PR is only queued.
- **Switch to develop after merge**: After merging and closing the issue, ALWAYS run `git checkout develop && git pull` to return to the main branch.
- **Ad-hoc fixes** (no GitHub Issue): Work directly on `develop`.

### SonarCloud Gate (MANDATORY before merge)

The `/sonarcloud-status` skill (uses `sonar` CLI) is **branch-aware**:

| Context | Mode | What it checks |
|---|---|---|
| `develop` / `master` / `main` | **Branch mode** | Full project — ALL existing issues on the branch |
| Feature branch or explicit PR number | **PR mode** | New code only — waits for Sonar to finish, then checks changed lines |

**Quality gate: "Storm Strict"** (custom gate assigned to this project):
- `new_violations > 0` → FAIL (zero new issues of ANY severity: bugs, smells, vulnerabilities, even minor)
- `new_duplicated_lines_density > 0` → FAIL (zero code duplication on new lines)
- `new_security_hotspots_reviewed < 100%` → FAIL

**GitHub branch protection**: a **ruleset** on `develop` (live, #711) requires a **merge queue** (squash) and exactly one status check, **`CI gate`** — which depends on every job in `ci.yml`, including `sonar-gate` (`SonarCloud gate`). That job enforces the SonarCloud quality gate: `scripts/ci/sonar_gate.py` waits for the SonarCloud app's `SonarCloud Code Analysis` check on the PR head and fails unless it is `success`; on a `merge_group` run it passes at once, because the app never reports on merge-group commits (requiring the app's check directly would hang the queue). The classic per-name list (the matrix legs, `coverage (100% lines, filtered)`) is gone — it is what made a skipped matrix unmergeable in #638; see the `ci-gate` job in `ci.yml` for the migration history. With the queue on, `gh pr merge --squash` queues the PR instead of merging it, and there is no "Update branch" step. Enforced at the repository level, cannot be bypassed.

**Before merging a PR (run from the feature branch):**
1. Run `/sonarcloud-status` — it auto-detects the PR and **waits** for SonarCloud analysis to finish.
2. **If gate passes** (zero violations, zero duplications): merge the PR into `develop`.
3. **If gate fails** (ANY issue or ANY duplication — no matter how minor): fix ALL reported issues on the feature branch, push, then re-check until the gate passes.
4. **Only merge after a clean SonarCloud gate** — GitHub will block the merge otherwise.

**Checking overall project health (on `develop`):**
Run `/sonarcloud-status` while on `develop` to see the full project picture — all existing issues, overall metrics, and quality gate status for the branch.

### SonarCloud Coding Rules (follow proactively when writing code)

These rules are enforced by SonarCloud analysis. Follow them when writing new code to avoid issues:

| Rule | What to do | Why |
|---|---|---|
| **S125** | Never leave commented-out code. Remove migration comments, old code, data comments like `// (Alice,30), (Bob,25)` | SonarCloud flags any comment that looks like code |
| **S3656** | Use `public:` (not `protected:`) for GTest fixture member variables | SonarCloud forbids protected members in classes |
| **S6185** | In a test `.cpp`, use `std::format("Person{}", i)` instead of `"Person" + std::to_string(i)`. **Not in `src/` or a test/shared header** — there `std::format`/`std::print` is forbidden (`scripts/ci/check_no_std_format.py`): one reachable call makes every importing/including TU generate the whole formatting stack, ~0.4 s per TU ([COMPILE_TIME.md](docs/internals/performance/COMPILE_TIME.md)). Build the text with `+=` appends (not an `a + b + c` chain, which is what S6185 flags), `storm::test::numbered()` or `utilities::zero_padded()` | Prefer std::format over string concatenation, except where its compile-time cost is paid by every TU |
| **S3659** | Use `\|\|` and `&&` instead of `or` and `and` | Alternative operators forbidden |
| **S6164** | Use `std::numbers::pi` instead of `3.14159` | Use standard math constants |
| **S6197** | Use `std::ranges::sort(vec)` instead of `std::ranges::sort(vec.begin(), vec.end())` | Prefer range overloads |
| **S6177** | Use `using enum EnumType;` to avoid verbose `EnumType::Value` repetition | Reduce enum verbosity |
| **S7034** | Use `str.contains(substr)` instead of `str.find(substr) != npos` | Prefer C++23 contains() |
| **S6009** | Use `std::string_view` for read-only string parameters | Avoid const std::string& for read-only |
| **S6003** | Use `emplace_back` instead of `push_back` when constructing in-place | Avoid unnecessary copies |
| **S1659** | Avoid `auto x = Type{};` — use `Type x;` directly | SonarCloud may flag brace-init as multi-identifier |
| **S912** | No side effects in `&&`/`\|\|` right operands (e.g., `--depth` in `&& --depth == 0`) | Separate side effects from conditions |
| **S6045** | Use `std::set<T, std::less<>>` for string containers | Transparent comparator for heterogeneous lookup |

**When NOSONAR is acceptable** (add `// NOSONAR` on the exact flagged line):
- `S5025`: GTest `RegisterTest` requires raw `new` — can't use smart pointers
- `S6188`: consteval functions use `ptr+sz` pattern — `std::span` not reliable in consteval
- `S3776`: consteval JSON parsers and `if constexpr` dispatch have inherent complexity
- `S1820`: Flat structs for consteval parsing intentionally exceed 20 fields
- `S6024`: GTest fixture static helpers are idiomatic — no need to extract as free functions
- `S954`: the model headers (`#include "../shared/models/person.h"`, `"test_fixture.h"`, …) MUST come after `import storm;` — can't move to top

### Commit & Push Workflow

**The standard case — committing everything (`git add -A`):**
```bash
git status --short           # Show files
# Get user approval
git add -A && git commit -m "message"
# Pre-commit hook (commit.sh): clang-format (C++) + cmake-format → tests (clang-tidy and coverage are CI-only, #910/#793)
# Smart skips: no C++/cmake → skip all; cmake-only → tests+cmake-format; C++ outside src/tests/cmake → skip tests
# Nothing staged (`--allow-empty`): the git hook skips everything (.githooks/pre-commit sets STORM_PRE_COMMIT_HOOK=1, #706); a manual ./commit.sh keeps the full suite; empty is relative to HEAD, so a reword-only `--amend` skips too
# Self-heal (#489): commit.sh configures + builds build/debug before running
#   storm_tests via ctest (the only test binary since #787, so it is never missing).
#   build/release is no longer touched (it only served clang-tidy, #910). No-op on
#   the warm path; covers both the git-hook path and a manual ./commit.sh on a
#   fresh worktree. Each configure runs INSIDE the step that needs it, so a
#   failed configure fails that step with the CMake error in its log (#674).
# The hook reformats + re-stages (git add -u) BEFORE the commit object is
# created, so this single command already captures the final, formatted
# state — no separate format-then-commit dance needed (#605).

git push
```

**If the hook fails on a later step (tests):** the tree is
already reformatted and staged by that point (format runs first, step 1-2).
Just fix the reported failure and re-run `git commit -m "message"` — no need
to `git add -A` again unless you touched more files.

**Scoped/partial commit (staging specific files, not `-A`):** the hook's
`format`/`cmake-format` targets scan the **whole tree**, not just staged
files (`cmake/format.cmake` has no staged-file filter), and its `git add -u`
re-stage applies to every tracked file, not just the ones you staged. That
can pull unrelated formatting fixes into your commit. To keep a scoped
commit clean, format first and review before staging:
```bash
cmake --build --preset ninja-debug --target format          # clang-format (C++)
cmake --build --preset ninja-debug --target cmake-format    # cmake-format (CMake)
git status --short            # confirm only your intended files changed
git add <files> && git commit -m "message"
```

### Benchmarking (Release only!)
```bash
cmake --preset ninja-release && cmake --build --preset ninja-release --target storm_bench storm_anchors
./build/release/benchmarks/storm_bench                                          # Full Google Benchmark run
./build/release/benchmarks/storm_bench --benchmark_filter='Storm/SELECT/.*'     # Category filter
./build/release/benchmarks/storm_bench --benchmark_repetitions=10               # Stats: median/mean/stddev
./build/release/benchmarks/storm_anchors                                        # Raw SQLite anchors (release-time spot check)
```

**CI ratio gate (#752)**: `.github/workflows/bench-ratio.yml` runs storm and raw interleaved in one job nightly (03:30 UTC), on dispatch, and on PRs touching `src/db/**`, `src/orm/**`, `src/storm*.cppm`, `shared/models/**`, `benchmarks/**` (not `*.md`), `cmake/libcxx.cmake` or `CMakePresets.json`, and `benchmarks/scripts/ratio_gate.py` turns the `% of raw` ratios into a verdict (exit 0 pass / 1 below threshold / 2 unusable data). Below-threshold is a **warning** until the threshold decision lands; it is deliberately NOT in `CI gate`'s required set (a path-filtered required check never reports when skipped, #638). A failed nightly opens a tracking issue. Only single-row INSERT sits below 95% of raw (#958: `insert_no_return/N:1` ~91%; `insert/N:1` 87.4-90.6% since #968 dropped its RETURNING cost from both sides), hence the 84% override for those two; bulk INSERT and `INSERT_EDGE` meet the default. Every anchored benchmark is in the matrix; the unanchored categories are tracked in #780. Details: [benchmarks/README.md](benchmarks/README.md).

### Code Coverage
```bash
# ninja-debug has coverage enabled by default
cmake --preset ninja-debug && cmake --build --preset ninja-debug

# Console summary (quick) — ninja-debug-coverage unsets STORM_PG_CONNSTR, so the tests use their default database
cmake --build --preset ninja-debug-coverage --target coverage

# HTML report (detailed)
cmake --build --preset ninja-debug-coverage --target coverage-html
# Open build/debug/coverage/html-filtered/index.html
```

**Enforced in CI, not just locally (#528)**: the `coverage` job in `.github/workflows/ci.yml`
runs `ninja-debug-coverage` on the same `changes`-job gate as the sanitizer builds above (rule 7
— `src/`, `tests/`, cmake, or CI plumbing; skipped outright (job-level, #639) when a PR touches none of them, and on the post-merge push to `develop` (#700), see rule 7) and fails below **100% line
coverage** — the only place the gate runs
(`commit.sh` dropped its copy in #793). It parses the **line** row specifically (functions ~81%, branches ~92% are not
gated) and uploads the HTML report as a `coverage-html` artifact on pass and failure alike.
The 100% is of the **filtered** set — 24 files / 8613 lines, `LCOV_EXCL` markers excluded from the
denominator — not of every line in the tree.

**⚠️ Coverage requires a running PostgreSQL** — the PG `Connection`'s `constexpr` transaction-nesting
methods and part of `pool.cppm` are instantiated only by a live connection, and the PG error-path tests
(fake libpq API policy, #787) skip without one — so without a server the gate fails, well below 100%;
a sharp drop in function coverage (about 82% with PG) is the tell, and the run prints a `WARN: could not verify the PostgreSQL login`
line. The tests connect to `dbname=storm_db` with no variable set (#1145; `kDefaultPgConnstr` in
`tests/test_db_helpers.h`, repeated by `coverage_gate.py` and held equal by its self-test). With no `host=` or
`user=`, libpq takes this OS's socket (Linux and Homebrew differ) and logs in as the OS user, the name `peer`
authentication accepts, and that role needs `CREATE` on `storm_db` (#1133). Export `STORM_PG_CONNSTR` for another
server, as CI does for its `postgres` service container; `off` runs without PostgreSQL (the `*-sqlite` test
presets). `commit.sh` and `coverage-run-batched.sh` check the login with `coverage_gate.py pg-check` (a real `psql`
query; `pg_isready` does not authenticate), and when the login or the `CREATE` privilege is missing, or PostgreSQL
is `off`, `commit.sh` **blocks the commit** (a commit that runs tests needs PostgreSQL); the coverage script only
warns. `commit.sh` also exports `STORM_REQUIRE_PG=1`, under which a PG test whose server is unavailable fails
instead of skipping, so a server lost after the check blocks the commit too. Note the `ninja-debug-coverage`
**build preset** nulls the variable, so the documented local command always uses the default — invoke the script
directly to point elsewhere. If coverage fails just under 100%, check PG is up before suspecting your code.

See [docs/internals/testing/CODE_COVERAGE.md](docs/internals/testing/CODE_COVERAGE.md) for details.

### Prerequisites
- Custom Clang with C++26 reflection (`../clang-p2996/`). Without it you can still build and test in the prebuilt `storm-ci` image ([GETTING_STARTED.md](docs/internals/building/GETTING_STARTED.md), Option 1), but committing C++ or cmake changes needs the native toolchain: `commit.sh` runs the compiler (rule 3)
- A running PostgreSQL and `psql` for any commit that runs tests ([setup](docs/internals/testing/TESTING.md#postgresql-access-for-commits))
- SQLite3, CMake 3.30+, Ninja, Python 3 with PyYAML (tests/benchmarks convert YAML→JSON at build time; configure fails with a fix-it message if the found Python lacks it; it never installs anything — point CMake at another with `-DPython3_EXECUTABLE=<path>`)

**Pre-commit hook wiring (#651)**: a `SessionStart` hook (`.claude/hooks/session-start.sh`) runs
`git config core.hooksPath .githooks` at the start of every session, because that wiring is what makes
`commit.sh` run at all and the only other writer (`cmake/git-hooks.cmake`, a configure of Storm as the top-level project, #995) needs a successful configure — which a
fresh clone or worktree has not done. It is **declared** in `.claude/settings.json`'s `hooks.SessionStart`
(before #651 it existed but was declared nowhere, so it never ran):
```json
"SessionStart": [
  { "hooks": [ { "type": "command", "command": "bash $CLAUDE_PROJECT_DIR/.claude/hooks/session-start.sh" } ] }
]
```
`scripts/commit/tests/test_session_start_hook.py` covers the wiring — plus the `settings.json`
declaration the hook is inert without — so a deleted entry cannot silently unwire it again. It runs in CI (the `script-guards` job) and, like the #543
and #550 guards, in `commit.sh` ABOVE its `TOTAL_STEPS==0` early exit, since a commit touching
only the hook, `settings.json` or the test itself skips every other step. Those guards are rows
of one table in `scripts/commit/pre_commit_guards.py` (#688), not bash blocks — add a guard there; CI's
`script-guards` job runs every row with `--all` (#708), so a new row needs no workflow edit. `commit.sh`
itself stays a thin orchestrator: its skip rules and coverage-gap
report are tested stdlib-Python helpers (`scripts/commit/smart_skip.py`,
`scripts/coverage/coverage_gate.py`; see `scripts/README.md`), written for Python 3.9+ so macOS system `python3` runs them.

## Architecture

```
src/
├── storm.cppm                  # Umbrella: export-imports the public surface only; internals are plain imports (MODULE_SYSTEM.md Step 5)
├── storm_defaults.cppm         # The ONLY default-backend binding: QuerySet<T>/…Statement<T>/DefaultConnection<> aliases
├── storm_std_meta.cppm         # The ONE textual <meta> include; re-exports the std::meta names modules use (#756)
├── storm_plf_hive.cppm         # The ONE textual plf_hive.h include in src/; exports plf::hive, re-exported by `import storm;` (#1032)
├── storm_zmij.cppm             # The ONE textual zmij.h include; consteval append_shortest for a floating DEFAULT (#1094)
├── storm_model.cppm            # Model-declaration vocabulary: annotations (primary, fk<>, …) + selector machinery (#671)
├── db/
│   ├── concept.cppm            # Database concepts
│   ├── default_connection.cppm # BasicDefaultConnection<ConnType> (backend-free)
│   └── sqlite.cppm             # SQLite implementation
└── orm/
    ├── queryset.cppm           # QuerySet ORM interface
    ├── field_attr.cppm         # Free-standing flag annotation objects + is_primary_member (leaf module)
    ├── reflection_cache.cppm   # memoised<R>: reads a value-holding variable template from a non-constant info (leaf module, #694); imported by field_attr + relation_meta + model_concepts
    ├── model_concepts.cppm     # Model-validation concepts (ModelWithPrimaryKey, Model*Valid, …); re-exported by statements/base.cppm
    ├── utilities.cppm          # ConstexprString, SQLCache, sql_len/buffer_size; re-exports value_bind + stitch_key (#671)
    ├── value_bind.cppm         # UUID, chrono_conv, BindableType, bind_parameter_value/bind_* helpers (leaf module)
    ├── stitch_key.cppm         # StitchKey — composite-PK m2m stitch-map key (leaf module, #504)
    ├── indexes.cppm            # Index, UniqueIndex, Indexes<T> trait (namespace storm)
    └── statements/             # INSERT, SELECT, UPDATE, DELETE, DISTINCT, JOIN
        └── *_grammar.cppm      # consteval SQL-text builders per statement: insert/select/join (#671), update, erase, upsert
```

See [docs/internals/architecture/](docs/internals/architecture/) for design decisions.

### Key Design Decisions
1. C++26 reflection for automatic field mapping
2. Concept-based DB abstraction (PostgreSQL/MySQL ready)
3. Compile-time SQL generation (zero runtime overhead)
4. Single Connection-level statement cache + thread-local SQL caching (20x+ speedup). Statements are per-call temporaries owned by the result proxy; the L1/L2 caches were removed in #214 as they gave no measurable benefit.
5. Batch operations with smart thresholds (SQLite limit = 999)
6. Type-erased JOINs via abstract base class

## Performance Guidelines

**Target**: ≥95% of raw SQLite efficiency. Performance > code cleanliness.

### Hot Path Optimizations

| Optimization | Improvement | When to Use |
|--------------|-------------|-------------|
| Flat code over nested lambdas | ~3-4% | Hot paths, inner loops |
| Raw pointer caching in loops | ~5-6% | Query extraction loops |
| Template methods for modules | ~1-3% | Cross-module hot paths |

> Statement preparation is cached once, at the Connection level (`prepare_cached`,
> see [STATEMENT_CACHING.md](docs/internals/architecture/STATEMENT_CACHING.md)). The former
> per-QuerySet (L1) and per-Statement (L2) pointer caches were removed in #214
> after benchmarks showed no measurable benefit — do not reintroduce them.

```cpp
// Cache raw pointer in loops (5-6% faster)
sqlite3_stmt* raw = stmt->handle();
while (sqlite3_step(raw) == SQLITE_ROW) { ... }
```

### Fair Benchmark Rules
- Setup outside loop, execute inside
- Same algorithm, containers, decision logic for both Storm and raw
- **Same SCHEMA** — the raw anchor's `CREATE TABLE` must mirror what Storm's schema generator emits (e.g. `id INTEGER PRIMARY KEY AUTOINCREMENT`, NOT plain `INTEGER PRIMARY KEY`). AUTOINCREMENT alone adds ~358 ns/insert of `sqlite_sequence` bookkeeping inside `sqlite3_step`; a mismatch silently halved the INSERT `% of raw`.
- Use latency (ms/query) for different result sizes

See [docs/internals/performance/PERFORMANCE.md](docs/internals/performance/PERFORMANCE.md).

## Supported Field Types

`int`, `int64_t`, `double`, `float`, `bool`, `std::string`, `std::string_view`, `std::optional<T>`, `std::vector<uint8_t>` (BLOB)

**Identifier quoting (#828)**: every identifier Storm emits — table, column, junction table, index —
is double-quoted and lowercased (`struct Order { int desc; }` → `"order"` / `"desc"`), so a model or
member named after an SQL reserved word works on both backends. Lowercase is what keeps this
non-breaking: PostgreSQL already folded Storm's unquoted names to lowercase, and SQLite matches names
case-insensitively, so `"person"` is the table `Person` always was (quoting the declared spelling would
name a different table on PG). The quoted forms are the defaults — `append_column_name` /
`column_name_view` (leaf `field_attr.cppm`), `BaseStatement::table_name_` / `pk_name_`. A name composed
from parts (FK column `<member>_id`, junction `<owner>_<field>`, index `idx_<table>_<field>`) is built
from the bare parts and quoted once as a whole: `storm::meta::append_identifier(buf, parts...)`,
`append_identifier_text`, `append_bare_column_name`, `BaseStatement::raw_table_name_`. An identifier
emitted UNQUOTED still executes for ordinary names, so only `tests/query/test_reserved_word_identifiers.cpp`
(reserved-word models through every statement path, both backends) or a SQL-text assertion catches it.
Expected SQL in tests is written quoted, usually as a raw string: `R"(SELECT "id" FROM "person")"`.

**Annotation spelling (#442)**: annotation names are re-exported into the top-level `storm`
namespace — write `primary`, `fk<>`, `many_to_many<>`,
`storm::reverse_fk<...>` instead of the longer `storm::meta::...`. The `storm::meta::` spelling
still works (re-exports are additive). Internal reflection helpers (`is_fk_field`,
`find_primary_key`, …) stay in `storm::meta`.

**Free-standing flag annotations (#492)**: the column flags are free-standing tag-object
annotations — `primary`, `primary_autoincrement`, `indexed`,
`unique`, `storm::auto_create`, `storm::auto_update`, `storm::signed_storage`,
`storm::full_unsigned` (plus `primary_part`, #500, and `storm::raw_bits`, #1051) — replacing the former `enum class FieldAttr` (breaking, no
dual-spelling). Each is an empty tag struct + `inline constexpr` object in the
`storm_orm_field_attr` leaf (`storm::meta`), mirroring `fk<>`; detection scans
`annotations_of(m)` for the tag type (`has_annotation_type<Tag>`), the same pattern as
`is_fk_field`. The per-flag predicates (`is_unique`, `is_indexed`, `is_auto_create`,
`is_auto_update`, `has_full_unsigned_attr`, `has_signed_storage_attr`) keep their
names/signatures; PK detection routes through `is_primary_member(info)` (matches `primary`,
`primary_autoincrement`, OR `primary_part`). The exclusivity the enum gave for free is restored by the
`ModelAnnotationsValid<T>` concept (in `model_concepts.cppm`, ANDed into the `BaseStatement<T>`
constraint list), which rejects per member: `primary` + `primary_autoincrement`, or
two of `signed_storage` / `full_unsigned` / `raw_bits`. DDL is byte-identical — pure spelling change.

**Composite & non-integer primary keys (#500-#537, #507, #565)** — `[[= primary_part]]` on
two or more members declares a multi-column PK; `storm::UUID` is also accepted as a key. Both are
**never DB-generated**, which is the rule most of the machinery turns on: the key columns are
caller data, so they are INSERTed like any other column and there is nothing to `RETURN`. A
composite key spans at most **4** parts (`StitchKey`'s buffer; a 5th is a compile-time error).
Single-PK integer models are byte-identical throughout — every widening is `if constexpr`-dispatched.

Two failure modes recur across this whole area and are worth knowing before touching it:
a **hardcode only a non-default model reaches** (a literal `"id"`, a literal `INTEGER`) sits dead
behind an `if constexpr` and ships green; and **SQLite vs PG disagree about what is an error** —
SQLite does not type-check FK targets or validate `REFERENCES` columns, PG rejects both, so wrong
DDL silently misbehaves on one and fails loudly on the other. Test these paths with `TYPED_TEST`
on BOTH backends, never SQL-text assertions alone.

Per-issue design notes (rationale + the failure each prevents):
[docs/internals/architecture/COMPOSITE_PRIMARY_KEYS.md](docs/internals/architecture/COMPOSITE_PRIMARY_KEYS.md).
User-facing usage: [docs/guide/reference/FIELD_TYPES.md](docs/guide/reference/FIELD_TYPES.md).

**Nothing is RETURNed for a caller-supplied key (#502/#572)**: `RETURNING <pk>` is emitted only
when the DATABASE generates the key — i.e. a single-column INTEGER PK. A composite key (#502) and
a `storm::UUID` key (#572) are both caller data, so plain `insert()` on either resolves to
`std::expected<void, Error>` and an explicit `insert<ReturnId::Yes>` is a compile error
(`ReturnIdSupported`). The `on_conflict()` terminals resolve the same way, but from the MODEL
SHAPE alone — `ReturnId` does not propagate through them, so `insert<ReturnId::No>(int_pk_obj)
.on_conflict<…>().update<…>()` still returns the id. One predicate,
`BaseStatement::pk_is_db_generated_()`, gates all four
decision points (the default, the gate, and UpsertGrammar's two RETURNING clauses) — they must
agree or the runtime reads a row the SQL never asked for. #572 was **BREAKING** for UUID-PK models:
`insert(uuid_model).execute()` returned `expected<int64_t>` (a meaningless `extract_int64` over a
TEXT/UUID column) and now returns `expected<void>`.

**SQLite reads a single-row id without RETURNING (#968)**: on a backend satisfying
`storm::db::SupportsLastInsertRowid<ConnType>` (SQLite — `Connection::last_insert_rowid()` →
`RealApi::last_insert_rowid`), plain single-row `insert()` of a DB-generated key emits `INSERT … VALUES (…)`
with no `RETURNING` and reads the id after the step reaches `SQLITE_DONE` (`execute_single`, chosen in
`single_insert_sql<R>()` by `id_from_last_insert_rowid_`). PostgreSQL keeps `RETURNING`; so do bulk
`insert<ReturnId::Yes>(span)` (last_insert_rowid knows only the last row) and both `on_conflict()`
terminals on both backends (after `DO UPDATE`/`DO NOTHING` it does not name the affected row). The id is
read only on success — a failed step returns its error, never an earlier row's id. `InsertGrammar` is
unchanged (still connection-free); the dialect choice lives in the statement.

The same predicate answers **which PK can be an `ON CONFLICT` target** (#585) — a key is targetable
exactly when INSERT emits it, so it can actually collide:

| Key | In the INSERT? | Valid conflict target |
|---|---|---|
| single INTEGER (`AUTOINCREMENT`/IDENTITY) | no — DB generates it | rejected |
| single `storm::UUID` | yes — caller data (#565) | **accepted (#585)** |
| `primary_assigned` integer | yes — caller data (#586) | **accepted (#585)** |
| composite, full set in declaration order | yes — caller data (#502) | accepted (#503) |
| composite, strict subset | — | rejected (not unique alone) |

Before #585 this was gated on `has_composite_pk_`, whose justification ("INSERT omits a
single-column PK, so it can never conflict") had silently stopped being true for UUID keys at #565.

**Solved (#586)**: `primary_assigned` declares a caller-supplied integer primary key.
Such a key is never DB-generated, so `insert()` emits the PK column and returns
`std::expected<void, Error>` (no `RETURNING`). The DDL is identical to plain `primary`
(`INTEGER PRIMARY KEY` on SQLite, `GENERATED BY DEFAULT AS IDENTITY` on PG) — the
distinction is on the DML side only.

**Foreign keys (#431)**: `[[= fk<>]]` marks an FK field (bare = `RESTRICT`,
the SQL default — no `ON DELETE` clause emitted). The `ON DELETE` policy is the template
arg: `fk<RefAction::Cascade>` / `fk<RefAction::SetNull>` / `fk<RefAction::Restrict>` /
`fk<RefAction::NoAction>`. `SetNull` REQUIRES a nullable FK (`std::optional<Related>`) —
enforced at compile time by `ModelFkPoliciesValid<T>`. A class-template annotation (the flag
tag objects can't carry a parameter); FK detection runs through `meta::is_fk_field`. An FK target
must have a primary key: the `ValidForeignKey<FieldType>` concept (#474) constrains
`find_fk_primary_key` and the `FKFieldOf` gate on `join<>`/`left_join<>`, so a `join<>` on an
FK whose target lacks a PK fails at the call site (single-level — never recurses into the
target's own FKs). `ON UPDATE` is not emitted (identity PKs never change). See
[docs/guide/features/REFERENTIAL_INTEGRITY.md](docs/guide/features/REFERENTIAL_INTEGRITY.md).

**Index names are distinct per model (#1026)**: a model with two equal index names is a compile error (**BREAKING**)
(`ModelIndexNamesValid<T>`, on `SchemaStatement<T>` — the only place that emits them — not `BaseStatement`).
`IF NOT EXISTS` silently skipped the second one, so a `UniqueIndex<x>` over an `indexed`/`unique` field or a
composite-key FK never existed. Also covers `Index<x>` + `UniqueIndex<x>`, `UniqueIndex<a, b>` vs an indexed
`a_b`, and PostgreSQL's 63-byte cut. A single-column FK is fine (`idx_t_owner_id` vs `idx_t_owner`). Names are
written only by `storm::meta::append_auto_index_name<Owner>` / `append_declared_index_name<Owner>`
(`field_attr.cppm`); existing names did not change. See
[docs/guide/features/INDEXES.md](docs/guide/features/INDEXES.md#index-names-must-be-distinct).

**Distinct column names (#918)**: two members mapping to one SQL column — an FK `Person owner`
(`"owner_id"`, or `"owner_<part>"` for a composite target) next to `int owner_id`, or `Id` next to `id` —
are a compile error via `ModelColumnNamesUnique<T>` on the `BaseStatement` constraint list. Names are
compared as emitted, cut to PG's 63 bytes on SQLite too — **BREAKING** for a SQLite-only model with two
columns equal in their first 63 bytes, which used to work. Relation containers are not columns and are skipped.

**Many-to-many (#203)**: `[[= many_to_many<>]]` (auto junction `<Owner>_<field>` — named per m2m member, #738 —
one junction table per field, even for two fields to the same related type; **BREAKING** (#738): it was
`<Owner>_<Related>`, so an existing database renames each junction; colliding or >63-byte junction names
are a compile error, `ModelM2MJunctionNamesValid<T>` on the `BaseStatement` constraint list; so is a
self-referencing `many_to_many<>`, #1058, **BREAKING**, `ModelM2MNotSelfReferencing<T>` on the same list;
so are two *different* models whose junction columns get one name — `Order{region, item_id}` + `Order_item`, `n1::Tag` +
`n2::Tag` — #1066, **BREAKING** for SQLite-only columns equal in their first 63 bytes, `ModelM2MJunctionColumnsUnique<T>` on `SchemaStatement<T>`, the only place that creates a junction;
the column rule is written only by `storm::meta::append_auto_junction_column_name`) or `[[= many_to_many_through<Model>]]` on a container
member (`std::vector<T>`, `plf::hive<T>`, `vector<shared_ptr<T>>`). Not a column — invisible to
CRUD; eager-loaded via `join<fields::T.field>()`, several relations per call via
`join<fields::T.a, fields::T.b>()` (#392). The auto-junction `ON DELETE` defaults to CASCADE on both
sides, overridable via `many_to_many<RefAction::...>` (#431). See
[docs/guide/features/JOIN_OPERATIONS.md](docs/guide/features/JOIN_OPERATIONS.md).

**Reverse-FK (#398)**: `[[= storm::reverse_fk<^^Owner>]]` on a container member declares the
eager-load destination for "all `<Base>`, each with the `<Owner>`s that point at them". The argument
is the OWNER TYPE (resolved to its unique FK back at the base — the Base⟷Owner reference cycle forbids
a member splice in the annotation, so the owner must have exactly one FK to the base). Not a column.
`select()` runs the m2m two-query load (Q2 hits the owner table directly, no junction). Aggregate/filter
chains also accept a cross-model FK selector `join<fields::Owner.fk>()`, which disambiguates multiple owner
FKs (e.g. `fields::Bug.author` vs `fields::Bug.reviewer`). `select()`/`first()`/`get()`/`rows()` are a
compile error unless every selector has a container on the base (#1047): such a `join<>()` returns a
`BasicQuerySet` with `Loadable_ = false`, carried through `where()`/`limit()`/…. **BREAKING**: for such a join
`qs = qs.join<...>()` and passing the result as `QuerySet<M, C>&` no longer compile. A join added to a `Query`
(one built on `SelectStatement`, or the result of `select()`/`first()`/`get()`) reports it at run time instead. See
[docs/guide/features/JOIN_OPERATIONS.md](docs/guide/features/JOIN_OPERATIONS.md).

**Auto-timestamps (#209)**: `[[= storm::auto_create]]` / `[[= storm::auto_update]]` on a
`std::chrono::system_clock::time_point` field auto-stamp `now()` — `auto_create` on INSERT only,
`auto_update` on INSERT and UPDATE. **Bind-time only, no write-back** (the caller's object is never
mutated; re-SELECT to read the value). UPDATE preserves `created_at` by binding the object's stored
value, so pass the original `created_at` when updating. Zero cost on models without timestamp fields.

**No auto-timestamp on a primary key (#511)**: `auto_create`/`auto_update` on a PK member is a
**compile-time error** (`ModelTimestampPkValid<T>`, ANDed into the `BaseStatement` constraint list).
An auto-stamped key is rewritten by the statement matching on it — the #501 bug class, for the
implicit timestamp tail rather than the explicit SET targets. Detection routes through
`is_primary_member`, so it covers `primary`, `primary_autoincrement`, `primary_assigned` (#586),
and `primary_part` members — the path that was genuinely unprotected for composite keys was
`PrimaryKeyType` (#505) exempting `primary_part` entirely, which only blocked a single `time_point`
PK *incidentally*, by that type falling off the end of its integral/UUID whitelist. DECIDED
2026-07-29 in favour of rejection over silent exclusion, matching how #500 handles nullable and
relation-container PKs — breaking for out-of-tree models with that shape, of which there are none
in-tree. The `is_unlisted_auto_update` predicates in `update_grammar.cppm` AND `upsert_grammar.cppm`
also gained the `!is_pk_member` gate their four `is_settable_member` siblings already had; the concept
makes that gate unreachable (a model that would exercise it no longer instantiates `BaseStatement`),
so it is defence in depth only, retained against a future loosening.

**PostgreSQL integer column width (#603)**: `schema.cppm` picks the narrowest PG integer type
(`SMALLINT`/`INTEGER`/`BIGINT`) that safely holds a field's full C++ value range, instead of the
old uniform `BIGINT` for every integer-stored field — SQLite's dynamic-typing `INTEGER` is
unchanged (PG-only). A signed N-byte source needs a same-or-wider signed PG width; an unsigned
N-byte source needs one width class wider (its top half doesn't fit a same-width signed range), so
`short`/1-byte types → `SMALLINT`, `int`/`unsigned short` → `INTEGER`, `int64_t`/`long`/`long long`/
`unsigned int` → `BIGINT`. Enums and integer-`rep` `std::chrono::duration` fields follow their underlying/`rep`
type (`integer_width_of<T>`, recursive one level). **A DB-generated single-column integer PK is
exempt** — `append_single_pk_column_def` hardcodes it to `BIGINT` (PG) regardless of the field's
declared C++ width (every in-tree model spells its PK as plain `int`), so anything that MIRRORS
such a PK — a junction side column, a composite-FK part column — must mirror that pinned width too,
not the width its own declared C++ type would otherwise get, or PG's `FOREIGN KEY` type check rejects
the `CREATE TABLE` (SQLite accepts the mismatch silently). Gated by `has_pinned_bigint_pk<Model>`
(`!has_composite_pk_ && !has_uuid_pk_()`, matching `append_single_pk_column_def`'s own condition,
cross-checked there by a `static_assert`) and `part_pinned_bigint<PartMember>` (the composite/
junction-part sibling, which resolves through the same single-level FK indirection
`pk_part_storage_type` uses). The per-field FK column (`append_fk_column_def`) mirrors the same pin
by construction rather than through these predicates — it already hardcoded `INTEGER`/`BIGINT` from
its own literal `fk_suffixes` lookup table before #603 and stays untouched, correct because that
table is reachable only for a pinned target. A composite or UUID PK is never pinned: its own column is already
width-derived from the same declared type a mirroring column resolves through, so both sides agree
by construction. **BREAKING** for any existing PostgreSQL database — narrower columns need a
migration, not just new schemas; accepted because no production Storm database exists yet.

**64-bit unsigned storage (#436)**: a bare `uint64_t` / `unsigned long` / `unsigned long long` field
is a **compile-time error** (`ModelStorageAnnotated<T>` constraint on `BaseStatement`). Annotate with
exactly one: `[[= storm::signed_storage]]`, a signed `INTEGER`/`BIGINT` (`bind_int64`/`extract_int64`)
for values ≤ INT64_MAX, a larger one being a run-time error (#1051, below);
`[[= storm::raw_bits]]`, the same column with no check (a value above INT64_MAX is stored negative, only
equality is meaningful: hashes); or `[[= storm::full_unsigned]]` for order-preserving full-range `0..2⁶⁴−1` storage — SQLite zero-padded
20-char `TEXT` (lexicographic == numeric order), PG `NUMERIC(20,0)`, slower string bind/extract. Both
the `full_unsigned` bind/extract branches and the concept gate are compile-time-dispatched, so unrelated
types and signed-64/smaller integers are unaffected. Signed-64 types stay correct as `BIGINT`/`INTEGER`.
The annotation, not the type, picks the reader/binder, so every path that touches such a column must
ask for it: a column read by MEMBER (`values()`, `distinct()`, `group_by()` keys) goes through
`extract_member_value<Member, T>` (#1009 — the int64 path returned `INT64_MAX` for every larger value),
and a `where()`/`having()` operand is bound as the same zero-padded text via `normalize_member_operand`
(#924) and must be an **unsigned** integer (`> 5U`; `> 5` is a compile error). `sum<>()` on a
`full_unsigned` field is a compile error (`AllSummable`: its `int64_t` result cannot hold the values the
annotation exists for); `avg`/`min`/`max` stay allowed, they return `double`.

**Range check of unsigned 64-bit values (#1051, BREAKING)**: a value above `INT64_MAX` used to be bound as a
negative number with no error. The check is in `utilities::bind_int_like` and, for an enum with an unsigned
64-bit underlying type (#1103), `bind_enum`; it is by the C++ type (`can_exceed_int64<T>()`), so every write path
gets it without asking; a `raw_bits` member opts out in `BaseStatement::bindable<Member>()`, which hands the
binder an `int64_t`. A new site that binds a spliced member must go through `bindable<Member>()` (for an FK, with
the target's key member): forgetting it makes a `raw_bits` value an error, never a silent wrap. A
`where()`/`having()` operand is already an `int64_t` when it is bound, so the expression node carries
`exceeds_int64_` (set by `operand_exceeds_int64<Member>`, checked once in `bind_params_direct`, for the `int64_t`
nodes and `InExpression<int>`). A `signed_storage` or enum default above `INT64_MAX` is a compile error
(`ModelDefaultsFitColumns<T>` on `SchemaStatement<T>`; it was emitted as `DEFAULT -1`). Inside a caller's
transaction the rows or chunks before the refused one stay applied until the caller rolls back. An enum takes no
storage annotation, so it has no `raw_bits` opt-out.

**Duration storage (#1065, BREAKING)**: a `std::chrono::duration` field is stored as its count in its own unit —
an integer column for an integer `rep`, `REAL`/`DOUBLE PRECISION` (the column of the `rep` itself) for a `float`/
`double` one, which used to be an integer column that cut the fraction. `is_integer_duration_v` /
`is_floating_duration_v` (`value_bind.cppm`) pick the binder, reader, DDL type and `where()` operand. A `rep`
whose counts might not fit (`long double`, unsigned 64-bit) is a compile error: `ModelDurationRepValid<T>` on
the `BaseStatement` constraint list. NaN is as in a `double` field: `NULL` on SQLite, stored on PostgreSQL.

**Floating DEFAULT (#1094)**: `append_double` (`schema.cppm`) writes up to 6 fractional digits where the value
reads back from them (the pre-#1094 text, so existing schemas show no migration diff), else the shortest exact
number from `zmij` (`append_shortest`, `storm_zmij.cppm`; only its header is used, at compile time). An infinite
or NaN default is a compile error (`ModelDefaultsFitColumns<T>`). SQLite's own text-to-double conversion can
still be off in the last bit for rare values; do not test random doubles for exactness there.

**UUID spelling (#922, BREAKING for SQLite data)**: every `storm::UUID` bind ends in `validate_and_bind_uuid_text`
(`value_bind.cppm`), which binds `UUID::canonical(text)`: lower case, 8-4-4-4-12, no braces. Before, SQLite stored the
caller's spelling, so two spellings of one UUID were two values. The caller's object is not changed (`UUID::value`
keeps its text); `UUID::operator==` and `std::hash<UUID>` compare the parsed UUID. Rows already stored in another
spelling no longer match on SQLite; the one-time `UPDATE` is in
[FIELD_TYPES.md](docs/guide/reference/FIELD_TYPES.md#uuid-spelling-922).

**Bounded text length (`max_length<N>`) (#493)**: `[[= storm::max_length<50>]] std::string name` bounds a
text column's length, **DB-enforced on every write path** — PG emits `VARCHAR(N)`, SQLite emits
`TEXT ... CHECK(length(col) <= N)` (both genuinely enforce; unlike Django/SQLAlchemy, whose `varchar(N)`
SQLite silently ignores). Class-template annotation `MaxLength<N>` carrying `N` as an NTTP (an enum member
can't be templated, same as `fk<Action>`), in the `field_attr.cppm` leaf module, re-exported to top-level
`storm::`. Only a text field (`std::string`/`std::string_view`/`std::optional<those>`) accepts it — a
non-text field is a **compile-time error** via `ModelMaxLengthValid<T>` (a `BaseStatement` constraint).
Nullable+bounded works: the SQLite CHECK passes on NULL. Combines with `unique`/auto-`DEFAULT` (#413)/
`indexed`; SQLite order: `<name> TEXT [NOT NULL] [DEFAULT v] [CHECK(...)] [UNIQUE]`. Detection helper
`max_length_of(member) -> optional<size_t>` mirrors `fk_on_delete_action_of`; the CREATE TABLE buffer is
measured by running the same writer against `utilities::LengthCounter` (#682, #727), so the clause is sized exactly. No `min_length`/`check<>`
(separate follow-ups) and no client-side validation — the DB enforces.

**Field selectors — `fields::Model.field` (#518)**: the ONLY selector spelling. Both
predecessors are removed (BREAKING): `f<^^Person::age>()` is deleted, and a raw
`^^Model::member` in a selector position is a compile error. Declared per model in ONE
line that names no fields, so it cannot drift (#943):
`namespace fields { inline constexpr auto Person = storm::fields_of<::Person>; }` — placed AFTER the
struct, at namespace scope (a `namespace fields` nested in an anonymous namespace makes every
unqualified `fields::` in that TU ambiguous), in a header that comes after `import storm;`; the line
names no `std::meta::`. `::Person` is required (the unqualified name is the variable being
declared); a model inside a namespace is spelled fully, `storm::fields_of<ns::Model>`.
`fields_of<T>` is a variable template over `FieldsOf<T>`, whose nested `type` is completed by a
`consteval` `define_aggregate` in the same instantiation (P2996R13 §4.4.8). The old two-line form
(`struct PersonT; consteval { define_aggregate(...) } inline constexpr PersonT Person{};`) still
works, and is REQUIRED for a model that several module units include in their GMF and
import each other (benchmarks: `shared/models/*.h`, `benchmarks/*.hpp`) — clang-p2996 cannot merge
`FieldsOf<T>::type` across BMIs (the #464 class; see FIELD_SELECTORS.md). C++26 can complete a class but cannot inject a namespace-scope variable, so one line is the floor; revisit if declaration injection (P3294 family) lands. `fuzz/fuzz_models.h` stays on the two-line form only because `ninja-fuzz` is CI-only and was not verified locally.
`field_specs_for` emits ONE OF TWO proxies per member: a column (incl. FK) gets
`FieldRef<M>`, which derives from the stateless `where::Field<M>` and so inherits the whole
comparison surface — that inheritance is what makes the bare `fields::Person.age == 30`
work with no wrapper. An m2m/reverse-FK container gets `RelationRef<M>`, which has NO
`Field<M>` base and `= delete("...")`'d comparison operators: joinable
(`join<fields::Article.tags>()`) but never filterable, preserving #408 with an actionable
message instead of "invalid operands". Filtering THROUGH a relation is #553, not this.
`selector_info<S>()` recovers the `std::meta::info` at the API boundary; everything below
(statement classes, grammars, sizers) is unchanged `std::meta::info`. Generic code that
resolves a member by NAME (the YAML query builder) uses `selector_for<M>()`, the inverse,
since it cannot spell `fields::Model.member` for a template-parameter `Model`. `^^` remains
for DECLARATIONS — `storm_indexes`, `reverse_fk<^^Owner>` (names a type), `Indexes<>`:
**queries use `fields::`, model declarations use `^^`**. Destructuring a proxy works and is
arity-checked, but is POSITIONAL — reordering model fields silently rebinds with no
diagnostic. See [docs/guide/reference/FIELD_SELECTORS.md](docs/guide/reference/FIELD_SELECTORS.md).

**Entity concept (#472)**: `storm::meta::Entity<T>` is the compile-time structural gate for model
types — true iff `T` is a reflectable class (shipped as `std::meta::is_class_type(^^T) && requires
{ nonstatic_data_members_of(^^T, …); identifier_of(^^T); }`). `QuerySet<T>` and `BaseStatement<T>`
`require` it, so a non-model `T` (`int`, a pointer, a function type) fails at that named boundary
instead of deep inside reflection code. It sits ABOVE, and stays SEPARATE from, the semantic model
concepts (`ModelWithPrimaryKey`, `ModelStorageAnnotated`, `ModelFkPoliciesValid`) — those check model
*policy*, `Entity` checks *reflectability*. Structural only: a `union` also satisfies `Entity`, so
full model-ness is guaranteed by the semantic concepts together with it, not by `Entity` alone.

**Dialect-support concepts (#477)**: named backend-capability gates in `src/db/concept.cppm`
(`namespace storm::db`), replacing ad-hoc `if constexpr (requires { ConnType::trait; })` probes.
`SupportsPgDialect<ConnType>` (present iff the backend declares `uses_pg_dialect`) IS the
SQLite/PG dialect switch — true for PG, false for SQLite — used at `schema.cppm` (the `Dialect`
enum) and `base.cppm` (`append_order_by` NULLS FIRST/LAST). `SupportsLimitAll<ConnType>` is an
EXISTENCE probe true for BOTH backends; `append_limit_offset` still reads the bool VALUE to pick
`LIMIT ALL` (PG) vs `LIMIT -1` (SQLite). `TransactionCapable<ConnType>` names the
`in_transaction()`/`enter_transaction()`/`leave_transaction()`/`Error` surface plus the
`begin_transaction()`/`begin_read_snapshot()`/`commit_transaction()`/`rollback_transaction()` commands that
`TransactionGuard` (#415) calls (all seven methods must be `noexcept`, because the guard is; the commands use no C++ allocation, no
statement cache, never `execute()`, #742), and now constrains `TransactionGuard` + `storm::begin`/`storm::transaction`,
so a mis-typed connection fails at the `begin()` call site. NOT added: `SupportsRightJoin`
(`right_join()` was removed in #397 — no call site) and `SupportsReturning`/`SupportsStrictTables`
(declared on the connections but never read). `SupportsLastInsertRowid<ConnType>` (#968) is a
method-shape probe (a `noexcept` `last_insert_rowid() -> int64_t`), not a static trait — true for
SQLite, false for PG — and picks plain single-row INSERT + rowid read over `RETURNING`.
Each backend static-asserts these next to its `Connection` definition.

**Operand types in `where()`/`having()` (#997, #1049, BREAKING)**: a comparison, `in()` or `between()` operand
must fit the column's type, checked by `OperandFitsColumn` (`where_operand.cppm`, shared by
`ComparableOperand` and `InOperandFor`): integer column — any integer (no floating, `bool`, enum or
`char`; a `char` column also takes `char`); floating column — floating or integer; text column — text;
`bool` column — `bool` only, and no ordering/`between()`; enum column — the same enum; an FK member
follows the related model's key, `std::optional<T>` follows `T`; `year_month_day` and
`system_clock::time_point` columns — exactly their own type; `duration` column — a duration that converts
without loss (`2min` into seconds, not `500ms`; no integers), bound as the count in the column's unit, `int64_t`
or, for a floating `rep`, `double` (#1065); `path` column — a path or text; BLOB column — nothing (`is_null()`/`is_not_null()` only); UUID column —
a UUID or text, not `nullptr`. Any other column type is rejected. `duration` and `path` have no `in()`
(#863, #657) and use the existing integer/floating/text variant arms. `OrderedColumnType` (same file) is the one rule for "has no ordering" (UUID, bool).
`like()`/`ilike()` are not covered (any single column). See
[WHERE_CLAUSES.md](docs/guide/features/WHERE_CLAUSES.md#operand-types).

**ValidFieldInfo concept (#478)**: `storm::meta::ValidFieldInfo<MemberInfo>` is the compile-time gate
that a `std::meta::info` NTTP names a real field — `std::meta::is_nonstatic_data_member(MemberInfo) &&
std::meta::has_identifier(MemberInfo)`. It names the precondition the field selectors (and their
`Field`/`CollatedField` proxies) assumed inline, so a bad selector (a static member, a member function,
a whole-type reflection like `^^Person`, or `^^int`) fails at the named constraint instead of deep inside
`identifier_of`/`type_of`. Both requirements are load-bearing here (unlike `Entity`):
`is_nonstatic_data_member(^^int)` and `is_nonstatic_data_member(^^Type::static_member)` are both `false`,
so the concept genuinely rejects. Orthogonal to `Entity` (whole model type) and to `is_relation_field`
(the extra check excluding m2m/reverse_fk members from a column proxy — still ANDed at the call site).

See [docs/guide/reference/FIELD_TYPES.md](docs/guide/reference/FIELD_TYPES.md).

**PostgreSQL binary result format (#600 Phase 1)**: PG SELECT-shaped queries request libpq
binary result format — decoding network-byte-order bytes instead of ASCII-parsing text —
whenever every selected column is a plain byte reinterpretation (bool/int/int64/double/
float/text/blob), a compile-time whole-statement classification (`BaseStatement::
pg_binary_safe_row_`) since libpq's format flag is per-statement, not per-column. `DATE`/
`TIMESTAMP`/`UUID`/`full_unsigned`/FK members keep the whole statement on text, unchanged.
PG-only via an `if constexpr (requires { stmt->set_result_binary(bool{}); })` probe —
SQLite is untouched and the feature compiles away entirely there. Aggregates and
RETURNING-id paths are deliberately not wired (their PG wire types don't match what the
ORM extracts as; see the architecture doc). `storm_bench` has no PostgreSQL coverage yet
(#601), so the ~34% figure cited is from an isolated raw-libpq microbenchmark, not a
measured Storm result. See
[docs/internals/architecture/POSTGRESQL_BINARY_RESULTS.md](docs/internals/architecture/POSTGRESQL_BINARY_RESULTS.md).

## Known Compiler Issues

- **Module cache corruption**: Run build twice
- **`import std;` not header units**: the tree uses a single `import std;` (issue #326), NOT per-header `import <header>;`. `import std;` doesn't export `std::meta::`, so reflection code needs `<meta>`: **modules `import storm_std_meta;`** (#756 — the one module that owns the textual include and re-exports the ~20 `std::meta` names the tree uses; a new name is a "no member named … in namespace 'std::meta'" error until added to `src/storm_std_meta.cppm`; do NOT `#include <meta>` in a `src/` module, it puts a ~10.7 MB copy in that BMI). Non-module TUs (tests, benchmarks) still `#include <meta>` BEFORE the imports. clang-tidy segfaults on some module TUs that have no textual `<meta>` (which ones follows the import graph, not whether the module names `std::meta`): a module it crashes on carries `#ifdef STORM_CLANG_TIDY / #include <meta> / #endif` in the GMF, and `run_clang_tidy.py` defines the macro. A new or changed module that crashes under `run_clang_tidy.py --diff` gets the same block; a crash fails the run, it never passes as clean. To reflect a std template, reflect a concrete specialization (`template_of(dealias(^^std::optional<int>))`), not the bare `^^std::optional`. See [COMPILER_ISSUES.md §9](docs/internals/compiler/COMPILER_ISSUES.md) Findings A–D.
- **std::mutex in modules**: works via `import std;` (validated under TSAN). Per-thread connections are still the recommended concurrency model for QuerySet/Connection.
- **std::function errors**: Use abstract base classes
- **C headers / macros**: `<cassert>` (the `assert` macro) and POSIX headers (`<csignal>`, `<sys/*.h>`) must stay textual `#include` — `import std;` cannot deliver macros or POSIX extensions
- **Template alias can't be specialized**: `template<T> using X = Y<T>;` doesn't allow `template<> struct X<Foo>`. Use a real class template in a dedicated module to avoid circular deps.
- **Never call `nonstatic_data_members_of` on a type taken from `type_of(member)`**: the compiler segfaults when that type is named through a using-declaration (#1034). Pass the type as a template argument and read `storm::meta::data_members_of_v<T>`, through `memoised<R>` when it is only an info value. See [COMPILER_ISSUES.md §15](docs/internals/compiler/COMPILER_ISSUES.md).
- **No explicit specializations in multi-GMF headers**: an explicit specialization of a module-owned template (e.g. `Indexes<Person>`) in a header included by several module TUs' GMFs breaks with "reference to 'type' is ambiguous" once the import graph offers a second BMI path (#464). Use the nested-typedef opt-in (`using storm_indexes = std::tuple<...>;` inside the model) instead. See [COMPILER_ISSUES.md §11](docs/internals/compiler/COMPILER_ISSUES.md).
- **`if constexpr` in consteval loops**: `if constexpr(f(arr[i]))` fails even in `consteval` — loop variable `i` isn't a core constant expression. Use plain `if` (both branches must compile, but that's fine in consteval).
- **Compile-time errors: use `requires`, not `throw`**: `throw "msg"` in `consteval` produces a poor error message. Instead define a concept and constrain the template — the error fires at the call site with a clear constraint violation:
  ```cpp
  // ❌ Bad — throw fires late, poor message
  static consteval auto find_pk() -> std::meta::info {
      for (auto m : members) { if (is_pk(m)) return m; }
      throw "No primary key"; // NOSONAR needed, ugly error
  }
  // ✅ Good — requires fires at call site
  template<typename T>
  concept ModelWithPrimaryKey = []() consteval -> bool {
      for (auto m : std::meta::nonstatic_data_members_of(^^T, ...))
          if (is_pk(m)) return true;
      return false;
  }();
  template<typename T> requires ModelWithPrimaryKey<T>
  class BaseStatement { ... };  // constraint violation = clear error
  ```

See [docs/internals/compiler/COMPILER_ISSUES.md](docs/internals/compiler/COMPILER_ISSUES.md).

## Thread Safety

**✅ Safe**: Per-thread connections via `thread_local`
**❌ Unsafe**: Sharing QuerySet or Connection between threads

```cpp
// ✅ Safe pattern
void worker() {
    DefaultConnection<>::set(":memory:");
    QuerySet<Person> qs;
    qs.where(age > 30).select();
}
```

**SQLite connection tuning (#410)**: `sqlite::Config` carries `busy_timeout_ms`
(default `5000`; `0` = legacy fail-immediately) and `journal_mode`
(`JournalMode::Default`/`WAL`), applied once in `Connection::open()` (cold path,
zero query-hot-path cost). `PoolConfig` propagates both to every pooled
connection via `detail::make_conn_config<ConnType>()` (an `if constexpr (requires
{ cfg.busy_timeout_ms; })` guard keeps it compilable for PG, whose `Config` is
just `StatementCacheConfig`). WAL is silently ignored on `:memory:`/temp DBs. See
[docs/guide/features/CONNECTION_TUNING.md](docs/guide/features/CONNECTION_TUNING.md).

## QuerySet API

**Immutable `where()`**: Returns a new QuerySet — the original is never modified (Django-style).

```cpp
// Fluent chaining
auto results = QuerySet<Person>()
    .where(age > 30)
    .order_by<fields::Person.name>()
    .limit(10)
    .select();

// where() returns a copy — safe to reuse base QuerySet
auto base = QuerySet<Person>();
auto young = base.where(age < 30);    // base unchanged
auto old   = base.where(age > 50);    // base still unchanged

// Scalar aggregates (no GROUP BY) → .get()
qs.count().execute();                          // int64_t
qs.sum<fields::Person.age>().execute();             // int64_t (0 over an empty set); run-time error if the total does not fit (#1011)
qs.avg<fields::Person.salary>().execute();          // std::optional<double> — nullopt over empty set (#416)
qs.min<fields::Person.age>().execute();             // std::optional<double> — nullopt over empty set (#416)
qs.max<fields::Person.age>().execute();             // std::optional<double> — nullopt over empty set (#416)
// MIN/MAX/AVG of no rows have NO value → std::nullopt, distinguishable from a real 0.
// GROUP BY MIN/MAX/AVG tuple columns are std::optional<double> too (NULL within a group).
// sum/avg/min/max require a NumericAggregateable target field (#475): arithmetic and
// not bool, one level of std::optional<> unwrapped (nullable numeric columns are fine).
// A string/BLOB/enum/UUID/temporal/bool field is a COMPILE ERROR, not a silent coercion;
// sum additionally rejects a full_unsigned field (AllSummable, #1009).
// count()/count_distinct() are unconstrained — COUNT is type-agnostic.

// GROUP BY with aggregates → .select()
qs.group_by<fields::Person.department>().count().execute();

// HAVING (only with GROUP BY) — filters groups after aggregation
qs.group_by<fields::Person.age>().having(fields::Person.age > 30).count().execute();
qs.group_by<fields::Person.dept>().count().having(fields::Person.dept == "Eng").execute();

// DISTINCT
qs.distinct<fields::Person.name>().execute();

// Column projection (SELECT specific columns, duplicates preserved)
qs.values<fields::Person.name>().execute();                      // plf::hive<std::string>
qs.values<fields::Person.name, fields::Person.age>().execute();       // plf::hive<std::tuple<std::string, int>>

// JOIN — FK field selectors use reflection NTTPs like every other field selector
message_qs.join<fields::Message.sender>().where(...).select();
message_qs.left_join<fields::Message.sender, fields::Message.receiver>().select();

// Many-to-many (#203 model/schema; #391 two-query execution; #392 multi-relation)
// — container field annotated [[= many_to_many]] (auto junction) or
// many_to_many_through<Enrollment> (explicit junction model). Eager load runs as
// Q1 (base entities) + one Q2 PER relation (owner_pk, related.*) WHERE owner_id
// IN (base subquery), stitched by one pk→entity hash map, all in one transaction.
// WHERE/ORDER BY/LIMIT apply to BASE entities; with LIMIT/OFFSET (first()/get() too) both
// queries end ORDER BY with the primary key, so they pick the same rows (#903). The transaction reads one
// snapshot (#1127): TransactionGuard::begin_read_snapshot() sends BEGIN ISOLATION LEVEL REPEATABLE READ
// READ ONLY on PG, a plain BEGIN on SQLite; inside a caller's transaction the guard is passive and the
// caller's level applies (READ COMMITTED can lose related rows). Cost per extra relation is
// additive (no cartesian product). 33-46% faster than the old 1-query 3-table
// join at fan-out >= 10. See docs/guide/features/JOIN_OPERATIONS.md#execution-strategy-391.
student_qs.join<fields::Student.courses>().select();      // students with courses aggregated
student_qs.left_join<fields::Student.courses>().select(); // + students with no courses
member_qs.join<fields::Member.courses, fields::Member.clubs>().select(); // several m2m in one call (#392);
// INNER drops members empty in ANY relation, LEFT fills each independently

// Conditional bulk DELETE (#198) — deletes rows matching the current where().
qs.where(fields::Person.age > 30).erase().execute();   // → std::expected<void, Error>
// Empty where() is refused (no full-table wipe); erase_all() is the explicit wipe.

// Conditional bulk UPDATE (#403) — SET columns are compile-time member NTTPs,
// values come from a prototype; FK cols emit <name>_id; auto_update auto-stamped now().
qs.where(fields::Person.salary < 50000)
  .update<fields::Person.salary, fields::Person.is_active>(Person{.salary=60000, .is_active=true})
  .execute();                                          // → std::expected<void, Error>
// Empty where() is refused (no full-table write); update_all<>() is the explicit wipe (#409).
qs.update_all<fields::Person.department>(Person{.department="Global"}).execute(); // UPDATE … SET, no WHERE

// Upsert (#205) — single-row INSERT ... ON CONFLICT (target) DO UPDATE / DO NOTHING.
// Conflict target must be a unique field / UniqueIndex / a PK that INSERT emits
// (compile-time checked — see the ON CONFLICT target table below).
qs.insert(p).on_conflict<fields::Person.name>().update<fields::Person.age>().execute(); // std::expected<int64_t, Error>
qs.insert(p).on_conflict<fields::Person.name>().nothing().execute();                // std::expected<std::optional<int64_t>, Error>
// A caller-supplied key CAN be the conflict target (#585) — it is in the INSERT,
// so a duplicate really collides. A DB-generated INTEGER key cannot: it is absent
// from the statement. Both terminals return void here (#572 — nothing to RETURN).
qs.insert(doc).on_conflict<fields::UuidDoc.id>().update<fields::UuidDoc.title>().execute();

// Composite-PK INSERT (#502) — every key part is caller data (a composite key is
// never DB-generated), so there is nothing to return: no RETURNING is emitted.
qs.insert(order_line).execute();               // → std::expected<void, Error>
// insert<ReturnId::Yes> on a composite model is a compile-time error (ReturnIdSupported).

// Public transaction API (#415) — storm::begin(conn) returns an RAII
// storm::TransactionGuard<ConnType> (both re-exported from `storm`). BEGIN on
// begin(), explicit txn->commit(), auto-ROLLBACK on early return / throw / scope
// exit without commit. NEVER use raw conn->execute("BEGIN TRANSACTION"): chunked
// batch ops issue their own inner transaction, which is refused inside a raw BEGIN
// (as are begin() and the m2m/reverse-FK load); the raw transaction stays untouched.
// PG checks PQtransactionStatus before sending BEGIN (#1134), SQLite rejects it itself.
// BREAKING on PG: these used to appear to work inside a raw BEGIN and now return an error.
// The guard cooperates — begin() inside another guard's transaction returns a PASSIVE
// guard (no nested BEGIN; the outer guard owns the single commit/rollback),
// resolving the nested-BEGIN bug (#9). Nesting is tracked by a per-Connection
// depth counter (in_transaction()/enter_transaction()/leave_transaction()).
auto conn = DefaultConnection<ConnType>::get();
auto txn  = storm::begin(conn);
if (!txn) return std::unexpected(txn.error());
if (auto r = qs.insert(a).execute(); !r) return std::unexpected(r.error());
if (auto r = qs.update(b).execute(); !r) return std::unexpected(r.error());
return txn->commit();                                  // → std::expected<void, Error>

// Scope helper storm::transaction(conn, body) — convenience layer over begin().
// body returns std::expected<T, Error>: a value COMMITs and is forwarded, a
// std::unexpected (or throw) ROLLBACKs and propagates. Same cooperative nesting.
auto r = storm::transaction(conn, [&](auto& txn) -> std::expected<int, Error> {
    if (auto x = qs.insert(a).execute(); !x) return std::unexpected(x.error());
    if (auto x = qs.update(b).execute(); !x) return std::unexpected(x.error());
    return 42;                                          // forwarded out on commit
});                                                     // → std::expected<int, Error>
```

**Methods**: `where()`, `join()`, `order_by()`, `limit()`, `offset()`, `group_by()`, `having()`, `distinct()`, `values()`
**Aggregates**: `count()`, `sum()`, `avg()`, `min()`, `max()`
**One `order_by()` per chain (#909, BREAKING)**: pass every term to one call, `order_by<a, false, b>()`. A second
call on a `QuerySet`, a `Query` (`select()`/`first()`/`get()`) or a set operation is a compile error
(`OrderByNotYetCalled`, `orderby.cppm`); it used to replace the earlier terms silently. The flag is part of the type
(`Ordered_` on `BasicQuerySet`, `BasicQuery`/`FirstQuery`/`GetQuery` and `SetOpBuilder`), so `qs = qs.order_by<...>()`
no longer compiles and `reset()` does not make `order_by()` callable again.
**Transactions**: `storm::begin(conn)` → `storm::TransactionGuard` (RAII), or `storm::transaction(conn, body)` scope helper; both cooperative with batch ops (#415/#9)

**Statements without QuerySet + `DefaultConnection`**: each statement (`InsertStatement`,
`SelectStatement`, `UpdateStatement`, `EraseStatement`) has a
no-arg constructor that takes the thread's connection from `storm::db::DefaultConnection<ConnType>`
(module `storm_db_default_connection`), so tests/callers import only the statement modules they use
instead of `import storm;`. **Backend layering (BREAKING, pre-release)**: the generic templates are
`BasicQuerySet<T, ConnType, F, L, O>`, `Basic{Insert,Select,Update,Erase}Statement<T, ConnType>` and
`db::BasicDefaultConnection<ConnType>` — NO default backend, and no ORM module imports
`storm_db_sqlite`. The familiar names are alias templates in `src/storm_defaults.cppm` (same
namespaces) that default `ConnType = sqlite::Connection`; `import storm;` re-exports it, while a TU
importing individual modules must add `import storm_defaults;` to use the short names. Aliases cannot
be specialised/forward-declared under the old name, and diagnostics/traits see `Basic*`. `SchemaStatement::create_table_if_not_exists()`
/ `create_indexes_if_not_exist()` no longer default `ConnType` — pass a connection or name it
(`create_table_if_not_exists<sqlite::Connection>()`). Enforced by `scripts/ci/check_orm_backend_imports.py`
(commit.sh + CI's `script-guards` job) and `tests/db/test_backend_layering.cpp`. See
[MODULE_SYSTEM.md](docs/internals/architecture/MODULE_SYSTEM.md#step-4-the-default-backend-lives-in-one-module-storm_defaults). `SelectStatement::Query` carries the full QuerySet chain (`where`, `limit`,
`offset`, `order_by`, `join`, `left_join`, `distinct`, `values`, `group_by`, aggregates, `first`, `get`,
`rows`) and `QuerySet` is a thin wrapper holding one `Query`. `DefaultConnection::set/get/try_get/has/clear`
replace the removed `QuerySet::set_default_connection`/`get_default_connection`/`has_default_connection`/
`clear_default_connection` (**BREAKING**, pre-release). `get()` aborts in every build mode when the thread
has no default; use `has()`/`try_get()` to probe. `first()`/`get()` re-check the query shape at execute time,
so chaining `order_by`/`offset`/`join` after them is safe. Statements are single-use (`query()` moves `*this`).

## Testing

```bash
# SQLite + PostgreSQL, one process (~38s; see
# docs/internals/testing/TESTING.md#local-test-suite-speed).
# PostgreSQL defaults to `dbname=storm_db` with no variable set (#1145); export
# STORM_PG_CONNSTR for another server, or set it to `off` for SQLite only.
./build/debug/tests/storm_tests

# Same, via ctest: STORM_TEST_SHARDS (default 8) parallel gtest shards, ~13-22s
# (#994). No per-test CTest entries: filter with --gtest_filter, not `ctest -R`
# (-DSTORM_TEST_SHARDS=0 restores them). CI and commit.sh run the same test presets
# (#1152); CI adds its own connstr and GTEST_SHUFFLE=1.
# Test TUs compile in groups only in CI (#1031): STORM_TEST_GROUP_SIZE defaults to 0 (one TU per file,
# which scripts/compile_time/*.py need); CI configures 8 on the jobs that build and run
# storm_tests, except the PG 14 leg (the only one that builds and runs the ungrouped suite). Reproduce a
# CI grouping failure with `cmake --preset ninja-debug -DSTORM_TEST_GROUP_SIZE=8`.
ctest --preset ninja-debug

# SQLite only
ctest --preset ninja-debug-sqlite

# Filter specific tests
./build/debug/tests/storm_tests --gtest_filter="SelectTest.*"
```

See [docs/internals/testing/TESTING.md](docs/internals/testing/TESTING.md) for PostgreSQL test isolation details and the local test-speed findings.

### Thorough Testing Checklist

Every new feature or modification MUST include thorough tests covering these categories:

**Where a test goes**: add it to an existing file of the same topic (`tests/<category>/test_<topic>.cpp`).
A new file is for a different model or import set, a `_pg`/`_sqlite` half, per-file compile flags, or a
file already near ~10 s compile. YAML versus C++ is a matter of convenience, not compile time.

#### Expression/Filter Features (WHERE, HAVING, future clauses)
- **All 6 comparison operators**: `==`, `!=`, `>`, `>=`, `<`, `<=`
- **Special expressions**: `IN` (multiple values), `BETWEEN` (range), `LIKE` (pattern), `IS NULL` / `IS NOT NULL` (null checks)
- **Logical combinations**: `AND`, `OR`, complex nested `(A && B) || C`
- **Type coverage**: Test with int, string, double at minimum

#### CRUD Operations (INSERT, UPDATE, DELETE)
- Single item operation
- Batch operation (multiple items)
- Batch at SQLite limit boundary (999 params)
- Operation on empty dataset
- Operation with all supported field types (int, string, double, bool, optional, blob)

#### Query Modifiers (ORDER BY, LIMIT, OFFSET, GROUP BY, DISTINCT)
- Modifier in isolation
- Modifier + WHERE
- Modifier + JOIN
- Modifier + WHERE + JOIN (all combined)
- Multiple modifiers together (e.g., ORDER BY + LIMIT + OFFSET)

#### Query Results
- Non-empty result set (happy path)
- Empty result set (filters exclude all)
- Single-row result
- Large result set (100+ rows)

#### Chaining & Caching
- Both chaining positions where applicable (e.g., `group_by().having().count()` AND `group_by().count().having()`)
- Repeated identical queries (statement caching correctness)
- Different queries on same QuerySet (cache invalidation)

#### Error Handling
- Invalid inputs where applicable
- Error paths tested via the fake C-API policies (`tests/db/test_sqlite_fake_errors.cpp` / `test_pq_fake_errors.cpp` pattern, #784/#787)

#### Cross-Backend
- Tests use TYPED_TEST with DatabaseTypes to run on both SQLite and PostgreSQL

## Python Bindings

```bash
cmake --preset ninja-python && cmake --build --preset ninja-python
PYTHONPATH=build/python/python python3 python/benchmark.py  # Performance comparison
PYTHONPATH=build/python/python python3 python/demo.py       # CRUD demo
```

**APIs**: `insert()`, `fast_insert(name, age)`, `fast_insert_many(names, ages)`, `bulk_insert()`, `select()`, `select_array()` (NumPy), `select_where()`, `count()`, `remove()`, `remove_all()`

See [python/README.md](python/README.md) for API docs, [docs/guide/features/PYTHON_BINDINGS.md](docs/guide/features/PYTHON_BINDINGS.md) for architecture, performance, and pitfalls.

## Documentation

- [docs/internals/architecture/](docs/internals/architecture/) - Design decisions, module system
- [docs/internals/building/](docs/internals/building/) - Getting started, common tasks
- [docs/internals/performance/](docs/internals/performance/) - Performance results
- [docs/guide/reference/](docs/guide/reference/) - Field types
- [docs/internals/compiler/](docs/internals/compiler/) - Compiler issues
- [docs/guide/reference/MIGRATIONS.md](docs/guide/reference/MIGRATIONS.md) - Atlas schema migrations
- [benchmarks/README.md](benchmarks/README.md) - Benchmark system guide
- [.claude/agents/rule-standards.md](.claude/agents/rule-standards.md) - C++ Core Guidelines (RAII, type safety, Rule of Zero/Five, concepts)
