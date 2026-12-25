#!/usr/bin/env python3
"""Tests for scripts/ci/nightly_alert.py and ci.yml's `nightly-alert` job (issue #720).

A red nightly used to alert nobody beyond GitHub's email to whoever last edited the cron line.
The alert job must fire only for a schedule run whose `CI gate` did not pass (cancelled counts),
name the failed jobs, keep ONE tracking issue (a comment on it, never a second issue), label what
it opens, and fail loudly when `gh` misbehaves rather than duplicate or stay silent. The fakes are
hand-written: `FakeGh` answers `gh` calls from a table (no network), and the real `run_gh` is run
against a stand-in `gh` executable on PATH in a temporary directory. The job's wiring in ci.yml
(its `if:`, its `needs:`, its permissions, the names the helper matches, the `ci-gate` assertion
that must not treat it as a job to gate) is pinned too.

Stdlib unittest only, no syntax newer than Python 3.9.

    python3 scripts/ci/tests/test_nightly_alert.py
"""
import io
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

REPO_ROOT = pathlib.Path(__file__).resolve().parents[3]
HELPER = REPO_ROOT / "scripts" / "ci" / "nightly_alert.py"

sys.path.insert(0, str(HELPER.parent))
import nightly_alert as na  # noqa: E402

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import test_tidy_pr_step as workflow  # noqa: E402  (job_block / step_body / run_script)

REPO = "org/storm"
RUN_ID = "4242"
RUN_URL = "https://github.com/org/storm/actions/runs/4242"
ENV = {
    "GITHUB_REPOSITORY": REPO,
    "GITHUB_RUN_ID": RUN_ID,
    "GITHUB_SERVER_URL": "https://github.com",
    "CI_GATE_RESULT": "failure",
}


class FakeGh:
    """Answers `gh` calls from a table keyed by leading arguments. A value that is an exception is
    raised, anything else is returned as stdout. A list is a sequence: each call takes its next
    item, and the last item repeats. A call no key matches fails the test outright."""

    def __init__(self, answers):
        self.answers = answers
        self.calls = []

    def __call__(self, args):
        self.calls.append(list(args))
        for key, answer in self.answers.items():
            if list(args[:len(key)]) == list(key):
                if isinstance(answer, list):
                    answer = answer.pop(0) if len(answer) > 1 else answer[0]
                if isinstance(answer, Exception):
                    raise answer
                return answer
        raise AssertionError("unexpected gh call: %r" % (args,))

    def writes(self):
        return [c for c in self.calls if c[:2] in (["issue", "create"], ["issue", "comment"])]

    def calls_to(self, *prefix):
        return [c for c in self.calls if c[:len(prefix)] == list(prefix)]


def alert(env=None, answers=None):
    gh = FakeGh(answers or {})
    out, err = io.StringIO(), io.StringIO()
    code = na.main(dict(ENV if env is None else env), gh=gh, out=out, err=err, sleep=lambda seconds: None)
    return code, gh, out.getvalue(), err.getvalue()


def job_line(name, conclusion):
    return json.dumps({"name": name, "conclusion": conclusion, "html_url": RUN_URL + "/job/1"})


RED_JOBS = "\n".join([
    job_line("changes", "success"),
    job_line("test (ninja-debug)", "failure"),
    job_line("cold CPM configure (#702)", "cancelled"),
    job_line("script-guards", "skipped"),
    job_line("CI gate", "failure"),
    job_line(na.ALERT_JOB, None),
])
GREEN_JOBS = "\n".join([job_line("changes", "success"), job_line("test (ninja-debug)", "success")])
EXACT_ISSUE = json.dumps([{"number": 7, "title": na.TITLE}])
FUZZY_ISSUE = json.dumps([{"number": 7, "title": na.TITLE + " (old)"}])
NO_ISSUE = "[]"
CREATED = "https://github.com/org/storm/issues/8\n"
FULL_LIST = json.dumps([{"number": i, "title": "issue %d" % i} for i in range(1, na.LIST_LIMIT + 1)])


