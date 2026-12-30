#!/usr/bin/env python3
"""Run commit.sh's staged-file guards (issue #688).

Each guard is "if a staged file matches TRIGGER, run these checks and BLOCK the
commit when one fails". There used to be one copy-pasted bash block per guard;
they are now rows of GUARDS below and share one runner. Stdlib only, no syntax
newer than Python 3.7, so macOS system python3 runs it.

    printf '%s\\n' "$staged" | scripts/commit/pre_commit_guards.py [--log-file NAME]  3> logfile
    (commit.sh opens fd 3 on the log file; NAME is only shown to the user)
    scripts/commit/pre_commit_guards.py --all     (CI: every guard, every step, stdin ignored)

Exit: 0 = every triggered guard passed (or none triggered), 1 = a guard blocked.

WHY CI RUNS --all (#708). The hook is local and bypassable — an unwired clone
(#651), a web edit, a merge — and it only runs the guards a commit's files
trigger, so a broken shared helper can pass the commit that broke it. CI is what
checks the merged tree, so it runs the whole table from one job. A new guard is
therefore covered in CI by adding its row here, with no workflow edit.

WHY THIS RUNS BEFORE commit.sh's TOTAL_STEPS==0 EARLY EXIT. A commit that
touches only a guard's own files has no C++ or cmake, so every other step is
skipped and TOTAL_STEPS would be 0 — exactly the commit that can break the
guarded property. Gating the guards on the step count would make each one miss
its own failure case. commit.sh therefore calls this before counting steps.

Each guard also fires when commit.sh itself, or a file its self-test copies into
a throwaway repo, is staged, because changing those can break the self-test.
"""
import argparse
import os
import pathlib
import re
import subprocess
import sys
from typing import NamedTuple, Optional, Sequence, Tuple

ROOT = pathlib.Path(__file__).resolve().parents[2]
# The descriptor commit.sh opens on the self-heal log (`3> logfile`). A constant, not
# an option: no value from the command line ever selects a file or descriptor.
LOG_FD = 3

RED = "\033[0;31m"
BOLD = "\033[1m"
DIM = "\033[2m"
RESET = "\033[0m"


class Step(NamedTuple):
    trigger: Optional[str]  # None = runs whenever the guard is triggered
    command: Sequence[str]
    blocked: str            # text after "COMMIT BLOCKED — " when it fails


class Guard(NamedTuple):
    name: str
    trigger: str            # regex matched against each staged path
    steps: Tuple[Step, ...]
    ok: str                 # text after "✓ " when every step passed
    # Step output goes to the LOG_FD stream, not the terminal. All logged guards share
    # that one stream (commit.sh opens a single fd), so a second one needs its own fd.
    log: bool = False


def script(relative):
    return [str(ROOT / relative)]


# --- agent frontmatter (#543) ---
# A multi-line `description:` makes Claude Code drop the agent SILENTLY — the bug
# that left storm-sql-reviewer and storm-buildsystem-reviewer undispatchable from
# the day they merged. The self-test runs first so a broken checker is not
# reported as broken agents.
AGENT_FRONTMATTER = Guard(
    "agent frontmatter",
    r"^(\.claude/agents/.*\.md|scripts/ci/(tests/test_)?check_agent_frontmatter\.py)$",
    (
        Step(r"^scripts/ci/(tests/test_)?check_agent_frontmatter\.py$",
             script("scripts/ci/tests/test_check_agent_frontmatter.py"),
             "agent frontmatter self-test failed"),
        Step(None, script("scripts/ci/check_agent_frontmatter.py"), "invalid agent frontmatter"),
    ),
    "agent frontmatter valid",
)

# --- clang-tidy runner and skip-list (#550, #692) ---
# scripts/tidy/clang_tidy_skiplist.py is the one list both run_clang_tidy.py --diff and the
# weekly --all sweep consult for files clang-tidy cannot parse standalone. The runner tests drive the real script against
# a fake clang-tidy / clang-tidy-diff.py (tests/tidy_toolchain.py), so that helper is a
# trigger too.
TIDY_SKIPLIST = Guard(
    "clang-tidy runner",
    r"^scripts/tidy/(clang_tidy_skiplist|run_clang_tidy)\.py$"
    r"|^scripts/tidy/tests/(test_clang_tidy_skiplist|test_run_clang_tidy|test_run_clang_tidy_full|tidy_toolchain)\.py$"
    r"|^scripts/lib/testing\.py$",
    (Step(None, script("scripts/tidy/tests/test_clang_tidy_skiplist.py"),
          "clang-tidy skip-list self-test failed"),
     Step(None, script("scripts/tidy/tests/test_run_clang_tidy.py"),
          "clang-tidy runner (--diff) self-test failed"),
     Step(None, script("scripts/tidy/tests/test_run_clang_tidy_full.py"),
          "clang-tidy runner (--full/--all) self-test failed")),
    "clang-tidy runner self-tests passed",
)

