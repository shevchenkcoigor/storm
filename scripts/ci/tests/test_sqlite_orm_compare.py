#!/usr/bin/env python3
"""Tests for benchmarks/scripts/sqlite_orm_compare.py and bench-sqlite-orm.yml (issue #966).

The table is plain functions over fixture gbench JSON; the CLI runs as a subprocess for what
only a process shows (exit status: 0 table printed, 2 unusable data), and the workflow's table
step runs for real, as test_ratio_gate.py does for bench-ratio.yml.

Stdlib unittest only, Python 3.9+.

    python3 scripts/ci/tests/test_sqlite_orm_compare.py
"""
import contextlib
import json
import math
import pathlib
import re
import subprocess
import sys
import unittest

REPO_ROOT = pathlib.Path(__file__).resolve().parents[3]
SCRIPT = REPO_ROOT / "benchmarks" / "scripts" / "sqlite_orm_compare.py"
WORKFLOW = REPO_ROOT / ".github" / "workflows" / "bench-sqlite-orm.yml"
ORM_SOURCES = ("sqlite_orm_bench.cpp", "sqlite_orm_bench_join.hpp", "sqlite_orm_bench_crud.hpp")
TABLE_STEP_NAME = "- name: Print the raw / Storm / sqlite_orm table"
sys.path.insert(0, str(SCRIPT.parent))
sys.path.insert(0, str(REPO_ROOT / "scripts" / "lib"))
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import ratio_gate  # noqa: E402
import sqlite_orm_compare  # noqa: E402
import test_ratio_gate  # noqa: E402  (anchored_benchmark_ids, run_json)
import testing  # noqa: E402

WHERE = "Storm/WHERE/where_bool_equality/N:10000"
SELECT = "Storm/SELECT/select/N:100"
run_json = test_ratio_gate.run_json