class FailedJobsTest(unittest.TestCase):
    def test_failed_and_cancelled_jobs_are_named(self):
        self.assertEqual(na.failed_jobs(na.parse_jobs(RED_JOBS)),
                         [("test (ninja-debug)", "failure"), ("cold CPM configure (#702)", "cancelled")])

    def test_success_and_skipped_jobs_are_not_named(self):
        names = [name for name, _ in na.failed_jobs(na.parse_jobs(RED_JOBS))]
        self.assertNotIn("changes", names)
        self.assertNotIn("script-guards", names)

    def test_a_job_with_no_conclusion_counts_as_failed(self):
        self.assertIn(("odd job", "no conclusion"), na.failed_jobs(na.parse_jobs(job_line("odd job", None))))

    def test_the_gate_and_the_alert_job_are_summaries_not_failures(self):
        names = [name for name, _ in na.failed_jobs(na.parse_jobs(RED_JOBS))]
        self.assertNotIn("CI gate", names)
        self.assertNotIn(na.ALERT_JOB, names)


class ParseTest(unittest.TestCase):
    def test_jobs_are_read_one_object_per_line(self):
        jobs = na.parse_jobs(RED_JOBS)
        self.assertEqual(len(jobs), 6)
        self.assertEqual(jobs[1]["name"], "test (ninja-debug)")

    def test_no_jobs_at_all_is_an_error(self):
        with self.assertRaises(ValueError):
            na.parse_jobs("\n")

    def test_a_line_that_is_not_an_object_is_an_error(self):
        with self.assertRaises(ValueError):
            na.parse_jobs("[1, 2]")

    def test_issue_list_must_be_a_list_of_issues(self):
        with self.assertRaises(ValueError):
            na.parse_issues('{"number": 1, "title": "x"}')
        with self.assertRaises(ValueError):
            na.parse_issues("<html>rate limited</html>")

    def test_the_new_issue_number_comes_from_its_url(self):
        self.assertEqual(na.parse_issue_number(CREATED), 8)

    def test_a_create_that_printed_no_issue_url_is_an_error(self):
        with self.assertRaises(ValueError):
            na.parse_issue_number("created something\n")


class TrackingIssueTest(unittest.TestCase):
    def test_the_exact_title_is_the_tracking_issue(self):
        self.assertEqual(na.existing_issue([{"number": 7, "title": na.TITLE}])["number"], 7)

    def test_a_fuzzy_title_is_not_the_tracking_issue(self):
        fuzzy = [{"number": 7, "title": na.TITLE + " (old)"}, {"number": 9, "title": "nightly"}]
        self.assertIsNone(na.existing_issue(fuzzy))

    def test_several_exact_matches_pick_the_oldest(self):
        issues = [{"number": 9, "title": na.TITLE}, {"number": 3, "title": na.TITLE}]
        self.assertEqual(na.existing_issue(issues)["number"], 3)


class DecideTest(unittest.TestCase):
    def test_no_tracking_issue_means_create_with_the_run_and_its_failed_jobs(self):
        section = na.failed_section(na.failed_jobs(na.parse_jobs(RED_JOBS)), "failure", None)
        number, body = na.decide([], RUN_URL, section)
        self.assertIsNone(number)
        self.assertIn(RUN_URL, body)
        self.assertIn("`test (ninja-debug)` (failure)", body)
        self.assertIn("`cold CPM configure (#702)` (cancelled)", body)

    def test_an_existing_tracking_issue_gets_a_comment_not_a_new_issue(self):
        number, body = na.decide([{"number": 7, "title": na.TITLE}], RUN_URL, "Failed jobs:\n- `x` (failure)")
        self.assertEqual(number, 7)
        self.assertIn("Failed again: " + RUN_URL, body)

    def test_no_failed_job_says_the_gate_itself_ended_so(self):
        section = na.failed_section([], "cancelled", None)
        self.assertIn("none of the gated jobs failed", section)
        self.assertIn("`CI gate` itself ended as cancelled, see its log", section)

    def test_an_unlistable_run_says_so_and_points_at_the_run(self):
        section = na.failed_section([], "failure", "HTTP 500")
        self.assertIn("Failed jobs: could not be listed (HTTP 500), open the run", section)