# --- clang-tidy sweep exit code (#725) ---
# The sweep pipes the runner through tee; the summary's "Exit code" must be the
# runner's status, not tee's. The self-test runs the workflow step's real script.
SWEEP_WORKFLOW = Guard(
    "clang-tidy sweep exit code",
    r"^(\.github/workflows/clang-tidy-sweep\.yml|scripts/ci/tests/test_sweep_workflow\.py)$",
    (Step(None, script("scripts/ci/tests/test_sweep_workflow.py"),
          "clang-tidy sweep exit-code self-test failed"),),
    "clang-tidy sweep exit-code self-test passed",
)

# --- clang-tidy PR step (#910) ---
# ci.yml's `clang-tidy` job is the only per-PR clang-tidy gate now that the
# pre-commit hook no longer runs it, so its shape (own job, PR + merge queue, --base, in ci-gate,
# no --fix) is pinned and its real script is run against a stub git and runner.
TIDY_PR_STEP = Guard(
    "clang-tidy PR step",
    r"^(\.github/workflows/ci\.yml|scripts/ci/tests/test_tidy_pr_step\.py)$",
    (Step(None, script("scripts/ci/tests/test_tidy_pr_step.py"), "clang-tidy PR step self-test failed"),),
    "clang-tidy PR step self-test passed",
)

# --- CI requires PostgreSQL (#1133) ---
# A PostgreSQL test that cannot connect skips unless STORM_REQUIRE_PG is set, and a skip keeps the
# job green, so every ci.yml step that names a server must set it.
CI_REQUIRES_PG = Guard(
    "CI requires PostgreSQL",
    r"^(\.github/workflows/ci\.yml|scripts/ci/tests/test_(ci_requires_pg|tidy_pr_step)\.py)$",
    (Step(None, script("scripts/ci/tests/test_ci_requires_pg.py"), "CI requires-PostgreSQL self-test failed"),),
    "CI requires-PostgreSQL self-test passed",
)

# --- fuzz CI job (#531) ---
# ci.yml's `fuzz` job is the only build of fuzz/. Its gate, its place in ci-gate's needs: and
# its smoke-run loop are pinned, the loop is run against fake harnesses, and its harness list must
# match fuzz/CMakeLists.txt. The self-test borrows test_tidy_pr_step.py's workflow helpers.
FUZZ_JOB = Guard(
    "fuzz CI job",
    r"^(\.github/workflows/ci\.yml|fuzz/CMakeLists\.txt|scripts/ci/tests/test_(fuzz_job|tidy_pr_step)\.py)$",
    (Step(None, script("scripts/ci/tests/test_fuzz_job.py"), "fuzz CI job self-test failed"),),
    "fuzz CI job self-test passed",
)

# --- long fuzzing run (#941) ---
# fuzz.yml runs weekly and never on a PR, so its shape is pinned and its scripts are run against a
# fake gh and fake harnesses. The self-test borrows the helpers of the two fuzz-job self-tests.
FUZZ_WORKFLOW = Guard(
    "long fuzzing workflow",
    r"^(\.github/workflows/(ci|fuzz)\.yml|fuzz/CMakeLists\.txt|scripts/ci/tests/test_(fuzz_workflow|fuzz_job|tidy_pr_step)\.py)$",
    (Step(None, script("scripts/ci/tests/test_fuzz_workflow.py"), "long fuzzing workflow self-test failed"),),
    "long fuzzing workflow self-test passed",
)

# --- nightly red alert (#720) ---
# ci.yml's `nightly-alert` job opens, or comments on, the one tracking issue when a scheduled run's
# `CI gate` did not pass. Its self-test pins the job's wiring (schedule only, after ci-gate, never in
# ci-gate's needs:, minimal permissions) and runs the helper against a fake gh.
NIGHTLY_ALERT = Guard(
    "nightly red alert",
    r"^(\.github/workflows/ci\.yml|scripts/ci/(nightly_alert\.py|tests/test_(nightly_alert|tidy_pr_step)\.py))$",
    (Step(None, script("scripts/ci/tests/test_nightly_alert.py"), "nightly red alert self-test failed"),),
    "nightly red alert self-test passed",
)