class CompareTest(unittest.TestCase):
    def test_each_side_is_a_percentage_of_raw_and_speedup_is_orm_over_storm(self):
        rows = sqlite_orm_compare.compare(
            [run_json({WHERE: 100.0})], [run_json({WHERE: 125.0})], [run_json({WHERE: 250.0})])

        self.assertEqual(len(rows), 1)
        self.assertAlmostEqual(rows[0].raw_time, 100.0)
        self.assertAlmostEqual(rows[0].storm_pct, 80.0)
        self.assertAlmostEqual(rows[0].orm_pct, 40.0)
        self.assertAlmostEqual(rows[0].speedup, 2.0)

    def test_ratios_are_medians_of_per_round_ratios(self):
        raw = [run_json({WHERE: 100.0}) for _ in range(3)]
        storm = [run_json({WHERE: 100.0}), run_json({WHERE: 125.0}), run_json({WHERE: 200.0})]
        orm = [run_json({WHERE: 200.0}), run_json({WHERE: 250.0}), run_json({WHERE: 1000.0})]

        (row,) = sqlite_orm_compare.compare(raw, storm, orm)

        self.assertAlmostEqual(row.storm_pct, 80.0)
        self.assertAlmostEqual(row.orm_pct, 40.0)
        self.assertAlmostEqual(row.speedup, 2.0)  # per-round 2, 2, 5
        self.assertGreater(row.speedup_cv, 0.0)

    def test_speedup_is_the_median_of_per_round_speedups_not_a_ratio_of_medians(self):
        raw = [run_json({WHERE: 100.0}) for _ in range(3)]
        storm = [run_json({WHERE: 100.0}), run_json({WHERE: 100.0}), run_json({WHERE: 400.0})]
        orm = [run_json({WHERE: 300.0}), run_json({WHERE: 150.0}), run_json({WHERE: 400.0})]

        (row,) = sqlite_orm_compare.compare(raw, storm, orm)

        # Per-round speedups 3.0, 1.5, 1.0 -> median 1.5; the ratio of the medians
        # (orm 300 / Storm 100) would be 3.0.
        self.assertAlmostEqual(row.speedup, 1.5)

    def test_single_round_has_no_spread(self):
        (row,) = sqlite_orm_compare.compare(
            [run_json({WHERE: 100.0})], [run_json({WHERE: 100.0})], [run_json({WHERE: 100.0})])

        self.assertTrue(math.isnan(row.storm_cv))
        self.assertTrue(math.isnan(row.orm_cv))
        self.assertTrue(math.isnan(row.speedup_cv))

    def test_worst_gbench_cv_covers_all_three_sides(self):
        (row,) = sqlite_orm_compare.compare(
            [run_json({WHERE: 100.0}, cv=0.01)], [run_json({WHERE: 100.0}, cv=0.02)],
            [run_json({WHERE: 100.0}, cv=0.07)])

        self.assertAlmostEqual(row.max_gbench_cv, 0.07)

    def test_a_benchmark_missing_from_sqlite_orm_is_an_error(self):
        both = {WHERE: 100.0, SELECT: 100.0}
        with self.assertRaises(ratio_gate.GateError):
            sqlite_orm_compare.compare([run_json(both)], [run_json(both)], [run_json({WHERE: 100.0})])

    def test_a_benchmark_only_sqlite_orm_has_is_an_error(self):
        with self.assertRaises(ratio_gate.GateError):
            sqlite_orm_compare.compare([run_json({WHERE: 1.0})], [run_json({WHERE: 1.0})],
                                       [run_json({WHERE: 1.0, SELECT: 1.0})])

    def test_fewer_sqlite_orm_rounds_is_an_error(self):
        raw = [run_json({WHERE: 100.0}) for _ in range(2)]
        with self.assertRaises(ratio_gate.GateError):
            sqlite_orm_compare.compare(raw, raw, raw[:1])

    def test_a_zero_or_non_finite_median_on_any_side_is_an_error(self):
        good = run_json({WHERE: 100.0})
        for bad_time in (0.0, -1.0, float("nan"), float("inf")):
            bad = run_json({WHERE: bad_time})
            for sides in ((bad, good, good), (good, bad, good), (good, good, bad)):
                with self.subTest(time=bad_time, side=sides.index(bad)):
                    with self.assertRaisesRegex(ratio_gate.GateError, "positive finite"):
                        sqlite_orm_compare.compare(*([side] for side in sides))

    def test_a_time_unit_only_sqlite_orm_uses_is_an_error(self):
        with self.assertRaises(ratio_gate.GateError):
            sqlite_orm_compare.compare([run_json({WHERE: 1.0})], [run_json({WHERE: 1.0})],
                                       [run_json({WHERE: 1.0}, unit="us")])


class FormatTest(unittest.TestCase):
    def test_one_line_per_row_and_a_dash_for_a_missing_spread(self):
        rows = sqlite_orm_compare.compare(
            [run_json({WHERE: 100.0, SELECT: 10.0})], [run_json({WHERE: 125.0, SELECT: 10.0})],
            [run_json({WHERE: 250.0, SELECT: 20.0})])

        lines = sqlite_orm_compare.format_table(rows, rounds=1).split("\n")

        self.assertEqual(len(lines), 2 + 2)
        self.assertIn("raw_ns (median-of-1)", lines[0])
        self.assertIn("Storm speedup vs sqlite_orm", lines[0])
        where = next(line for line in lines if WHERE in line)
        self.assertIn("| 80.0% | 40.0% | 2.00x | - / - / - |", where)


