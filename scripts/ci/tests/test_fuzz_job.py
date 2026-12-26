#!/usr/bin/env python3
"""Tests for the `fuzz` job in .github/workflows/ci.yml (issue #531).

The job builds the ninja-fuzz preset and smoke-runs every libFuzzer harness for a fixed number of inputs.
Nothing else builds fuzz/, so the harnesses rotted silently until #531 (they still called the
selector API #518 had removed). A quiet edit - a harness added to fuzz/CMakeLists.txt but not to
the smoke loop, a loop that swallows a crash, the job left out of `ci-gate`'s `needs:`, a fuzz-only
PR that skips it - would turn the check off with CI still green, so the job's shape is pinned here
and its smoke-run script is run for real against fake harness binaries.

Stdlib unittest only, no syntax newer than Python 3.9.

    python3 scripts/ci/tests/test_fuzz_job.py
"""
import os
import pathlib
import re
import subprocess
import tempfile
import unittest

import test_tidy_pr_step as workflow  # job_block / run_script / step_names / the `changes` stub runner

REPO_ROOT = workflow.REPO_ROOT
FUZZ_CMAKELISTS = REPO_ROOT / "fuzz" / "CMakeLists.txt"

JOB = "fuzz"
SMOKE_STEP = "Smoke-run every harness"
UPLOAD_STEP = "Upload fuzz logs and crash inputs"


def declared_harnesses():
    names = re.findall(r"^add_fuzz_harness\((\w+)\)", FUZZ_CMAKELISTS.read_text(), re.MULTILINE)
    if not names:
        raise AssertionError("no add_fuzz_harness(...) calls found in %s" % FUZZ_CMAKELISTS)
    return names


def smoked_harnesses():
    match = re.search(r"for harness in ([\w ]+); do", workflow.run_script(JOB, SMOKE_STEP))
    if not match:
        raise AssertionError("the smoke step no longer loops over an explicit harness list")
    return match.group(1).split()


def step_condition(name):
    return re.search(r"^        if: (.*)$", workflow.step_body(JOB, name), re.MULTILINE).group(1)


class JobShapeTest(unittest.TestCase):
    def test_the_condition_is_the_heavy_jobs_one_and_stays_fail_closed(self):
        # Same gate as `test` / `coverage`: skipped on push (#700) and when the diff needs no heavy
        # job, but '' (a broken `changes` job) != 'false' still runs it.
        condition = re.search(r"\n    if: (.*)\n", workflow.job_block(JOB)).group(1)
        self.assertEqual(condition, "${{ !cancelled() && github.event_name != 'push' "
                                    "&& needs.changes.outputs.run_heavy != 'false' }}")
        self.assertIn("\n    needs: changes\n", workflow.job_block(JOB))

    def test_ci_gate_waits_for_it(self):
        needs = re.search(r"\n    needs:\n((?:      - .*\n)+)", workflow.job_block("ci-gate")).group(1)
        self.assertIn("      - %s\n" % JOB, needs)

    def test_it_builds_the_fuzz_preset(self):
        self.assertEqual(workflow.run_script(JOB, "Configure").strip(), "cmake --preset ninja-fuzz")
        self.assertEqual(workflow.run_script(JOB, "Build").strip(), "cmake --build --preset ninja-fuzz")

    def test_it_has_a_timeout(self):
        # A harness stuck on one input is bounded only by the job timeout and libFuzzer's -timeout.
        self.assertRegex(workflow.job_block(JOB), r"\n    timeout-minutes: \d+\n")

    def test_every_declared_harness_is_smoke_run(self):
        # #120 adds harnesses: one added to fuzz/CMakeLists.txt but not to the loop is built, never run.
        self.assertEqual(sorted(smoked_harnesses()), sorted(declared_harnesses()))

    def test_crash_inputs_are_uploaded_when_the_smoke_run_fails(self):
        self.assertIn("failure()", step_condition(UPLOAD_STEP))
        body = workflow.step_body(JOB, UPLOAD_STEP)
        # Explicit paths: fuzz_connection_string can create files with unuploadable names outside
        # its cwd, which would fail the upload exactly when the crash input is needed.
        self.assertIn("build/fuzz/smoke/*/log.txt", body)
        self.assertIn("build/fuzz/smoke/*/crashes/", body)
        self.assertNotIn("build/fuzz/smoke/\n", body)
        self.assertIn("actions/upload-artifact@", body)


class ChangesRunHeavyTest(unittest.TestCase):
    """A fuzz-only change must run the heavy jobs, the fuzz job among them."""

    run_detect = workflow.ChangesScriptTest.run_detect

    def test_a_non_cpp_fuzz_file_alone_runs_the_heavy_jobs(self):
        # Neither C++ nor cmake: only HAS_FUZZ_CHANGES can catch it.
        proc, out = self.run_detect(["fuzz/where.dict"])
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual(out["run_heavy"], "true")

    def test_fuzz_harnesses_and_their_cmake_run_the_heavy_jobs(self):
        for path in ("fuzz/fuzz_where_int.cpp", "fuzz/fuzz_models.h", "fuzz/CMakeLists.txt", "cmake/fuzz.cmake"):
            with self.subTest(path):
                _proc, out = self.run_detect([path])
                self.assertEqual(out["run_heavy"], "true")

    def test_a_docs_only_change_still_skips_them(self):
        _proc, out = self.run_detect(["docs/internals/testing/FUZZING.md"])
        self.assertEqual(out["run_heavy"], "false")