class PinnedNamesTest(unittest.TestCase):
    def test_the_helper_matches_the_job_names_ci_yml_declares(self):
        self.assertIn("\n    name: %s\n" % na.ALERT_JOB, "\n" + workflow.job_block("nightly-alert"))
        self.assertIn("\n    name: %s\n" % na.GATE_JOB, "\n" + workflow.job_block("ci-gate"))


class MainTest(unittest.TestCase):
    def test_a_passed_gate_does_nothing(self):
        code, gh, _, _ = alert(dict(ENV, CI_GATE_RESULT="success"))
        self.assertEqual(code, 0)
        self.assertEqual(gh.calls, [])

    def test_the_jobs_and_issue_lookups_use_the_run_and_list_all_open_issues(self):
        _, gh, _, _ = alert(answers={("api",): RED_JOBS, ("issue", "list"): NO_ISSUE,
                                     ("issue", "create"): CREATED, ("issue", "edit"): CREATED})
        jobs_call = gh.calls_to("api")[0]
        self.assertIn("--paginate", jobs_call)
        self.assertIn("repos/%s/actions/runs/%s/jobs?per_page=100" % (REPO, RUN_ID), jobs_call)
        list_call = gh.calls_to("issue", "list")[0]
        self.assertEqual(list_call[list_call.index("--state") + 1], "open")
        self.assertEqual(list_call[list_call.index("--limit") + 1], str(na.LIST_LIMIT))
        self.assertNotIn("--search", list_call)

    def test_a_red_schedule_run_with_no_tracking_issue_creates_one(self):
        code, gh, _, _ = alert(answers={("api",): RED_JOBS, ("issue", "list"): NO_ISSUE,
                                        ("issue", "create"): CREATED, ("issue", "edit"): CREATED})
        self.assertEqual(code, 0)
        self.assertEqual([c[:2] for c in gh.writes()], [["issue", "create"]])
        create = gh.writes()[0]
        self.assertEqual(create[create.index("--title") + 1], na.TITLE)
        self.assertIn(RUN_URL, create[create.index("--body") + 1])
        self.assertIn("test (ninja-debug)", create[create.index("--body") + 1])

    def test_a_created_issue_gets_the_type_priority_and_milestone_in_one_edit(self):
        code, gh, _, _ = alert(answers={("api",): RED_JOBS, ("issue", "list"): NO_ISSUE,
                                        ("issue", "create"): CREATED, ("issue", "edit"): CREATED})
        self.assertEqual(code, 0)
        self.assertEqual(gh.calls_to("issue", "edit"), [[
            "issue", "edit", "8", "--repo", REPO, "--add-label", "bug,priority: high",
            "--milestone", "2. Remaining bugs and safety net"]])

    def test_a_failed_label_edit_fails_the_job_after_the_issue_is_opened(self):
        code, gh, _, err = alert(answers={("api",): RED_JOBS, ("issue", "list"): NO_ISSUE,
                                          ("issue", "create"): CREATED,
                                          ("issue", "edit"): na.GhError("label not found")})
        self.assertEqual(code, 1)
        self.assertEqual(len(gh.calls_to("issue", "create")), 1)
        self.assertIn("::error::", err)
        self.assertIn("label not found", err)

    def test_a_red_schedule_run_comments_on_the_existing_tracking_issue(self):
        code, gh, _, _ = alert(answers={("api",): RED_JOBS, ("issue", "list"): EXACT_ISSUE,
                                        ("issue", "comment"): CREATED})
        self.assertEqual(code, 0)
        self.assertEqual(gh.writes()[0][:4], ["issue", "comment", "7", "--repo"])
        self.assertEqual(gh.calls_to("issue", "create"), [])
        self.assertEqual(gh.calls_to("issue", "edit"), [])

    def test_a_fuzzy_title_hit_is_not_the_tracking_issue(self):
        code, gh, _, _ = alert(answers={("api",): RED_JOBS, ("issue", "list"): FUZZY_ISSUE,
                                        ("issue", "create"): CREATED, ("issue", "edit"): CREATED})
        self.assertEqual(code, 0)
        self.assertEqual([c[:2] for c in gh.writes()], [["issue", "create"]])

    def test_a_cancelled_schedule_run_alerts_too(self):
        code, gh, _, _ = alert(dict(ENV, CI_GATE_RESULT="cancelled"),
                               answers={("api",): RED_JOBS, ("issue", "list"): NO_ISSUE,
                                        ("issue", "create"): CREATED, ("issue", "edit"): CREATED})
        self.assertEqual(code, 0)
        self.assertEqual([c[:2] for c in gh.writes()], [["issue", "create"]])

    def test_a_missing_gate_result_alerts_rather_than_passing_silently(self):
        env = dict(ENV)
        del env["CI_GATE_RESULT"]
        code, gh, _, _ = alert(env, answers={("api",): RED_JOBS, ("issue", "list"): NO_ISSUE,
                                             ("issue", "create"): CREATED, ("issue", "edit"): CREATED})
        self.assertEqual(code, 0)
        self.assertEqual(len(gh.writes()), 1)

    def test_a_failed_jobs_lookup_still_opens_the_alert_and_fails_the_job(self):
        code, gh, _, err = alert(answers={("api",): na.GhError("HTTP 500"), ("issue", "list"): NO_ISSUE,
                                          ("issue", "create"): CREATED, ("issue", "edit"): CREATED})
        self.assertEqual(code, 1)
        body = gh.calls_to("issue", "create")[0]
        self.assertIn("Failed jobs: could not be listed (HTTP 500), open the run", body[body.index("--body") + 1])
        self.assertIn("::error::", err)

    def test_an_empty_jobs_listing_is_treated_as_an_unlistable_run(self):
        code, gh, _, _ = alert(answers={("api",): "\n", ("issue", "list"): EXACT_ISSUE,
                                        ("issue", "comment"): CREATED})
        self.assertEqual(code, 1)
        self.assertIn("could not be listed", gh.writes()[0][gh.writes()[0].index("--body") + 1])

    def test_a_run_whose_jobs_all_passed_says_the_gate_itself_failed(self):
        code, gh, _, _ = alert(answers={("api",): GREEN_JOBS, ("issue", "list"): NO_ISSUE,
                                        ("issue", "create"): CREATED, ("issue", "edit"): CREATED})
        self.assertEqual(code, 0)
        self.assertIn("none of the gated jobs failed; `CI gate` itself ended as failure, see its log",
                      gh.writes()[0][gh.writes()[0].index("--body") + 1])

    def test_a_transient_issue_lookup_failure_is_retried_then_succeeds(self):
        code, gh, _, _ = alert(answers={("api",): RED_JOBS,
                                        ("issue", "list"): [na.GhError("HTTP 502"), NO_ISSUE],
                                        ("issue", "create"): CREATED, ("issue", "edit"): CREATED})
        self.assertEqual(code, 0)
        self.assertEqual(len(gh.calls_to("issue", "list")), 2)
        self.assertEqual(len(gh.calls_to("issue", "create")), 1)

    def test_a_persistent_issue_lookup_failure_writes_nothing(self):
        code, gh, _, err = alert(answers={("api",): RED_JOBS,
                                          ("issue", "list"): na.GhError("network down")})
        self.assertEqual(code, 1)
        self.assertEqual(len(gh.calls_to("issue", "list")), na.LOOKUP_ATTEMPTS)
        self.assertEqual(gh.writes(), [])
        self.assertIn("nothing written", err)

    def test_garbled_issue_lookup_output_fails_closed(self):
        code, gh, _, _ = alert(answers={("api",): RED_JOBS, ("issue", "list"): "<html>oops</html>"})
        self.assertEqual(code, 1)
        self.assertEqual(gh.writes(), [])

    def test_a_full_page_of_open_issues_fails_closed_without_writing(self):
        code, gh, _, err = alert(answers={("api",): RED_JOBS, ("issue", "list"): FULL_LIST})
        self.assertEqual(code, 1)
        self.assertEqual(gh.writes(), [])
        self.assertIn("--limit", err)

    def test_a_failed_create_is_not_retried_and_fails_the_job(self):
        code, gh, _, err = alert(answers={("api",): RED_JOBS, ("issue", "list"): NO_ISSUE,
                                          ("issue", "create"): na.GhError("forbidden")})
        self.assertEqual(code, 1)
        self.assertEqual(len(gh.calls_to("issue", "create")), 1)
        self.assertIn("forbidden", err)

    def test_a_malformed_repository_is_refused_before_any_gh_call(self):
        code, gh, _, _ = alert(dict(ENV, GITHUB_REPOSITORY="org/storm;rm"))
        self.assertEqual(code, 1)
        self.assertEqual(gh.calls, [])


