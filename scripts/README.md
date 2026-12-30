# Storm Scripts

Utility scripts for the Storm ORM project, grouped by what they serve. Each group keeps its
self-tests in its own `tests/` folder, so a script and its test sit one `cd` apart.

| Folder | What lives there |
|---|---|
| `tidy/` | clang-tidy runner (`run_clang_tidy.py`) and its skip-list |
| `coverage/` | `coverage-run-batched.sh`, the PostgreSQL login check, the lcov line-coverage parser and the uncovered-lines report |
| `commit/` | the pre-commit guard table (`pre_commit_guards.py`) and the staged-file skip planner (`smart_skip.py`) |
| `ci/` | CI helpers and checkers: change classification, digest pins, vendored CPM.cmake consistency (`check_cpm_vendored.py`, #851), agent frontmatter, ORM backend imports, no `std::format` in modules or shared test headers (`check_no_std_format.py`), no two YAML test cases with the same normalised input (`check_yaml_duplicates.py`; needs PyYAML), SonarCloud gate, the red-nightly tracking issue (`nightly_alert.py`, #720: stdlib, needs `gh` and a token with `actions: read` and `issues: write`), Atlas migration check (`atlas_migration_check.py`; needs the `atlas` CLI and a built `storm_schema`, so CI runs it, and its stub-driven test runs in `script-guards`) |
| `compile_time/` | compile-time measurement: `time_trace.py`, `ninjalog_stats.py`, `compile_time_probe.py` and their shared replay harness |

`split_unified_cases.py` stays at the top level: `tests/CMakeLists.txt` invokes it at build time.
`group_test_sources.py` (#1031) stays there for the same reason: `tests/CMakeLists.txt` invokes it at build time to write the group TUs that compile the test sources of `tests/crud`, `tests/query`, `tests/schema`, `tests/db` and `tests/errors` together (`STORM_TEST_GROUP_SIZE`: default `0`, one TU per file, which the compile-time scripts need; CI passes 8 on the jobs that build and run `storm_tests`, except the PG 14 leg). It has no PyYAML or other dependency. It hoists each member's includes that precede its first `import` (any import spelling, a `#pragma` stops the hoisting), and it fails (exit 1, naming the file) on a member with a `#define`, `#undef` or conditional before its first `import`, or with `#define STORM_SPLIT_TYPES` anywhere: such a member must stay its own TU. It also fails on a member outside the repository or an output outside the working directory (`tests/CMakeLists.txt` runs it in the CMake binary directory, which may be outside the repository).
`update_cpm.py` stays there too: a manual script that vendors a CPM.cmake release (see
[COMMON_TASKS.md](../docs/internals/building/COMMON_TASKS.md#updating-the-vendored-cpmcmake)).

## Clang-Tidy Script

`run_clang_tidy.py` (stdlib Python, #692; it was a bash script) runs clang-tidy over the
Storm codebase with the root `.clang-tidy` configuration. Run it from the repo root.

### Prerequisites

- Release build with compile_commands.json: `cmake --preset ninja-release`

### Usage

```bash
# Staged lines only (default, = --diff)
./scripts/tidy/run_clang_tidy.py

# The lines this branch changed since <ref> (what CI runs on a PR, #910); nothing needs to be staged
./scripts/tidy/run_clang_tidy.py --diff --base origin/develop

# Whole-file scan of the staged files / of the whole tree
./scripts/tidy/run_clang_tidy.py --full
./scripts/tidy/run_clang_tidy.py --all

# Auto-apply fixes, then re-check
./scripts/tidy/run_clang_tidy.py --fix

# Limit parallel jobs
./scripts/tidy/run_clang_tidy.py -j 4
```

### Options

| Option | Description |
|--------|-------------|
| `--diff` / `--full` / `--all` | Scope: staged lines (default), staged files, or every C++ file under `src/`, `tests/`, `benchmarks/`. The last one given wins. |
| `--base <ref>` | With `--diff`/`--full`: lint what `HEAD` changed since `<ref>` (`git diff <ref>...HEAD`) instead of the staged changes — for CI, where nothing is staged. Needs the merge base in the checkout (unshallow first); an unknown ref or `--base` with `--fix`: exit 2. |
| `--fix` | Apply suggested fixes automatically (use with caution) |
| `-j N` | Number of parallel jobs (default: min(cores, MemAvailable GB / 2), at least 1). Not a positive integer: exit 2. |

Unrecognised arguments are ignored, as they were in the shell version.

### Notes

- Files clang-tidy cannot parse (textual headers that need `import storm;`, a toolchain crash)
  and the vendored `src/orm/generator.cppm` are listed by exact path — the lists, and why each
  entry is there, live in `clang_tidy_skiplist.py`. `--diff` drops their sections before clang-tidy
  runs; `--full`/`--all` run it and forgive a parse failure or crash on a listed file (the vendored
  file is never run). `#include` fragments are never run standalone: all modes lint them through their
  parent translation unit (#754).
- Where it runs (#910): not in the pre-commit hook any more. CI's `clang-tidy` job (only when C++ or the tidy plumbing changed, `HAS_TIDY_CHANGES`, #913) runs
  `--diff --base <PR base>` after its own release build (which supplies `compile_commands.json` and the
  BMIs), and `clang-tidy-sweep.yml` runs `--all` weekly for drift on lines no PR touched.
- `PCH` flags are stripped from a temp copy of `compile_commands.json` before clang-tidy replays it.
- A crash or an unexpected parse failure fails the run rather than reading as clean.
- A TU that exceeds the 240 s timeout, or is killed by a signal, fails the run (#556).
- The default job count still follows `MemAvailable` (#555), carried over unchanged by the port.
- Tested by `tidy/tests/test_clang_tidy_skiplist.py`, `tidy/tests/test_run_clang_tidy.py` and
  `tidy/tests/test_run_clang_tidy_full.py`, which run the real script against a fake clang-tidy and
  clang-tidy-diff.py built by `tidy/tests/tidy_toolchain.py` (a fixture, not a test).

---

## SonarCloud Quality Checks

Use the `sonar` CLI to inspect code quality. Auth is stored in the OS keychain via `sonar auth login`.

### Prerequisites

1. **`sonar` CLI** - Install and authenticate once:
   ```bash
   sonar auth login
   ```

### Usage

```bash
# Develop branch: quality gate, then its issues
sonar api get "/api/qualitygates/project_status?projectKey=shevchenkcoigor_storm&branch=develop" &&
  sonar list issues --project shevchenkcoigor_storm --branch develop --format table

# A PR (new code only)
sonar api get "/api/qualitygates/project_status?projectKey=shevchenkcoigor_storm&pullRequest=48" &&
  sonar list issues --project shevchenkcoigor_storm --pull-request 48 --format table
```

The gate call comes first because `sonar list issues` prints "No issues found" and exits 0 even for a
project or PR that does not exist, while the gate call fails with HTTP 404 (#781).

### Using with Claude Code Slash Commands

Inside Claude Code, you can use slash commands:

```
/sonarcloud-status              # Auto-detect PR from current branch
/sonarcloud-status 48           # Check PR #48
/sonarcloud-branch              # Alias for sonarcloud-status
```

### Example

```bash
$ sonar list issues --project shevchenkcoigor_storm --pull-request 48 --format table

Detecting PR for branch: claude/my-feature-branch
Found PR #48

=== SonarCloud Analysis for PR #48 ===

📊 Quality Gate Status:
✅ PASSED

📈 Metrics:
  new_bugs: 0
  new_vulnerabilities: 0
  new_code_smells: 5
  new_duplicated_lines_density: 1.21

🐛 Issues Summary:
  Total Issues: 5

Top 10 Issues:

[MINOR] CODE_SMELL: Define each identifier in a dedicated statement.
  File: src/orm/statements/insert.cppm (Line 198)
  Rule: cpp:S1659
  Effort: 5min

...

📋 Code Duplications:
  New duplicated blocks: 4
  New duplicated lines: 44
  Duplication density: 1.21%

Duplication details (from PR files):

  src/orm/statements/base.cppm:
    Lines 105-119 in src/orm/statements/base.cppm
    ↔     Lines 130-144 in src/orm/statements/base.cppm

  src/orm/statements/distinct.cppm:
    Lines 194-214 in src/orm/statements/distinct.cppm
    ↔     Lines 283-303 in src/orm/statements/select.cppm

🔗 Links:
  Dashboard: https://sonarcloud.io/dashboard?id=shevchenkcoigor_storm&pullRequest=48
  Issues: https://sonarcloud.io/project/issues?pullRequest=48&...

=== Summary ===
✅ PR #48 is ready (quality gate passed)
```

### Notes

- **Auto-detection**: When run without arguments, the script uses `gh pr view` to find the PR associated with the current Git branch
- **Duplication details**: Shows exact line ranges where code is duplicated, including cross-file duplications
- **PR-specific metrics**: The summary metrics (blocks, lines, density) are specific to new code in the PR; detailed locations show all duplications in modified files

## Agent Frontmatter Check

Validates that every `.claude/agents/*.md` file has a single-line `description:` in its
YAML frontmatter.

### Why

Claude Code parses each agent file's frontmatter to register the agent. In YAML an unquoted
scalar ends at the first line starting in column 0, so a `description:` written across real
newlines terminates early, the parse fails, and **the agent is dropped silently** — it never
appears in the available-agents list and cannot be dispatched, with no warning emitted.

`storm-sql-reviewer` and `storm-buildsystem-reviewer` both shipped this way and were
undispatchable from the day they merged, which left CLAUDE.md rule #13 partly unenforceable
(issue #543). A diff review does not catch it: the broken file looks perfectly readable.

The fix and the enforced invariant: keep `description:` on **one physical line**, writing
newlines as literal `\n` escapes — the form used by every agent file that loads correctly.

### Usage

```bash
./scripts/ci/check_agent_frontmatter.py              # defaults to .claude/agents
./scripts/ci/check_agent_frontmatter.py some/dir     # validate another directory
./scripts/ci/tests/test_check_agent_frontmatter.py   # self-test (stdlib unittest)
```

Exit code `0` = all agent files valid, `1` = at least one invalid.

### Where it runs

- **`commit.sh`** — whenever a `.claude/agents/*.md` file is staged (and runs the self-test too when the checker or its test is staged). Runs before the
  step-count early exit, since an agent-only commit skips every C++/cmake step and is
  exactly the commit that can introduce this bug.
- **CI** — the `script-guards` job in `.github/workflows/ci.yml` (`pre_commit_guards.py --all`),
  which also self-tests the validator. Emits `::error file=…` annotations so failures land on the file in the PR diff.

### Notes

- Not a strict YAML validation. The descriptions contain unquoted `:` characters that a strict
  parser rejects but Claude Code's lenient parser accepts — the physical line span, not YAML
  validity, is what distinguishes a loading file from a dropped one.
- A `.md` file with no opening `---` is treated as shared prose, not an agent, and skipped.
- An agent file with **no** `description:` at all is reported: it cannot be registered either.

## Sanitizer Flags Check

`ci/check_sanitizer_flags.py <build dir>` fails when a translation unit of a configured sanitizer
build lacks the `-fsanitize=` values of its `USE_SANITIZER` (#1154). It reads `CMakeCache.txt` and
`compile_commands.json`, so a configure is enough. Exit `0` = all instrumented, `1` = some are not,
`2` = nothing to judge.

- **CI**: a step of the `test` job's `ninja-asan-ubsan` and `ninja-tsan` legs, after `Configure`.
- **Self-test**: `ci/tests/test_check_sanitizer_flags.py`, also run by `commit.sh` through
  `commit/pre_commit_guards.py`.

## Change Classification (detect_changes.py)

Classifies a list of changed file paths into `HAS_SRC_CHANGES` / `HAS_TEST_CHANGES` /
`HAS_CPP_CHANGES` / `HAS_CMAKE_CHANGES` / `HAS_BENCH_CHANGES` / `HAS_TIDY_CHANGES` / `HAS_FUZZ_CHANGES` flags — one place shared by
`commit.sh` (pre-commit smart skips over staged files) and the `changes` job in
`.github/workflows/ci.yml` (skips the `test` / `coverage` / `fuzz` / `clang-p2996-host-layout` jobs
on a PR that doesn't touch src/tests/cmake), so the two never classify the same file
differently.

### Usage

```bash
git diff --cached --name-only | ./scripts/ci/detect_changes.py
# HAS_SRC_CHANGES=true
# HAS_TEST_CHANGES=false
# HAS_CPP_CHANGES=true
# HAS_CMAKE_CHANGES=false
# HAS_BENCH_CHANGES=false
# HAS_TIDY_CHANGES=true   (C++, scripts/tidy/**, or ci.yml: whether the PR clang-tidy job has work, #913)
# HAS_FUZZ_CHANGES=false  (fuzz/** or cmake/fuzz.cmake: ORed into run_heavy for the `fuzz` job, #531)

./scripts/ci/tests/test_detect_changes.py   # self-test
```

Output is `KEY=true|false` lines meant to be `eval`'d into shell variables:
```bash
eval "$(git diff --cached --name-only | ./scripts/ci/detect_changes.py)"
```

### Where it runs

- **`commit.sh`** — over staged files, to skip format/tests when nothing
  they could affect changed.
- **CI** — the `changes` job in `.github/workflows/ci.yml`, which also self-tests the
  script before using its output. `run_heavy` (the job's output) additionally forces a
  full run whenever the diff touches CI plumbing itself (`.github/workflows/`, `scripts/`,
  `.githooks/`, `CMakePresets.json`, `commit.sh`), regardless of the flags above. The
  clang-tidy job is the exception: it reads `run_tidy` (from `HAS_TIDY_CHANGES`: C++,
  `scripts/tidy/**`, `ci.yml`) and ignores the rest of that plumbing, since `--diff` lints
  changed C++ lines only (#913).

## Script Self-Tests (scripts/*/tests/)

Self-tests live under each group's `tests/` folder. Among them are `test_coverage_gate.py`, which covers `coverage/coverage_gate.py` (the lcov line-coverage parser and 100% gate used by CI's `coverage` job, and the `pg-check` login check),
holds its default connection string equal to the one in `tests/test_db_helpers.h` and keeps the test presets and both
shell scripts from setting one (#1145, only the `*-sqlite` presets set `off`), and scans `commit.sh` and
`coverage-run-batched.sh` for bash-4-only constructs (#689, macOS has bash 3.2),
`test_libcxx_modules_symlink.py` (Python, needs cmake and ninja), which covers `cmake/libcxx.cmake` rather
than a script, `test_pyyaml_check.py` (Python, plain cmake), which covers `cmake/pyyaml.cmake`'s configure-time PyYAML check (#703),
`test_cpm_cache_check.py` (Python, plain cmake), which covers `cmake/cpm-cache.cmake`'s configure-time check for a CPM checkout left empty by an interrupted clone (#705),
`test_silent_test_passes.py` (Python, needs cmake, ctest, ninja and a C++ compiler), which covers that a UBSan finding and a test preset with nothing built both fail (#1151),
`test_ratio_gate.py` (Python, plain `python3`), which covers `benchmarks/scripts/ratio_gate.py` — the storm/raw ratio gate of `bench-ratio.yml` — and runs that workflow step's real `run:` block on fixture gbench JSON (#752),
and `test_session_start_hook.py` (Python, needs `git`), which covers
`.claude/hooks/session-start.sh` — the SessionStart hook that wires `core.hooksPath` (and
so decides whether `commit.sh` runs at all, #651). `test_commit_self_heal_configure.py` (Python, needs `git`) covers `commit.sh` itself: it runs the real
script in a throwaway repo against a stub `cmake`, and checks that each self-heal configure fails
its step with the CMake error in that step's log, and that a configured tree never reconfigures
(#674), and that the hook never configures or builds `build/release` nor runs clang-tidy (#910).
Every self-test is Python and runs individually or as a suite:

```bash
for t in scripts/*/tests/test_*.py; do python3 "$t" || echo "FAILED: $t"; done
```

`test_sonar_status_commands.py` (needs `bash`) covers the `/sonarcloud-status` and `/sonarcloud-branch` command files: it runs their bash blocks against a fake `sonar` and checks that a failed quality-gate call stops the block before `list issues` (#781).

The agent-frontmatter checker and the helpers `commit.sh` delegates to (#688) are Python, so their
self-tests are too: `test_check_agent_frontmatter.py`, `test_check_ci_digests.py`,
`test_check_orm_backend_imports.py`, `test_check_no_std_format.py`, `test_check_yaml_duplicates.py` (needs **PyYAML**; builds throwaway corpora, then runs the checker over the real `tests/test_cases/*.yaml`), `test_cpm_cold_cache.py` (needs `git` too: a static policy check that every pinned CPM/FetchContent call ends with `GIT_SHALLOW FALSE`, #709), `test_detect_changes.py`, `test_fuzz_job.py` (pins ci.yml's `fuzz` job, #531: its gate, its place in `ci-gate`, a harness list equal to `fuzz/CMakeLists.txt`'s, and runs its smoke-run script under `bash` against fake harness binaries), `test_fuzz_workflow.py` (needs `jq`: pins `fuzz.yml`, the weekly long fuzzing run, #941, and runs its scripts against a fake `gh` and fake harnesses), `test_ci_requires_pg.py` (every `ci.yml` step that names a PostgreSQL server also sets `STORM_REQUIRE_PG`, #1133), `test_clang_tidy_skiplist.py`, `test_run_clang_tidy.py`,
`test_run_clang_tidy_full.py` (the last two need `git` and `/bin/sh` as well), `test_session_start_hook.py` (needs `git`: it `git init`s a throwaway repo and makes a real commit through the wired hook), `test_git_hooks_cmake.py` (needs **cmake ≥ 3.30 and git**: configures throwaway trees with the real `cmake/git-hooks.cmake` and checks `core.hooksPath` after each: a top-level clone, a worktree, a source archive inside another repository, and a consumer that `add_subdirectory`s Storm, #995), `test_commit_self_heal_configure.py` (needs `git`; stubs `cmake`/`ninja`/`ctest`/`psql`, so no toolchain), `test_cmake_format_target.py` (needs **cmake ≥ 3.16 and ninja**: its harness configures with `-G Ninja`, the docker/ci image has no `make`; covers `cmake/format.cmake`'s stub `cmake-format` target, which fails naming the missing tool in the cmake-format step's own log, #690), `test_ninjalog_stats.py` and `test_time_trace.py` (pin the two compile-time numbers that are plausible when wrong: the module-edge dedup and scan-edge exclusion, and the `--precompile` replay with the modmap's `-fmodule-output` dropped; no compiler), `test_coverage_parallel.py` (drives the real `coverage-run-batched.sh` with a fake gtest binary, #268; needs GNU `nproc` and at least 3 cores), `test_sweep_workflow.py` (runs the sweep workflow step's script under `bash`), `test_coverage_gate.py`,
`test_group_test_sources.py` (stdlib only: the pure hoisting and group-text functions over fake members, the write-only-if-changed helper, the path confinement, the command line, and the real members of all five grouped directories, with the exclusions read from `tests/CMakeLists.txt`),
`test_split_unified_cases.py` (needs **PyYAML**, the one self-test that does: it runs the real `split_unified_cases.py`, which imports `yaml`, over throwaway corpora and over the real `tests/test_cases/*.yaml`, and pins the multi-file rules (#846: duplicate names, unknown `query_type`, rewrite-only-when-changed) the `expected_sql` / `expected_sql_sqlite` / `expected_sql_pg` rules, #818/#844, the unquoted date / datetime error that names the case and key, #853, and the `join` slice — a case on `dataset: relations` goes there whatever its `query_type`, while the SQL it may pin still follows its runner group, #869, and likewise the `models` slice for `dataset: keys`, #872; CI's `script-guards` installs PyYAML if the runner lacks it),
`test_yaml_to_json.py` (needs **PyYAML**: runs `benchmarks/scripts/yaml_to_json.py` over throwaway YAML — a misspelled key exits 1 and writes nothing, `aggregations`/`values` pass through — and over the real benchmark corpus, #868),
`test_pre_commit_guards.py`, `test_smart_skip.py`, `test_sonar_gate.py` (stdlib `unittest`, need
only `python3` unless noted, no syntax newer than 3.9) run the same way. They share `scripts/lib/testing.py` (`run()`, `scratch_dir_in_repo()`, `environment_without_git_hook_variables()` - the scrub every test that runs `git` in a throwaway repo needs, since `commit.sh` runs them from a hook whose `GIT_INDEX_FILE` would otherwise point `git` at the real repository); staging it reruns the tests that import it, and `scripts/lib/tests/test_testing.py` covers the helpers themselves. Each also runs in `commit.sh` when it is staged.

Every self-test here is a row (step) of `pre_commit_guards.py`'s `GUARDS` table, except those in its
`NOT_GUARDED` map; `test_pre_commit_guards.py` fails on one in neither. CI's `script-guards` job runs
the whole table with `pre_commit_guards.py --all` — every guard, whatever changed, continuing past a
failure so one run reports them all (#708). So a new self-test reaches CI by becoming a guard row.

`commit.sh` is a thin bash orchestrator (sequencing `cmake`/`ninja`/`git`, exit codes); its logic lives in:

| Helper | What it does |
|---|---|
| `pre_commit_guards.py` | The staged-file guards as one table (trigger regex → checker/self-test → BLOCK message). Run **before** `commit.sh`'s `TOTAL_STEPS==0` early exit. Add a guard by adding a `Guard(...)` row to `GUARDS`. `--all` runs every row regardless of staged files and continues past a failure — CI's `script-guards` job (#708). |
| `sonar_gate.py` | Not a `commit.sh` helper: ci.yml's `sonar-gate` job (#711). Waits for the SonarCloud app's check run on the PR head and fails unless it is `success`; passes at once on `merge_group`/`push`/`schedule`, so the merge queue never waits on a check the app does not post. |
| `smart_skip.py` | The smart-skip decision table: reads `detect_changes.py`'s `HAS_*` output, prints the `RUN_*` switches and `SKIP_NOTE` for `commit.sh` to `eval`. |
| `run_clang_tidy.py` | The clang-tidy runner: CI's `clang-tidy` job calls it `--diff --base <PR base>` (#910), the weekly sweep `--all` (#692). Not a pre-commit step. |
| `clang_tidy_skiplist.py` | The files clang-tidy must not open: `KNOWN_UNPARSEABLE`, the vendored file, and the diff filter. Imported by `run_clang_tidy.py` (a library; its `--keep` CLI went with `commit.sh`'s BMI probe, #910). |
| `coverage_gate.py` | The coverage gate used by CI's `coverage` job (#765; `commit.sh` dropped its copy in #793): `check` reads the `lcov --summary` text on stdin, compares the line row to 100.0 and lists the uncovered lines on a miss; `line-coverage` prints the bare percentage; `pg-check` checks with `psql` that the role in `STORM_PG_CONNSTR` (unset: the tests' `dbname=storm_db`) logs in and may create schemas, and prints why not (#1133; `commit.sh` blocks on it, `coverage-run-batched.sh` warns); `uncovered` prints just the uncovered files and line ranges from `build/debug/coverage/coverage-filtered.lcov` under the cwd (no arguments; it was `uncovered_lines.py` until #776). |

### Prerequisites

Every self-test needs `python3`; those with more are noted in the list above. The one that skips on a missing tool needs more than that:

| Test | Needs |
|---|---|
| `test_libcxx_modules_symlink.py` | **cmake at the project's own `cmake_minimum_required`** (read from `CMakeLists.txt`, today 3.30) **and ninja** — its harness declares that same floor and configures with `-G Ninja`, so either one missing aborts every configure before `cmake/libcxx.cmake` is read |

`test_libcxx_modules_symlink.py` reports the tools it is about to use on its first line of
output, then **skips** the whole file with one explanatory line when either is unusable (issue #645) rather
than reporting six opaque `cmake configure failed` scenarios — the shape Ubuntu 24.04's
cmake 3.28 produced. Under `CI` it fails instead of skipping: there the toolchain comes from
the digest-pinned `storm-ci` image, so a missing prerequisite means a broken image, not an
older machine, and a skip would report green for a test that never ran.

To run it elsewhere, upgrade the tool.