# --- SessionStart hook wiring (#651) ---
# .claude/hooks/session-start.sh sets core.hooksPath, the only reason commit.sh
# runs at all in a clone that never configures a build, and .claude/settings.json
# is what declares it: without that entry the hook never runs. Its self-test also
# reads cmake/git-hooks.cmake, the other writer, for the value they must agree on.
SESSION_START_HOOK = Guard(
    "SessionStart hook wiring",
    r"^(\.claude/(hooks/session-start\.sh|settings\.json)|cmake/git-hooks\.cmake|scripts/commit/tests/test_session_start_hook\.py|scripts/lib/testing\.py)$",
    (Step(None, script("scripts/commit/tests/test_session_start_hook.py"),
          "SessionStart hook wiring self-test failed"),),
    "SessionStart hook wiring self-test passed",
)

# --- CMake core.hooksPath writer (#995) ---
# cmake/git-hooks.cmake writes core.hooksPath on configure, and only for Storm as the top-level
# project with its own .git: unguarded, it overwrote a consumer's hooks path and the enclosing
# repository's. The self-test configures throwaway trees with the real module. Needs cmake and git.
GIT_HOOKS_CMAKE = Guard(
    "CMake core.hooksPath writer",
    r"^(CMakeLists\.txt|cmake/git-hooks\.cmake|scripts/commit/tests/test_git_hooks_cmake\.py|scripts/lib/testing\.py)$",
    (Step(None, script("scripts/commit/tests/test_git_hooks_cmake.py"),
          "core.hooksPath writer self-test failed"),),
    "core.hooksPath writer self-test passed",
)

# --- self-heal configure (#674) ---
# The configure_if_missing calls must fail their step with the CMake error in its
# log; swallowed, a failed configure resurfaced as a misleading ninja error. The
# self-test runs commit.sh against stub cmake/ninja in a throwaway repo, so every
# file it copies in is a trigger too.
SELF_HEAL = Guard(
    "self-heal configure",
    r"^(commit\.sh|scripts/ci/detect_changes\.py|scripts/coverage/coverage_gate\.py"
    r"|scripts/commit/pre_commit_guards\.py|scripts/commit/smart_skip\.py"
    r"|scripts/ci/tests/test_cpm_cold_cache\.py"
    r"|scripts/commit/tests/test_commit_self_heal_configure\.py|scripts/lib/testing\.py)$",
    (Step(None, script("scripts/commit/tests/test_commit_self_heal_configure.py"),
          "self-heal configure self-test failed"),),
    "self-heal configure self-test passed",
    log=True,
)

# --- cmake-format stub target (#690) ---
# cmake/format.cmake's stub `cmake-format` target is what makes the cmake-format step
# name a missing tool in its own log. Needs plain cmake only.
CMAKE_FORMAT_TARGET = Guard(
    "cmake-format target",
    r"^(cmake/format\.cmake|scripts/lib/testing\.py|scripts/commit/tests/test_cmake_format_target\.py)$",
    (Step(None, script("scripts/commit/tests/test_cmake_format_target.py"),
          "cmake-format target self-test failed"),),
    "cmake-format target self-test passed",
)

# --- vendored CPM.cmake (#851) ---
# cmake/CPM_<version>.cmake is upstream's bootstrap vendored byte for byte; cmake/cpm.cmake
# records its version and SHA256. The checker runs on the real tree (no network) after its
# self-test, which feeds it trees built to break each rule.
CPM_VENDORED = Guard(
    "vendored CPM.cmake",
    r"^(cmake/(cpm|CPM_[^/]+)\.cmake|scripts/ci/(tests/test_)?check_cpm_vendored\.py|scripts/update_cpm\.py)$",
    (Step(r"^scripts/ci/(tests/test_)?check_cpm_vendored\.py$",
          script("scripts/ci/tests/test_check_cpm_vendored.py"),
          "vendored CPM.cmake self-test failed"),
     Step(None, script("scripts/ci/check_cpm_vendored.py"), "vendored CPM.cmake is inconsistent")),
    "vendored CPM.cmake consistent",
)