class CliTest(unittest.TestCase):
    def setUp(self):
        stack = contextlib.ExitStack()
        self.addCleanup(stack.close)
        self.dir = stack.enter_context(testing.scratch_dir_in_repo("sqlite_orm_compare_"))

    def write(self, name, payload):
        path = self.dir / name
        path.write_text(payload if isinstance(payload, str) else json.dumps(payload))
        return path

    def invoke(self, raw, storm, orm):
        return testing.run([sys.executable, SCRIPT,
                            "--raw", self.write("raw.json", raw),
                            "--storm", self.write("storm.json", storm),
                            "--sqlite-orm", self.write("orm.json", orm),
                            "--title", "cmp"])

    def test_prints_the_section_and_exits_0(self):
        result = self.invoke(run_json({WHERE: 100.0}), run_json({WHERE: 125.0}),
                             run_json({WHERE: 250.0}))

        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue(result.stdout.startswith("## cmp\n"))
        self.assertIn(WHERE, result.stdout)

    def test_exit_2_and_no_table_on_a_partial_match(self):
        result = self.invoke(run_json({WHERE: 1.0}), run_json({WHERE: 1.0}), run_json({SELECT: 1.0}))

        self.assertEqual(result.returncode, 2)
        self.assertEqual(result.stdout, "")
        self.assertIn("ERROR", result.stderr)

    def test_exit_2_on_unreadable_json(self):
        result = self.invoke(run_json({WHERE: 1.0}), run_json({WHERE: 1.0}), "{not json")

        self.assertEqual(result.returncode, 2)
        self.assertEqual(result.stdout, "")

    def test_exit_2_when_json_has_the_wrong_shape(self):
        result = self.invoke(run_json({WHERE: 1.0}), run_json({WHERE: 1.0}), {"rows": []})

        self.assertEqual(result.returncode, 2)

    def test_exit_2_when_a_time_is_zero_on_any_side(self):
        good, zero = run_json({WHERE: 1.0}), run_json({WHERE: 0.0})
        for name, sides in (("raw", (zero, good, good)), ("Storm", (good, zero, good)),
                            ("sqlite_orm", (good, good, zero))):
            with self.subTest(side=name):
                result = self.invoke(*sides)

                self.assertEqual(result.returncode, 2)
                self.assertEqual(result.stdout, "")
                self.assertIn("%s round 1" % name, result.stderr)


def orm_benchmark_ids():
    """Every `Storm/<CAT>/<name>/N:<n>` storm_sqlite_orm_bench registers, from its sources."""
    source = "\n".join((REPO_ROOT / "benchmarks" / name).read_text() for name in ORM_SOURCES)
    ids = []
    sizes = test_ratio_gate.anchor_size_array(source, "kBatchStandard")
    for name in re.findall(r'register_batch_standard\("(Storm/[^"]+)"', source):
        ids += ["%s/N:%d" % (name, n) for n in sizes]
    return ids + test_ratio_gate.where_and_ranged_ids(source)


class WorkflowTest(unittest.TestCase):
    def setUp(self):
        self.text = WORKFLOW.read_text()

    def test_builds_exactly_the_three_binaries_it_runs(self):
        builds = re.findall(r"^(?!\s*#).*?(cmake --build [^\n]*)", self.text, re.MULTILINE)
        self.assertEqual(builds, ["cmake --build --preset ninja-release --target storm_bench "
                                  "storm_anchors storm_sqlite_orm_bench"])

    def test_runs_on_dispatch_and_on_pushes_to_the_966_branch_only(self):
        triggers = self.text[self.text.index("\non:\n"):self.text.index("\nconcurrency:")]
        code = "\n".join(line for line in triggers.split("\n") if not line.strip().startswith("#"))

        self.assertIn("  workflow_dispatch:", code)
        self.assertIn("  push:\n    branches: [feature/966-bench-sqlite-orm]", code)
        for absent in ("pull_request", "schedule", "merge_group"):
            self.assertNotIn(absent, code)

    def test_is_not_wired_into_the_ci_gate(self):
        ci = (REPO_ROOT / ".github" / "workflows" / "ci.yml").read_text()
        self.assertNotIn("bench-sqlite-orm", ci)
        self.assertNotIn("storm_sqlite_orm_bench", ci)

    def test_sparse_checkout_fetches_the_scripts_and_what_they_import(self):
        block = self.text[self.text.index("sparse-checkout: |"):]
        paths = [line.strip() for line in block.split("\n")[1:4]]

        self.assertEqual(paths, ["benchmarks/scripts/sqlite_orm_compare.py",
                                 "benchmarks/scripts/returning_cost.py",
                                 "benchmarks/scripts/ratio_gate.py"])
        for path in paths:
            self.assertTrue((REPO_ROOT / path).is_file(), path)

    def test_filters_select_exactly_the_sqlite_orm_benchmarks(self):
        filters = re.findall(r"^\s+filter: '([^']+)'$", self.text, re.MULTILINE)
        registered = set(orm_benchmark_ids())
        # WHERE 4, SELECT 4, SELECT_JOIN 4, insert 9, update 9, delete 9.
        self.assertEqual(len(registered), 39)
        unmatched = [b for b in registered if not any(re.search(f, b) for f in filters)]
        self.assertEqual(unmatched, [])
        sizes = {int(n) for f in filters for n in re.findall(r"\d+", f)}
        names = {b.split("/N:")[0] for b in registered}
        candidates = {"%s/N:%d" % (n, s) for n in names for s in sizes}
        for pattern in filters:
            selected = {c for c in candidates if re.search(pattern, c)}
            self.assertTrue(selected, pattern)
            self.assertLessEqual(selected, registered, pattern)

    def test_every_sqlite_orm_benchmark_has_a_raw_anchor(self):
        # The raw side of every ratio: a name without an anchor would fail the table step.
        missing = set(orm_benchmark_ids()) - set(test_ratio_gate.anchored_benchmark_ids())
        self.assertEqual(missing, set())


