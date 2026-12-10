#!/usr/bin/env python3
"""Tests for benchmarks/scripts/returning_cost.py and its bench-sqlite-orm.yml wiring (#966).

The table is plain functions over fixture gbench JSON; the CLI runs as a subprocess for its
exit status (0 table printed, 2 unusable data), and the workflow's table step runs for real.

Stdlib unittest only, Python 3.9+.

    python3 scripts/ci/tests/test_returning_cost.py
"""
import contextlib
import json
import pathlib
import re
import subprocess
import sys
import unittest

REPO_ROOT = pathlib.Path(__file__).resolve().parents[3]
SCRIPT = REPO_ROOT / "benchmarks" / "scripts" / "returning_cost.py"
WORKFLOW = REPO_ROOT / ".github" / "workflows" / "bench-sqlite-orm.yml"
STEP_NAME = "- name: Print the RETURNING cost table"
sys.path.insert(0, str(SCRIPT.parent))
sys.path.insert(0, str(REPO_ROOT / "scripts" / "lib"))
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import ratio_gate  # noqa: E402
import returning_cost  # noqa: E402
import test_ratio_gate  # noqa: E402  (run_json, workflow_gate_script, anchor_sources_text)
import testing  # noqa: E402

RETURNING = returning_cost.RETURNING
ROWID = returning_cost.ROWID
run_json = test_ratio_gate.run_json


def both(returning, rowid, unit="ns"):
    return run_json({RETURNING: returning, ROWID: rowid}, unit=unit)


class ComputeTest(unittest.TestCase):
    def test_ratio_is_returning_over_rowid(self):
        rounds, median, unit = returning_cost.compute([both(120.0, 100.0)])

        self.assertEqual(len(rounds), 1)
        self.assertAlmostEqual(rounds[0].returning_time, 120.0)
        self.assertAlmostEqual(rounds[0].rowid_time, 100.0)
        self.assertAlmostEqual(rounds[0].ratio, 1.2)
        self.assertAlmostEqual(median, 1.2)
        self.assertEqual(unit, "ns")

    def test_median_is_of_per_round_ratios_not_a_ratio_of_medians(self):
        # Per-round ratios 3.0, 1.5, 1.0 -> 1.5; median times 100 / 100 would give 1.0.
        rounds, median, _ = returning_cost.compute(
            [both(300.0, 100.0), both(150.0, 100.0), both(100.0, 100.0)])

        self.assertEqual([r.ratio for r in rounds], [3.0, 1.5, 1.0])
        self.assertAlmostEqual(median, 1.5)

    def test_a_round_missing_either_benchmark_is_an_error(self):
        for times in ({RETURNING: 1.0}, {ROWID: 1.0}, {}):
            with self.subTest(times=times):
                with self.assertRaisesRegex(ratio_gate.GateError, "round 2: no median"):
                    returning_cost.compute([both(1.0, 1.0), run_json(times)])

    def test_a_zero_negative_or_non_finite_time_is_an_error(self):
        for bad in (0.0, -1.0, float("nan"), float("inf")):
            for pair in ((bad, 1.0), (1.0, bad)):
                with self.subTest(pair=pair):
                    with self.assertRaisesRegex(ratio_gate.GateError, "positive finite"):
                        returning_cost.compute([both(*pair)])

    def test_mixed_time_units_are_an_error(self):
        with self.assertRaisesRegex(ratio_gate.GateError, "time_unit"):
            returning_cost.compute([both(1.0, 1.0), both(1.0, 1.0, unit="us")])

    def test_no_rounds_is_an_error(self):
        with self.assertRaises(ratio_gate.GateError):
            returning_cost.compute([])


class FormatTest(unittest.TestCase):
    def test_one_line_per_round_then_the_median(self):
        rounds, median, unit = returning_cost.compute([both(120.0, 100.0), both(150.0, 100.0)])

        lines = returning_cost.format_table(rounds, median, unit).split("\n")

        self.assertEqual(len(lines), 2 + 2 + 1)
        self.assertIn("(ns)", lines[0])
        self.assertEqual(lines[2], "| 1 | 120 | 100 | 1.200x |")
        self.assertEqual(lines[-1], "| median | | | **1.350x** |")