# --- PyYAML configure check (#703) ---
# cmake/pyyaml.cmake turns a Python without PyYAML into a configure-time error instead of a
# mid-build `No module named 'yaml'`. Needs plain cmake only.
PYYAML_CHECK = Guard(
    "PyYAML configure check",
    r"^(cmake/pyyaml\.cmake|scripts/ci/tests/test_pyyaml_check\.py)$",
    (Step(None, script("scripts/ci/tests/test_pyyaml_check.py"),
          "PyYAML configure check self-test failed"),),
    "PyYAML configure check self-test passed",
)

# --- Sonar status commands (#781) ---
# `sonar list issues` reports a clean result for a project or PR that does not exist, so the
# slash commands must ask for the quality gate first and stop when that call fails.
SONAR_STATUS_COMMANDS = Guard(
    "Sonar status commands",
    r"^(\.claude/commands/sonarcloud-(status|branch)\.md|scripts/ci/tests/test_sonar_status_commands\.py|scripts/lib/testing\.py)$",
    (Step(None, script("scripts/ci/tests/test_sonar_status_commands.py"),
          "Sonar status commands self-test failed"),),
    "Sonar status commands self-test passed",
)

# --- a failing run must not pass (#1151) ---
# UBSan carries on after a finding and ctest exits 0 on "No tests were found", so cmake/sanitizers.cmake
# and the test presets turn both into failures. Needs cmake, ctest, ninja and a C++ compiler.
SILENT_TEST_PASSES = Guard(
    "silent test passes",
    r"^(cmake/sanitizers\.cmake|CMakePresets\.json|scripts/ci/tests/test_silent_test_passes\.py|scripts/lib/testing\.py)$",
    (Step(None, script("scripts/ci/tests/test_silent_test_passes.py"),
          "silent test passes self-test failed"),),
    "silent test passes self-test passed",
)

# --- every unit of a sanitizer build is sanitized (#1154) ---
# A target created before cmake/sanitizers.cmake was included built without the sanitizer while both
# sanitizer jobs stayed green. ci.yml asks each configured sanitizer build; the self-test runs the
# checker on hand-written builds and pins the step. It borrows test_tidy_pr_step.py's workflow helpers.
SANITIZER_FLAGS = Guard(
    "sanitizer flags",
    r"^(\.github/workflows/ci\.yml|CMakePresets\.json|scripts/lib/testing\.py"
    r"|scripts/ci/(check_sanitizer_flags\.py|tests/test_(check_sanitizer_flags|tidy_pr_step)\.py))$",
    (Step(None, script("scripts/ci/tests/test_check_sanitizer_flags.py"), "sanitizer flags self-test failed"),),
    "sanitizer flags self-test passed",
)

# --- CPM broken-checkout configure check (#705) ---
# cmake/cpm-cache.cmake turns a CPM cache entry left empty by an interrupted clone into a
# configure-time error naming the directory to delete. Needs plain cmake only.
CPM_CACHE_CHECK = Guard(
    "CPM cache configure check",
    r"^(cmake/cpm-cache\.cmake|scripts/ci/tests/test_cpm_cache_check\.py)$",
    (Step(None, script("scripts/ci/tests/test_cpm_cache_check.py"),
          "CPM cache configure check self-test failed"),),
    "CPM cache configure check self-test passed",
)

# --- CPM cold-cache fetch (#709) ---
# A CPM/FetchContent pin without a final GIT_SHALLOW FALSE gets CPM's depth-1 clone,
# which cannot reach a non-branch-tip tag: a fresh worktree fails to configure while
# every warm cache stays green. Pure Python + git; broad trigger, runs in ms.
CPM_COLD_CACHE = Guard(
    "CPM cold-cache fetch",
    r"^(cmake/.*\.cmake|(.+/)?CMakeLists\.txt|scripts/ci/tests/test_cpm_cold_cache\.py)$",
    (Step(None, script("scripts/ci/tests/test_cpm_cold_cache.py"),
          "CPM cold-cache fetch policy self-test failed"),),
    "CPM cold-cache fetch policy self-test passed",
)

