#!/bin/bash
# Run coverage tests in batches, one process per gtest suite, each producing
# a .profraw file that llvm-profdata merges later.
#
# Concurrency: batches run in parallel by default (one per suite, each emits an
# independent ${BUILD_DIR}/batch_${name}.profraw). Set COVERAGE_JOBS=N to cap
# concurrency (default: nproc --ignore=2). COVERAGE_JOBS=1 forces strictly serial
# — useful on shared hardware or when debugging a flaky suite. See issue #268.
#
# Historical note: this script was originally a workaround for what looked like
# a clang coverage-instrumentation segfault / hang. Issue #269 traced the hang
# to a Storm bug — a use-after-free of a thread-local `Statement*` cache in
# `AggregateStatement::execute_simple` — which manifested as an infinite loop
# under coverage instrumentation. The fix landed; this batched layout is kept
# because per-suite isolation is still the right shape (and #176 / #268 still
# matter for cross-module template coverage).
#
# IMPORTANT: Suites must NOT be split into individual test runs.
# Per-test profraw files lose cross-module template coverage data because
# the profiling counters for template instantiations across module boundaries
# require enough test volume within a single process to be properly recorded.
# See: https://github.com/spiritEcosse/storm/issues/176
# See: https://github.com/spiritEcosse/storm/issues/269

set -e

BUILD_DIR="${1:-.}"
TEST_BIN="${BUILD_DIR}/tests/storm_tests"

# The coverage gate requires a REAL PostgreSQL. Three constexpr transaction
# methods on the PG Connection (postgresql_connection.cppm in_transaction /
# enter_transaction / leave_transaction) plus part of pool.cppm are instantiated
# only by a live connection — as are the PG error-path tests (the fake libpq API
# policy forwards to a real server, #787) — so without a server the 100% gate
# fails.
#
# The tests and pg-check connect to `dbname=storm_db` unless STORM_PG_CONNSTR names
# another server (#1145), as the CI coverage job does for its postgres service
# container. STORM_PG_CONNSTR=off runs without PostgreSQL, which fails the 100% gate
# by design since the PG-only lines go uncovered. An empty value is NOT off: libpq
# reads "" as "use the PG* environment defaults".

# Fail-loud diagnostic: without a reachable server the PG suites SKIP silently
# (a skip is not a batch failure), so the only symptom would be ~11 uncovered
# lines in files the contributor never touched. Say so up front instead. With
# STORM_REQUIRE_PG set (CI) they fail, and so does this script (see the end).
if ! pg_reason="$("$(dirname "${BASH_SOURCE[0]}")/coverage_gate.py" pg-check)"; then
    echo "  WARN: could not verify the PostgreSQL login" >&2
    echo "        $pg_reason" >&2
    echo "        PG tests may SKIP; the 100% line-coverage gate CANNOT be met" >&2
    echo "        without a live server (expect ~99.8-99.9%, functions ~48.7%)." >&2
fi

if [[ ! -x "$TEST_BIN" ]]; then
    echo "ERROR: Test binary not found: $TEST_BIN" >&2
    exit 1
fi

# Concurrency: default to (nproc - 2) leaving headroom for the OS / IDE.
# Users can override (COVERAGE_JOBS=1 for serial, =N for explicit cap).
DEFAULT_JOBS=$(nproc --ignore=2 2>/dev/null || echo 1)
JOBS="${COVERAGE_JOBS:-$DEFAULT_JOBS}"
[[ "$JOBS" -lt 1 ]] && JOBS=1

# Clean old batch profraw files
rm -f "${BUILD_DIR}"/batch_*.profraw

# Discover all test suites
TEST_LIST=$("$TEST_BIN" --gtest_list_tests 2>/dev/null)

# Collect (suite, safe_name) pairs into a temp file for xargs.
WORK_FILE=$(mktemp)
trap 'rm -f "$WORK_FILE"' EXIT

while IFS= read -r line; do
    if [[ "$line" =~ ^[A-Za-z] ]]; then
        suite="${line%% *}"          # strip "# TypeParam = ..." comment
        safe="${suite//\//_}"        # safe filename: replace / with _
        safe="${safe%.}"
        printf '%s\t%s\n' "$suite" "$safe" >> "$WORK_FILE"
    fi
done <<< "$TEST_LIST"

TOTAL=$(wc -l < "$WORK_FILE")
[[ "$TOTAL" -eq 0 ]] && { echo "  No suites discovered"; exit 0; }

# Run one batch (called per worker by xargs). Writes a `.failed` marker file
# next to the profraw so the parent can count failures after the parallel run.
export BUILD_DIR TEST_BIN
run_one() {
    local suite="$1" safe="$2"
    local profraw="${BUILD_DIR}/batch_${safe}.profraw"
    local log="${BUILD_DIR}/batch_${safe}.log"
    if LLVM_PROFILE_FILE="$profraw" "$TEST_BIN" --gtest_filter="${suite}*" > "$log" 2>&1; then
        rm -f "$log"
    else
        echo "  WARN: batch $safe crashed (coverage data may be partial)"
        touch "${BUILD_DIR}/batch_${safe}.failed"
    fi
    # Remove empty profraw files from crashed runs (llvm-profdata merge rejects them)
    if [[ -f "$profraw" && ! -s "$profraw" ]]; then
        rm -f "$profraw"
    fi
}
export -f run_one

# Clear any stale failure markers and logs from prior runs
rm -f "${BUILD_DIR}"/batch_*.failed "${BUILD_DIR}"/batch_*.log

# Drive xargs with NUL-separated arg pairs to be safe on weird suite names.
# Each work-file line is "suite\tsafe"; convert to NUL-pairs for xargs -0 -n2.
tr '\t\n' '\0\0' < "$WORK_FILE" | \
    xargs -0 -n2 -P "$JOBS" bash -c 'run_one "$1" "$2"' _ || true

FAILED=$(ls "${BUILD_DIR}"/batch_*.failed 2>/dev/null | wc -l)
rm -f "${BUILD_DIR}"/batch_*.failed

echo "  Coverage batches: $((TOTAL - FAILED))/$TOTAL succeeded (jobs=$JOBS)"
if [[ $FAILED -gt 0 ]]; then
    echo "  ($FAILED batches crashed — partial coverage collected)"
    # A lost PostgreSQL server must fail the run, not surface as a coverage drop (#1133).
    if [[ -n "${STORM_REQUIRE_PG:-}" ]]; then
        tail -n 30 "${BUILD_DIR}"/batch_*.log >&2
        rm -f "${BUILD_DIR}"/batch_*.log
        echo "ERROR: test batches failed and STORM_REQUIRE_PG is set" >&2
        exit 1
    fi
    rm -f "${BUILD_DIR}"/batch_*.log
fi