class RunGhTest(unittest.TestCase):
    """The real `run_gh`, run against a stand-in `gh` executable on PATH in a temporary directory."""

    def with_gh(self, script):
        directory = tempfile.mkdtemp()
        self.addCleanup(lambda: shutil.rmtree(directory, ignore_errors=True))
        gh = pathlib.Path(directory) / "gh"
        gh.write_text("#!/bin/sh\n" + script)
        gh.chmod(0o755)
        return directory

    def test_success_returns_stdout(self):
        directory = self.with_gh('printf "%s" "$1 $2"\n')
        with mock.patch.dict(os.environ, {"PATH": directory}):
            self.assertEqual(na.run_gh(["api", "x"]), "api x")

    def test_a_non_zero_exit_raises_with_gh_stderr(self):
        directory = self.with_gh('echo "HTTP 403: forbidden" >&2\nexit 3\n')
        with mock.patch.dict(os.environ, {"PATH": directory}):
            with self.assertRaises(na.GhError) as caught:
                na.run_gh(["issue", "list"])
        self.assertIn("HTTP 403: forbidden", str(caught.exception))
        self.assertIn("exited 3", str(caught.exception))

    def test_a_missing_gh_binary_raises_gh_error(self):
        empty = tempfile.mkdtemp()
        self.addCleanup(lambda: shutil.rmtree(empty, ignore_errors=True))
        with mock.patch.dict(os.environ, {"PATH": empty}):
            with self.assertRaises(na.GhError):
                na.run_gh(["api"])