# --- coverage gate (#680, #689, #765, #776) ---
# scripts/coverage/coverage_gate.py reads the percentage the gate compares to 100.0 (a
# GNU-only grep flag in the old parser broke the gate on macOS BSD grep while CI stayed
# green) and checks the PostgreSQL login before a commit. The self-test scans commit.sh and
# coverage-run-batched.sh for bash-4-only constructs (#689), so staging any of them triggers it.
# It also holds pg-check's default connection string equal to tests/test_db_helpers.h and keeps
# the presets and both scripts from setting one (#1145), hence the header and CMakePresets.json.
COVERAGE_GATE = Guard(
    "coverage gate",
    r"^(commit\.sh|scripts/coverage/(coverage_gate|coverage-run-batched)\.(py|sh)"
    r"|scripts/coverage/tests/test_coverage_gate\.py|scripts/lib/testing\.py|\.github/workflows/ci\.yml"
    r"|CMakePresets\.json|tests/test_db_helpers\.h)$",
    (Step(None, script("scripts/coverage/tests/test_coverage_gate.py"),
          "coverage gate self-test failed"),),
    "coverage gate self-test passed",
)

# --- smart-skip table (#688) ---
# scripts/commit/smart_skip.py decides which steps run for a staged-file set; a wrong
# row skips a gate silently, and the commit still looks green.
SMART_SKIP = Guard(
    "smart-skip table",
    r"^(commit\.sh|scripts/ci/detect_changes\.py|scripts/commit/smart_skip\.py"
    r"|scripts/commit/tests/test_smart_skip\.py|scripts/ci/tests/test_detect_changes\.py)$",
    (
        Step(None, script("scripts/commit/tests/test_smart_skip.py"), "smart-skip table self-test failed"),
        Step(r"^scripts/ci/(detect_changes\.py|tests/test_detect_changes\.py)$",
             script("scripts/ci/tests/test_detect_changes.py"), "change-detection self-test failed"),
    ),
    "smart-skip table self-test passed",
)

# --- ORM backend-neutrality ---
# src/orm/** and the generic db facades must name no concrete backend; the SQLite
# default lives only in src/storm_defaults.cppm. A stray `import storm_db_sqlite;`
# compiles cleanly, so nothing else catches it.
ORM_BACKEND_IMPORTS = Guard(
    "ORM backend neutrality",
    r"^(src/.*\.(cppm|hpp|h)|scripts/ci/(tests/test_)?check_orm_backend_imports\.py|scripts/ci/tests/fake_repo\.py)$",
    (
        Step(r"^scripts/ci/((tests/test_)?check_orm_backend_imports|tests/fake_repo)\.py$",
             script("scripts/ci/tests/test_check_orm_backend_imports.py"),
             "ORM backend-neutrality checker self-test failed"),
        Step(None, script("scripts/ci/check_orm_backend_imports.py"),
             "backend-neutral ORM module names a concrete backend"),
    ),
    "ORM backend-neutrality guard passed",
)

# --- no std::format in modules or shared test headers ---
# One std::format/std::print call reachable from an importing or including TU makes
# it generate the whole formatting stack (~0.4 s per TU). It compiles and passes, so
# only this guard notices a new one in a widely included header.
NO_STD_FORMAT = Guard(
    "no std::format in modules and shared test headers",
    r"^(src/.*\.(cppm|hpp|h)|tests/.*\.(cppm|hpp|h)|shared/.*\.(hpp|h)|scripts/ci/(tests/test_)?check_no_std_format\.py|scripts/ci/tests/fake_repo\.py)$",
    (
        Step(r"^scripts/ci/((tests/test_)?check_no_std_format|tests/fake_repo)\.py$",
             script("scripts/ci/tests/test_check_no_std_format.py"),
             "std::format checker self-test failed"),
        Step(None, script("scripts/ci/check_no_std_format.py"),
             "std::format/std::print in a module or shared test header"),
    ),
    "std::format guard passed",
)

# --- this runner (#688) ---
PRE_COMMIT_GUARDS = Guard(
    "pre-commit guards",
    r"^(commit\.sh|scripts/commit/(tests/test_)?pre_commit_guards\.py)$",
    (Step(None, script("scripts/commit/tests/test_pre_commit_guards.py"),
          "pre-commit guards self-test failed"),),
    "pre-commit guards self-test passed",
)