class SmokeScriptTest(unittest.TestCase):
    """Runs the real smoke-run script against fake harness binaries."""

    def run_smoke(self, crashing=(), missing=()):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = pathlib.Path(tmp.name).resolve()  # the script sees $PWD resolved (/private/var on macOS)
        bin_dir = root / "build" / "fuzz" / "fuzz"
        bin_dir.mkdir(parents=True)
        for harness in declared_harnesses():
            if harness in missing:
                continue
            fake = bin_dir / harness
            # Records its arguments and working directory; a crashing one writes a crash input
            # under -artifact_prefix, as libFuzzer does, and exits non-zero.
            fake.write_text(
                "#!/bin/sh\n"
                'printf "%%s\\n" "$@" > "%(root)s/%(name)s.args"\n'
                'pwd > "%(root)s/%(name)s.cwd"\n'
                'echo "fuzzing %(name)s"\n'
                "%(crash)s"
                "exit 0\n" % {
                    "root": root, "name": harness,
                    "crash": ('prefix=$(printf "%s\\n" "$@" | sed -n "s/^-artifact_prefix=//p")\n'
                              'echo boom > "${prefix}crash-1"\necho "ERROR: AddressSanitizer"\nexit 1\n'
                              if harness in crashing else ""),
                })
            fake.chmod(0o755)
        env = dict(os.environ, FUZZ_RUNS="7")
        proc = subprocess.run(["bash", "-e", "-c", workflow.run_script(JOB, SMOKE_STEP)], cwd=str(root), env=env,
                              capture_output=True, text=True)
        return proc, root

    def test_all_clean_harnesses_pass(self):
        proc, root = self.run_smoke()
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        for harness in declared_harnesses():
            with self.subTest(harness):
                args = (root / ("%s.args" % harness)).read_text().splitlines()
                # A fixed run count and seed: the same inputs every run, so a red run reproduces
                # and an unrelated PR cannot go red on a bug found by chance.
                self.assertIn("-runs=7", args)
                self.assertIn("-seed=1", args)
                # The default length ramp leaves most inputs under 12 bytes in a run this short.
                self.assertIn("-len_control=0", args)
                self.assertFalse([a for a in args if a.startswith("-max_total_time")], args)
                # Without -timeout a hung input runs libFuzzer's 1200 s default and the job is
                # cancelled (no artifact upload) instead of failing with the input kept.
                self.assertIn("-timeout=25", args)
                prefix = root / "build" / "fuzz" / "smoke" / harness / "crashes"
                self.assertIn("-artifact_prefix=%s/" % prefix, args)
                self.assertTrue(prefix.is_dir())
                # Own working directory: fuzz_connection_string creates a SQLite file per input.
                cwd = pathlib.Path((root / ("%s.cwd" % harness)).read_text().strip()).resolve()
                self.assertNotEqual(cwd, root)
                self.assertFalse(str(cwd).startswith(str(prefix)), cwd)
                self.assertIn("fuzzing %s" % harness, proc.stdout)

    def test_a_crash_fails_the_step_and_keeps_its_input_and_log(self):
        victim = declared_harnesses()[0]
        proc, root = self.run_smoke(crashing=(victim,))
        self.assertNotEqual(proc.returncode, 0, proc.stdout)
        smoke = root / "build" / "fuzz" / "smoke" / victim
        self.assertEqual((smoke / "crashes" / "crash-1").read_text().strip(), "boom")
        self.assertIn("AddressSanitizer", (smoke / "log.txt").read_text())
        self.assertIn("::error::%s exited" % victim, proc.stdout)
        self.assertIn("fuzz smoke run failed: %s" % victim, proc.stdout)

    def test_a_crash_does_not_stop_the_other_harnesses(self):
        harnesses = declared_harnesses()
        _proc, root = self.run_smoke(crashing=(harnesses[0],))
        for harness in harnesses[1:]:
            self.assertTrue((root / ("%s.args" % harness)).is_file(), harness)

    def test_a_missing_harness_binary_fails_the_step(self):
        harnesses = declared_harnesses()
        proc, root = self.run_smoke(missing=(harnesses[-1],))
        self.assertNotEqual(proc.returncode, 0, proc.stdout)
        self.assertIn("::error::%s exited" % harnesses[-1], proc.stdout)
        for harness in harnesses[:-1]:
            self.assertTrue((root / ("%s.args" % harness)).is_file(), harness)


if __name__ == "__main__":
    unittest.main()
