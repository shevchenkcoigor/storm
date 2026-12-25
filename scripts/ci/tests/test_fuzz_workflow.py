#!/usr/bin/env python3
"""Tests for .github/workflows/fuzz.yml, the weekly long fuzzing run (issue #941).

Nothing on a PR runs this workflow, so a quiet edit - a harness list copied instead of read from
fuzz/CMakeLists.txt, a corpus that is no longer restored, a crash that does not fail the leg, an
alert that is never reached - would turn it off unnoticed. Its shape is pinned here and its
scripts are run for real against a fake gh and fake harness binaries.

Stdlib unittest only, no syntax newer than Python 3.9. Needs bash and jq.

    python3 scripts/ci/tests/test_fuzz_workflow.py
"""
import json
import os
import pathlib
import shutil
import subprocess
import tempfile
import unittest

import test_fuzz_job
import test_tidy_pr_step as workflow

FUZZ_YML = workflow.REPO_ROOT / ".github" / "workflows" / "fuzz.yml"
HARNESS = "fuzz_update"


def script(job, step):
    return workflow.run_script(job, step, FUZZ_YML)


def setUpModule():
    # Fail, never skip: a skipped gate reads as a passed one.
    if not shutil.which("jq"):
        raise AssertionError("jq is not installed: install it to run this self-test")


class ShapeTest(unittest.TestCase):
    def test_nothing_lets_a_leg_pass_or_skip_silently(self):
        self.assertNotIn("continue-on-error", FUZZ_YML.read_text())
        self.assertNotIn("\n    if:", workflow.job_block("fuzz", FUZZ_YML))

    def test_a_scheduled_run_fuzzes_each_harness_for_ten_minutes(self):
        self.assertIn("FUZZ_SECONDS: ${{ inputs.seconds || '600' }}", workflow.job_block("fuzz", FUZZ_YML))

    def test_it_runs_weekly_and_on_dispatch_and_never_on_a_pr(self):
        head = FUZZ_YML.read_text().split("\njobs:\n")[0]
        self.assertRegex(head, r'\n  schedule:\n    - cron: "\d+ \d+ \* \* \d"\n')
        self.assertIn("\n  workflow_dispatch:", head)
        for trigger in ("pull_request", "merge_group", "push"):
            self.assertNotIn("\n  %s:" % trigger, head)

    def test_the_matrix_is_the_build_jobs_list(self):
        fuzz = workflow.job_block("fuzz", FUZZ_YML)
        self.assertIn("harness: ${{ fromJSON(needs.build.outputs.harnesses) }}", fuzz)
        self.assertIn("fail-fast: false", fuzz)
        self.assertIn("harnesses: ${{ steps.list.outputs.harnesses }}", workflow.job_block("build", FUZZ_YML))

    def test_no_harness_name_is_written_into_the_workflow(self):
        for harness in test_fuzz_job.declared_harnesses():
            self.assertNotIn(harness, FUZZ_YML.read_text())

    def test_the_corpus_is_saved_even_after_a_finding_but_not_after_a_failed_restore(self):
        body = workflow.step_body("fuzz", "Save the corpus", FUZZ_YML)
        self.assertIn("!cancelled() && steps.restore.outcome == 'success'", body)
        self.assertIn("name: fuzz-corpus-${{ matrix.harness }}", body)
        self.assertIn("path: corpus/\n", body)
        self.assertIn("overwrite: true", body)

    def test_reproducers_are_uploaded_on_failure(self):
        body = workflow.step_body("fuzz", "Upload the reproducer and log", FUZZ_YML)
        self.assertIn("failure()", body)
        self.assertIn("out/crashes/", body)

    def test_a_failure_of_either_job_opens_an_issue(self):
        alert = workflow.job_block("notify-failure", FUZZ_YML)
        self.assertIn("needs: [build, fuzz]", alert)
        self.assertIn("if: ${{ always() && (needs.build.result != 'success' || needs.fuzz.result != 'success') }}", alert)
        self.assertIn("issues: write", alert)


class ScriptTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = pathlib.Path(tmp.name).resolve()
        (self.root / "bin").mkdir()

    def fake(self, path, text):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text("#!/usr/bin/env bash\n" + text)
        path.chmod(0o755)

    def run_step(self, job, step, cwd=None, **env):
        output = self.root / "github_output"
        output.touch()
        env = dict(os.environ, PATH="%s:%s" % (self.root / "bin", os.environ["PATH"]), GITHUB_OUTPUT=str(output),
                   HARNESS=HARNESS, **env)
        proc = subprocess.run(["bash", "-e", "-c", script(job, step)], cwd=str(cwd or self.root), env=env,
                              capture_output=True, text=True)
        return proc, output.read_text()

    def test_the_list_step_reads_every_declared_harness(self):
        proc, out = self.run_step("build", "List the harnesses", cwd=workflow.REPO_ROOT)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual(json.loads(out.split("=", 1)[1]), test_fuzz_job.declared_harnesses())

    def test_an_empty_harness_list_fails(self):
        (self.root / "fuzz").mkdir()
        (self.root / "fuzz" / "CMakeLists.txt").write_text("project(x)\n")
        proc, _out = self.run_step("build", "List the harnesses")
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("no add_fuzz_harness(...) calls found", proc.stdout)

    def restore(self, artifacts, api_fails=False):
        (self.root / "artifacts.json").write_text(json.dumps({"artifacts": artifacts}))
        # `gh api ... --jq F` filters the canned listing; `gh run download ... --dir D` fills D.
        self.fake(self.root / "bin" / "gh",
                  'printf "%%s\\n" "$*" >> "%s"\n' % (self.root / "gh_calls")
                  + 'if [ "$1" = api ]; then\n'
                  + ("  exit 1\n" if api_fails else
                     '  while [ "$1" != --jq ]; do shift; done\n  jq -r "$2" "%s"\n' % (self.root / "artifacts.json"))
                  + 'else\n  while [ "$1" != --dir ]; do shift; done\n  mkdir -p "$2" && touch "$2/seed"\nfi\n')
        return self.run_step("fuzz", "Restore the corpus", GITHUB_REPOSITORY="o/r", BRANCH="develop")

    @staticmethod
    def artifact(run_id, created, branch="develop", expired=False, head_repo=1):
        return {"created_at": created, "expired": expired,
                "workflow_run": {"id": run_id, "head_branch": branch, "repository_id": 1, "head_repository_id": head_repo}}

    def test_the_newest_live_corpus_of_this_branch_is_restored(self):
        proc, _out = self.restore([self.artifact(1, "2026-01-01"), self.artifact(2, "2026-01-08"),
                                   self.artifact(3, "2026-01-15", branch="other"),
                                   self.artifact(4, "2026-01-22", expired=True),
                                   self.artifact(5, "2026-01-29", head_repo=2)])
        self.assertEqual(proc.returncode, 0, proc.stderr)
        listing, download = (self.root / "gh_calls").read_text().split("\n", 1)[0], (self.root / "gh_calls").read_text()
        self.assertIn("repos/o/r/actions/artifacts?name=fuzz-corpus-%s&" % HARNESS, listing)
        self.assertIn("run download 2 --repo o/r --name fuzz-corpus-%s --dir corpus\n" % HARNESS, download)
        self.assertIn("restored 1 corpus files from run 2", proc.stdout)

    def test_the_first_run_starts_empty(self):
        proc, _out = self.restore([])
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertTrue((self.root / "corpus").is_dir())
        self.assertIn("no earlier corpus", proc.stdout)

    def test_a_failed_listing_fails_the_step(self):
        proc, _out = self.restore([], api_fails=True)
        self.assertNotEqual(proc.returncode, 0)
        self.assertNotIn("no earlier corpus", proc.stdout)
        self.assertFalse((self.root / "corpus").exists())

    def fuzz(self, body, seconds="7"):
        # macOS has no coreutils `timeout`; the fake only drops the limit.
        self.fake(self.root / "bin" / "timeout", 'shift\nexec "$@"\n')
        self.fake(self.root / "build" / "fuzz" / "fuzz" / HARNESS,
                  'echo "$*" >> "%s"\n' % (self.root / "args") + body)
        (self.root / "corpus").mkdir(exist_ok=True)
        (self.root / "corpus" / "old").write_text("x")
        return self.run_step("fuzz", "Fuzz", FUZZ_SECONDS=seconds)[0]

    MERGE = 'for a; do case "$a" in -merge=1) m=1;; -*) ;; *) [ -n "$d" ] || d="$a";; esac; done\n' \
            'if [ -n "$m" ]; then touch "$d/merged"; exit 0; fi\n'

    def test_a_clean_run_is_time_bounded_and_leaves_the_merged_corpus(self):
        proc = self.fuzz(self.MERGE)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        fuzz, merge = [line.split() for line in (self.root / "args").read_text().splitlines()]
        self.assertEqual(fuzz[0], str(self.root / "corpus"))
        self.assertIn("-max_total_time=7", fuzz)
        self.assertEqual(merge[:3], ["-merge=1", str(self.root / "out" / "merged"), str(self.root / "corpus")])
        for call in (fuzz, merge):
            self.assertIn("-timeout=25", call)
            self.assertIn("-artifact_prefix=%s/out/crashes/" % self.root, call)
        self.assertEqual([p.name for p in (self.root / "corpus").iterdir()], ["merged"])

    def test_a_finding_fails_the_step_and_keeps_the_corpus(self):
        proc = self.fuzz(self.MERGE + 'echo "ERROR: mismatch"\nexit 77\n')
        self.assertEqual(proc.returncode, 77, proc.stdout + proc.stderr)
        self.assertIn("ERROR: mismatch", (self.root / "out" / "log.txt").read_text())
        self.assertEqual([p.name for p in (self.root / "corpus").iterdir()], ["merged"])

    def test_an_unbounded_or_oversized_time_is_refused(self):
        for seconds in ("0", "-1", "abc", "3601"):
            with self.subTest(seconds):
                proc = self.fuzz(self.MERGE, seconds)
                self.assertEqual(proc.returncode, 2, proc.stdout)
                self.assertFalse((self.root / "args").exists())

    def test_a_crash_seen_only_by_the_merge_fails_the_step(self):
        proc = self.fuzz('for a; do case "$a" in -artifact_prefix=*) p="${a#*=}";; esac; done\n'
                         'case "$*" in *-merge=1*) touch "${p}crash-1";; esac\n')
        self.assertEqual(proc.returncode, 1, proc.stdout + proc.stderr)

    def test_a_failed_merge_keeps_the_unmerged_corpus(self):
        proc = self.fuzz('case "$*" in *-merge=1*) exit 1;; esac\n')
        self.assertNotEqual(proc.returncode, 0)
        self.assertEqual([p.name for p in (self.root / "corpus").iterdir()], ["old"])

    def alert(self, listing, list_fails=False):
        self.fake(self.root / "bin" / "gh",
                  'echo "$1 $2 $3" >> "%s"\n' % (self.root / "gh_calls")
                  + 'case "$2" in\n'
                  + ('list) exit 1;;\n' if list_fails else 'list) echo "%s";;\n' % listing)
                  + 'create) echo https://github.com/o/r/issues/5;;\nesac\n')
        proc, _out = self.run_step("notify-failure", "Open or update the tracking issue",
                                   GITHUB_REPOSITORY="o/r", RUN_URL="RUN",
                                   GITHUB_EVENT_NAME="schedule", GITHUB_REF_NAME="develop")
        return proc, [line.split()[1:] for line in (self.root / "gh_calls").read_text().splitlines()]

    def test_the_first_failure_opens_and_labels_an_issue(self):
        proc, calls = self.alert("")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual([call[0] for call in calls], ["list", "create", "edit"])
        self.assertEqual(calls[2][1], "https://github.com/o/r/issues/5")

    def test_a_further_failure_comments_on_it(self):
        proc, calls = self.alert("4")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertEqual([call[0] for call in calls], ["list", "comment"])

    def test_a_failed_issue_lookup_writes_nothing(self):
        proc, calls = self.alert("", list_fails=True)
        self.assertNotEqual(proc.returncode, 0)
        self.assertEqual([call[0] for call in calls], ["list"])


if __name__ == "__main__":
    unittest.main()