JOB = "nightly-alert"
GATE = "ci-gate"


def needs_of(job):
    match = re.search(r"\n    needs:\n((?:      - .*\n)+)", workflow.job_block(job))
    return match.group(1) if match else ""


class WorkflowWiringTest(unittest.TestCase):
    def test_it_fires_only_for_a_red_schedule_run_and_a_cancelled_one_too(self):
        condition = re.search(r"\n    if: (.*)\n", workflow.job_block(JOB)).group(1)
        self.assertEqual(condition, "${{ always() && github.event_name == 'schedule' && "
                                    "needs.ci-gate.result != 'success' }}")

    def test_it_waits_for_the_gate_and_nothing_else(self):
        self.assertEqual(needs_of(JOB), "      - %s\n" % GATE)

    def test_ci_gate_does_not_wait_for_the_alert_job(self):
        self.assertNotIn("      - %s\n" % JOB, needs_of(GATE))

    def test_it_has_only_the_permissions_it_needs(self):
        self.assertIn("\n    permissions:\n      contents: read\n      actions: read\n      issues: write\n",
                      workflow.job_block(JOB))

    def test_it_has_a_timeout(self):
        self.assertRegex(workflow.job_block(JOB), r"\n    timeout-minutes: \d+\n")

    def test_it_runs_the_helper_with_the_gate_result(self):
        self.assertEqual(workflow.run_script(JOB, "Name the failed jobs and open or update the tracking issue").strip(),
                         "python3 scripts/ci/nightly_alert.py")
        self.assertRegex(workflow.job_block(JOB), r"\n +CI_GATE_RESULT: \$\{\{ needs\.ci-gate\.result \}\}\n")

    def test_ci_gate_assertion_does_not_count_the_alert_job_as_a_gated_job(self):
        script = workflow.run_script(GATE, "Assert this job gates every job in the workflow")
        probe = script.split("gated=$(", 1)[0] + 'printf "%s\\n" "$declared"\n'
        result = subprocess.run(["bash", "-c", probe], cwd=str(REPO_ROOT), stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE, universal_newlines=True, check=True)
        declared = result.stdout.split()
        self.assertIn("changes", declared)
        self.assertNotIn(JOB, declared)
        self.assertNotIn(GATE, declared)


if __name__ == "__main__":
    unittest.main()