# --- storm-ci digest pins (#530, #708) ---
# Every workflow running in the storm-ci image pins it by digest; drift silently
# runs two workflows on two clang-p2996 builds (#498). Was ci.yml's inline
# `digest-guard` job, so a pin edit was only caught after the push.
CI_DIGESTS = Guard(
    "storm-ci digest pins",
    r"^(\.github/workflows/[^/]+\.ya?ml|scripts/ci/(tests/test_)?check_ci_digests\.py)$",
    (
        Step(r"^scripts/ci/(tests/test_)?check_ci_digests\.py$",
             script("scripts/ci/tests/test_check_ci_digests.py"), "storm-ci digest checker self-test failed"),
        Step(None, script("scripts/ci/check_ci_digests.py"), "storm-ci digest pins disagree"),
    ),
    "storm-ci digest pins agree",
)

# --- script self-tests that ran nowhere before #708 ---
# Each pins a tool whose bugs are invisible in its output: a serialised coverage
# batch (#268), or a plausible-but-wrong compile-time number in COMPILE_TIME.md.
COVERAGE_PARALLEL = Guard(
    "coverage batch parallelism",
    r"^scripts/(coverage/(coverage-run-batched\.sh|coverage_gate\.py|tests/test_coverage_parallel\.py)|lib/testing\.py)$",
    (Step(None, script("scripts/coverage/tests/test_coverage_parallel.py"),
          "coverage batch parallelism self-test failed"),),
    "coverage batch parallelism self-test passed",
)

NINJALOG_STATS = Guard(
    "ninjalog stats",
    r"^scripts/(compile_time/(ninjalog_stats\.py|tests/test_ninjalog_stats\.py)|lib/testing\.py)$",
    (Step(None, script("scripts/compile_time/tests/test_ninjalog_stats.py"), "ninjalog stats self-test failed"),),
    "ninjalog stats self-test passed",
)

# --- storm/raw ratio gate (#752) ---
# benchmarks/scripts/ratio_gate.py is the pass/fail verdict of the bench ratio workflow; its
# self-test needs plain python3 only (the gbench JSON is synthesised).
RATIO_GATE = Guard(
    "bench ratio gate",
    r"^(benchmarks/(scripts/ratio_gate\.py|anchors_raw(_[a-z]+)?\.(cpp|hpp)|sizes\.cppm)|scripts/ci/tests/test_ratio_gate\.py|scripts/lib/testing\.py|\.github/workflows/bench-ratio\.yml)$",
    (Step(None, script("scripts/ci/tests/test_ratio_gate.py"), "bench ratio gate self-test failed"),),
    "bench ratio gate self-test passed",
)

TIME_TRACE = Guard(
    "time-trace capture",
    r"^scripts/(compile_time/(time_trace|compile_replay)\.py|compile_time/tests/test_time_trace\.py|lib/testing\.py)$",
    (Step(None, script("scripts/compile_time/tests/test_time_trace.py"), "time-trace capture self-test failed"),),
    "time-trace capture self-test passed",
)

# --- SonarCloud gate (#711) ---
# ci.yml's sonar-gate job; `CI gate` requires it, so a bug that reads a pending
# or stale Sonar run as green lets a red quality gate merge.
SONAR_GATE = Guard(
    "SonarCloud gate",
    r"^scripts/ci/(tests/test_)?sonar_gate\.py$",
    (Step(None, script("scripts/ci/tests/test_sonar_gate.py"), "SonarCloud gate self-test failed"),),
    "SonarCloud gate self-test passed",
)

# --- shared self-test helpers (#774) ---
# scripts/lib/testing.py is imported by most self-tests; the guards of those rerun when it
# changes, but only this one can see a git-environment scrub that stopped scrubbing.
SHARED_TEST_HELPERS = Guard(
    "shared test helpers",
    r"^scripts/lib/(testing\.py|tests/test_testing\.py)$",
    (Step(None, script("scripts/lib/tests/test_testing.py"), "shared test helpers self-test failed"),),
    "shared test helpers self-test passed",
)

# --- Atlas migration check (#773) ---
# scripts/ci/atlas_migration_check.py is the "Atlas integration test" step of ci.yml. The real
# atlas and a built storm_schema exist only there, so this runs its test against stubs of both;
# the test imports scripts/lib/testing.py.
ATLAS_MIGRATION_CHECK = Guard(
    "atlas migration check",
    r"^scripts/(ci/(atlas_migration_check\.py|tests/test_atlas_migration_check\.py)|lib/testing\.py)$",
    (Step(None, script("scripts/ci/tests/test_atlas_migration_check.py"), "atlas migration check self-test failed"),),
    "atlas migration check self-test passed",
)