class CliTest(unittest.TestCase):
    def setUp(self):
        stack = contextlib.ExitStack()
        self.addCleanup(stack.close)
        self.dir = stack.enter_context(testing.scratch_dir_in_repo("returning_cost_"))

    def invoke(self, *payloads):
        paths = []
        for index, payload in enumerate(payloads, start=1):
            path = self.dir / ("returning_%d.json" % index)
            path.write_text(payload if isinstance(payload, str) else json.dumps(payload))
            paths.append(path)
        return testing.run([sys.executable, SCRIPT, "--rounds", *paths, "--title", "cost"])

    def test_prints_the_section_and_exits_0(self):
        result = self.invoke(both(120.0, 100.0), both(130.0, 100.0))

        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue(result.stdout.startswith("## cost\n"))
        self.assertIn("**1.250x**", result.stdout)

    def test_exit_2_and_no_table_on_unusable_data(self):
        for payloads in ((run_json({RETURNING: 1.0}),), (both(0.0, 1.0),), ("{not json",),
                         ({"rows": []},)):
            with self.subTest(payloads=payloads):
                result = self.invoke(*payloads)

                self.assertEqual(result.returncode, 2)
                self.assertEqual(result.stdout, "")
                self.assertIn("ERROR", result.stderr)


class AnchorTest(unittest.TestCase):
    def test_the_rowid_anchor_is_registered_at_n_1_outside_the_storm_names(self):
        source = test_ratio_gate.anchor_sources_text()
        name = ROWID.split("/N:")[0]

        self.assertRegex(source, r'RegisterBenchmark\("%s",\s*&\w+\)->Arg\(1\)->ArgName\("N"\)'
                         % re.escape(name))
        self.assertFalse(name.startswith("Storm/"))
        self.assertNotIn(ROWID, test_ratio_gate.anchored_benchmark_ids())
        self.assertIn(RETURNING, test_ratio_gate.anchored_benchmark_ids())


class WorkflowTest(unittest.TestCase):
    def setUp(self):
        self.text = WORKFLOW.read_text()

    def test_only_the_insert_job_runs_it_and_its_filter_selects_exactly_the_pair(self):
        filters = re.findall(r"^\s+returning_filter: '([^']+)'$", self.text, re.MULTILINE)

        self.assertEqual(len(filters), 1)
        block = self.text[self.text.index("- category: insert") + 1:]
        self.assertLess(block.index("returning_filter:"), block.index("- category:"))
        candidates = set(test_ratio_gate.anchored_benchmark_ids()) | {ROWID}
        self.assertEqual({c for c in candidates if re.search(filters[0], c)}, {RETURNING, ROWID})

    def test_the_pair_runs_in_every_round_from_one_storm_anchors_process(self):
        run = test_ratio_gate.workflow_gate_script(
            WORKFLOW, "- name: Run raw, Storm and sqlite_orm, interleaved (${{ matrix.category }})")
        loop = run[run.index("for round in"):]

        self.assertIn('--benchmark_filter="$RETURNING_FILTER"', loop)
        self.assertIn('--benchmark_out="returning_${round}.json"', loop)
        self.assertLess(loop.index("RETURNING_FILTER"), loop.rindex("done"))
        self.assertIn("RETURNING_FILTER: ${{ matrix.returning_filter }}", self.text)

    def test_the_table_step_is_gated_on_the_filter_and_the_json_is_uploaded(self):
        step = self.text[self.text.index(STEP_NAME):]
        self.assertIn("if: matrix.returning_filter != ''", step.split("run: |")[0])
        self.assertIn("returning_*.json", self.text[self.text.index("- name: Upload JSON"):])


class TableStepTest(unittest.TestCase):
    """The workflow's call of the script, run for real on fixture JSON."""

    def setUp(self):
        stack = contextlib.ExitStack()
        self.addCleanup(stack.close)
        self.dir = stack.enter_context(testing.scratch_dir_in_repo("returning_step_"))
        (self.dir / "benchmarks").symlink_to(REPO_ROOT / "benchmarks")
        self.summary = self.dir / "summary.md"

    def run_step(self, payload):
        for index in (1, 2, 3):
            (self.dir / ("returning_%d.json" % index)).write_text(json.dumps(payload))
        environment = {"PATH": "/usr/bin:/bin:/usr/local/bin:" + str(pathlib.Path(sys.executable).parent),
                       "GITHUB_RUN_NUMBER": "7", "GITHUB_STEP_SUMMARY": str(self.summary)}
        return subprocess.run(["bash", "-e", "-c", test_ratio_gate.workflow_gate_script(WORKFLOW, STEP_NAME)],
                              cwd=str(self.dir), env=environment, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, universal_newlines=True)

    def test_step_writes_the_table_to_the_summary(self):
        result = self.run_step(both(120.0, 100.0))

        self.assertEqual(result.returncode, 0, result.stderr)
        summary = self.summary.read_text()
        self.assertIn("run 7", summary)
        self.assertIn("**1.200x**", summary)

    def test_step_fails_on_unusable_data_and_says_so_in_the_summary(self):
        result = self.run_step(run_json({RETURNING: 1.0}))

        self.assertEqual(result.returncode, 2)
        self.assertIn("RETURNING cost: no table (exit 2)", self.summary.read_text())


if __name__ == "__main__":
    unittest.main()