class BatchSizesTest(unittest.TestCase):
    def test_every_copy_of_batch_standard_is_equal(self):
        # The raw anchor and the sqlite_orm binary each copy BATCH_STANDARD (they import no
        # Storm module); a drifted copy would pair nothing at the dropped or added sizes.
        def sizes(relative, array_name):
            source = (REPO_ROOT / "benchmarks" / relative).read_text()
            return test_ratio_gate.anchor_size_array(source, array_name)

        storm = sizes("sizes.cppm", "BATCH_STANDARD")

        self.assertGreaterEqual(len(storm), 2)
        self.assertEqual(sizes("anchors_raw_insert.hpp", "kBatchStandard"), storm)
        self.assertEqual(sizes("sqlite_orm_bench_crud.hpp", "kBatchStandard"), storm)


class TableStepTest(unittest.TestCase):
    """The workflow's call of the script, run for real on fixture JSON."""

    def setUp(self):
        stack = contextlib.ExitStack()
        self.addCleanup(stack.close)
        self.dir = stack.enter_context(testing.scratch_dir_in_repo("sqlite_orm_step_"))
        (self.dir / "benchmarks").symlink_to(REPO_ROOT / "benchmarks")
        self.summary = self.dir / "summary.md"

    def run_step(self, raw, storm, orm):
        for index in (1, 2, 3):
            for side, times in (("raw", raw), ("storm", storm), ("orm", orm)):
                (self.dir / ("%s_%d.json" % (side, index))).write_text(json.dumps(run_json(times)))
        environment = {"PATH": "/usr/bin:/bin:/usr/local/bin:" + str(pathlib.Path(sys.executable).parent),
                       "GITHUB_RUN_NUMBER": "7", "MATRIX_CATEGORY": "where",
                       "GITHUB_STEP_SUMMARY": str(self.summary)}
        return subprocess.run(["bash", "-e", "-c", test_ratio_gate.workflow_gate_script(WORKFLOW, TABLE_STEP_NAME)], cwd=str(self.dir),
                              env=environment, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              universal_newlines=True)

    def test_step_writes_the_table_to_the_summary(self):
        result = self.run_step({WHERE: 100.0}, {WHERE: 125.0}, {WHERE: 250.0})

        self.assertEqual(result.returncode, 0, result.stderr)
        summary = self.summary.read_text()
        self.assertIn("run 7 / where", summary)
        self.assertIn(WHERE, summary)
        self.assertIn("2.00x", summary)

    def test_step_fails_on_unusable_data_and_says_so_in_the_summary(self):
        result = self.run_step({WHERE: 100.0}, {WHERE: 100.0}, {SELECT: 100.0})

        self.assertEqual(result.returncode, 2)
        self.assertIn("no table (exit 2)", self.summary.read_text())


if __name__ == "__main__":
    unittest.main()