# --- unified YAML corpus splitter (#818, #844) ---
# split_unified_cases.py is the one place that sees the YAML before the C++ parser, which cannot
# report a stray key (an over-long string it rejects at compile time since #845, but only the script
# names the case and key), so it rejects a pinned-SQL form the parser would ignore or mangle. The test also splits the real corpus (it asserts the per-dialect SQL cases are there),
# so a corpus edit reruns it, and so does the C++ parser header whose buffer size it cross-checks. Needs PyYAML, like the splitter itself.
SPLIT_UNIFIED_CASES = Guard(
    "unified-cases splitter",
    r"^(scripts/split_unified_cases\.py|scripts/ci/tests/test_split_unified_cases\.py|tests/test_cases/[^/]+\.yaml|tests/test_parser\.hpp)$",
    (Step(None, script("scripts/ci/tests/test_split_unified_cases.py"), "unified-cases splitter self-test failed"),),
    "unified-cases splitter self-test passed",
)

# --- test TU grouping (#1031) ---
# group_test_sources.py writes the group TUs tests/CMakeLists.txt compiles. Its hoisting rule decides
# which textual includes move above the first `import` (a wrong hoist is a compile error or a dropped
# half), so its self-test runs whenever the script, the test, its shared helpers or the CMake wiring changes.
GROUP_TEST_SOURCES = Guard(
    "test TU grouping",
    r"^(scripts/group_test_sources\.py|scripts/ci/tests/test_group_test_sources\.py|scripts/lib/testing\.py|tests/CMakeLists\.txt)$",
    (Step(None, script("scripts/ci/tests/test_group_test_sources.py"), "test TU grouping self-test failed"),),
    "test TU grouping self-test passed",
)

# --- duplicate YAML test inputs ---
# The corpus is split by topic, so the same query is easy to add twice under two names in two
# files. check_yaml_duplicates.py hashes each case's normalised input and fails on a shared hash
# (`allow_duplicate: <reason>` marks a deliberate repeat). It reads the corpus itself, so any
# corpus edit triggers it; its self-test runs only when the checker or its fake-repo helper change.
YAML_DUPLICATES = Guard(
    "duplicate YAML test inputs",
    r"^(tests/test_cases/[^/]+\.yaml|scripts/ci/(tests/test_)?check_yaml_duplicates\.py|scripts/ci/tests/fake_repo\.py)$",
    (
        Step(r"^scripts/ci/(tests/test_check_yaml_duplicates|check_yaml_duplicates|tests/fake_repo)\.py$",
             script("scripts/ci/tests/test_check_yaml_duplicates.py"),
             "duplicate-YAML-input checker self-test failed"),
        Step(None, script("scripts/ci/check_yaml_duplicates.py"), "duplicate test inputs in the YAML corpus"),
    ),
    "no duplicate YAML test inputs",
)

# --- benchmark YAML -> JSON converter (#868) ---
# yaml_to_json.py feeds the JSON the benchmark parser #embeds; a key it does not pass through used
# to vanish, so the benchmark ran without it. It now rejects unknown keys. The test also converts
# the real benchmark corpus, so a corpus edit reruns it. Needs PyYAML, like the converter.
BENCHMARK_YAML_TO_JSON = Guard(
    "benchmark YAML converter",
    r"^(benchmarks/scripts/yaml_to_json\.py|scripts/ci/tests/test_yaml_to_json\.py|benchmarks/tests/benchmark_tests\.yaml)$",
    (Step(None, script("scripts/ci/tests/test_yaml_to_json.py"), "benchmark YAML converter self-test failed"),),
    "benchmark YAML converter self-test passed",
)

GUARDS = (
    AGENT_FRONTMATTER, TIDY_SKIPLIST, SWEEP_WORKFLOW, TIDY_PR_STEP, CI_REQUIRES_PG, FUZZ_JOB, FUZZ_WORKFLOW, NIGHTLY_ALERT, SESSION_START_HOOK, SELF_HEAL, CMAKE_FORMAT_TARGET, PYYAML_CHECK,
    CPM_CACHE_CHECK, SONAR_STATUS_COMMANDS, CPM_VENDORED, CPM_COLD_CACHE, COVERAGE_GATE, SMART_SKIP, ORM_BACKEND_IMPORTS, NO_STD_FORMAT,
    PRE_COMMIT_GUARDS, GIT_HOOKS_CMAKE,
    CI_DIGESTS, COVERAGE_PARALLEL, NINJALOG_STATS, RATIO_GATE, TIME_TRACE, SONAR_GATE, SHARED_TEST_HELPERS,
    ATLAS_MIGRATION_CHECK, SPLIT_UNIFIED_CASES, GROUP_TEST_SOURCES, YAML_DUPLICATES, BENCHMARK_YAML_TO_JSON,
    SILENT_TEST_PASSES, SANITIZER_FLAGS,
)

# scripts/*/tests/ self-tests deliberately run by no guard, with where they DO run.
# Every other self-test must be a step above (the table test enforces it), since a
# self-test outside the table is one CI never runs.
NOT_GUARDED = {
    "test_libcxx_modules_symlink.py":
        "needs the storm-ci image's clang-p2996 layout and CMake 3.30+; "
        "ci.yml's clang-p2996-host-layout job runs it",
}

COMMIT_BLOCKED = "COMMIT BLOCKED"
GUARD_FAILED = "GUARD FAILED"


def any_match(pattern, paths):
    return any(re.search(pattern, path) for path in paths)


def triggered_guards(staged):
    return [guard for guard in GUARDS if any_match(guard.trigger, staged)]


def triggered_steps(guard, staged):
    return [step for step in guard.steps if step.trigger is None or any_match(step.trigger, staged)]


def run_step(step, log_stream):
    """True when the step's command exits 0. An unrunnable command is a failure."""
    try:
        if log_stream is None:
            return subprocess.call(list(step.command)) == 0
        log_stream.flush()
        return subprocess.call(list(step.command), stdout=log_stream, stderr=subprocess.STDOUT) == 0
    except OSError:
        return False


def block(out, verdict, message, log_label):
    out.write("\n%s%s %s — %s%s\n" % (RED, BOLD, verdict, message, RESET))
    if log_label:
        out.write("%s  → full output: %s%s\n" % (DIM, log_label, RESET))
    out.flush()


def run_guard(guard, steps, out, verdict, stream=None, log_label=""):
    """True when every step passed. A failed step ends the guard: its self-test
    runs before its checker, and a broken checker says nothing about the tree."""
    for step in steps:
        out.flush()
        if not run_step(step, stream):
            block(out, verdict, step.blocked, log_label if stream is not None else "")
            return False
    out.write("%s✓ %s%s\n" % (DIM, guard.ok, RESET))
    out.flush()
    return True


def run_guards(guards, staged, out, log_stream=None, log_label=""):
    """Run every triggered guard in order; stop at the first failure. 0 or 1.

    log_stream receives the output of guards flagged `log` (all their steps append
    to it); log_label is only the text shown to the user, never opened.
    """
    for guard in guards:
        if not any_match(guard.trigger, staged):
            continue
        stream = log_stream if guard.log else None
        if not run_guard(guard, triggered_steps(guard, staged), out, COMMIT_BLOCKED, stream, log_label):
            return 1
    return 0


def run_all_guards(guards, out):
    """--all: every guard and every step, whatever is staged. 0 or 1.

    Unlike run_guards it does not stop at the first failed guard, so one CI run
    reports every failure. Output goes to the terminal: there is no log fd in CI.
    """
    failed = [guard.name for guard in guards if not run_guard(guard, guard.steps, out, GUARD_FAILED)]
    if not failed:
        return 0
    out.write("\n%s%s%d guard(s) failed: %s%s\n" % (RED, BOLD, len(failed), ", ".join(failed), RESET))
    return 1


def open_log_fd():
    """A writable stream on LOG_FD, or None if commit.sh did not open it."""
    try:
        return os.fdopen(LOG_FD, "w", closefd=False)
    except (OSError, ValueError):
        return None


def main(argv):
    parser = argparse.ArgumentParser(description="Run commit.sh's staged-file guards.")
    parser.add_argument("--log-file", default="",
                        help="enable guard logging to fd %d; the name is shown in the BLOCK message, never opened" % LOG_FD)
    parser.add_argument("--all", action="store_true",
                        help="run every guard and step regardless of staged files; stdin is not read (CI)")
    args = parser.parse_args(argv[1:])
    if args.all:
        return run_all_guards(GUARDS, sys.stdout)
    staged = [line for line in sys.stdin.read().split("\n") if line]
    return run_guards(GUARDS, staged, sys.stdout, open_log_fd() if args.log_file else None, args.log_file)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
