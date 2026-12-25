#!/usr/bin/env python3
"""Open or update the tracking issue for a red nightly `ci.yml` run (issue #720).

The nightly `schedule` run is develop's only net for an upstream CPM ref that vanished and for a
leg merged red while a protection rule was relaxed. GitHub mails only whoever last edited the cron
line, so ci.yml's `nightly-alert` job runs this when `CI gate` did not pass on a schedule run:

  - lists the run's jobs and names each one that neither succeeded nor was skipped (a failed or
    cancelled job, or one with no conclusion). If the listing fails, the alert still goes out and
    says so;
  - reads the open issues and looks for the ONE whose title is exactly TITLE. The list is read
    whole (up to LIST_LIMIT), not through search, which lags behind new issues;
  - comments on that issue when it exists. Otherwise it opens one, labels and assigns the milestone
    with a separate `gh issue edit`, so a renamed label cannot lose the alert.

Fails closed: a failing jobs listing still writes the alert and then exits 1. A failing issue
lookup writes nothing and exits 1, after LOOKUP_ATTEMPTS tries. A failing create is not retried.
A failing label edit exits 1 after the issue exists. Needs GH_TOKEN with `actions: read` and
`issues: write`. Stdlib only, no syntax newer than Python 3.9.

    GITHUB_REPOSITORY=owner/repo GITHUB_RUN_ID=123 CI_GATE_RESULT=failure GH_TOKEN=<token> \\
        scripts/ci/nightly_alert.py

Exit: 0 = alerted or nothing to alert on, 1 = a gh call, its output or the input failed.
"""
import json
import os
import re
import subprocess
import sys
import time

TITLE = "CI nightly schedule run failed"
# The `name:` values of ci.yml's `nightly-alert` and `ci-gate` jobs; the jobs listing carries them.
ALERT_JOB = "report a red nightly"
GATE_JOB = "CI gate"
# Summaries, not failures in their own right: the gate reports the jobs it gates, and the alert
# job is this run.
SUMMARY_JOBS = (GATE_JOB, ALERT_JOB)
PASSING = ("success", "skipped")
LABELS = ("bug", "priority: high")
MILESTONE = "2. Remaining bugs and safety net"
# Read the whole open-issue list in one call. A list that comes back this long may be cut short,
# and an exact-title lookup over a cut list cannot be trusted, so it fails closed.
LIST_LIMIT = 1000
LOOKUP_ATTEMPTS = 3
RETRY_DELAY_S = 5
# Matched with fullmatch: `$` would also accept a trailing newline.
REPO_RE = re.compile(r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+")
RUN_ID_RE = re.compile(r"[0-9]+")
ISSUE_URL_RE = re.compile(r"/issues/([0-9]+)\s*$")


class GhError(Exception):
    pass


def run_gh(args):
    """Run `gh` and return its stdout. Any failure raises GhError with gh's own message."""
    try:
        done = subprocess.run(["gh"] + args, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              universal_newlines=True, check=False)
    except OSError as error:
        raise GhError("cannot run gh: %s" % error)
    if done.returncode != 0:
        raise GhError("gh %s exited %d: %s" % (args[0], done.returncode, done.stderr.strip()))
    return done.stdout


def parse_jobs(text):
    """`gh api --jq '.jobs[]'` prints one job object per line. No jobs at all is an error:
    a red run always has jobs, so an empty listing means the lookup failed."""
    jobs = [json.loads(line) for line in text.splitlines() if line.strip()]
    if not jobs:
        raise ValueError("the run listed no jobs")
    if not all(isinstance(job, dict) for job in jobs):
        raise ValueError("the jobs listing has a line that is not a job object")
    return jobs


def parse_issues(text):
    issues = json.loads(text)
    if not isinstance(issues, list) or not all(
            isinstance(issue, dict) and isinstance(issue.get("number"), int)
            and isinstance(issue.get("title"), str) for issue in issues):
        raise ValueError("gh issue list did not return a list of issues")
    return issues


def parse_issue_number(created):
    """The number of the issue `gh issue create` printed the URL of."""
    match = ISSUE_URL_RE.search(created)
    if not match:
        raise ValueError("gh issue create printed no issue URL: %r" % created.strip())
    return int(match.group(1))


def failed_jobs(jobs):
    """(name, conclusion) for every job that is neither success nor skipped. A job with no
    conclusion is named too: it has no result to read as a pass."""
    return [(job.get("name", "?"), job.get("conclusion") or "no conclusion")
            for job in jobs
            if job.get("name") not in SUMMARY_JOBS and job.get("conclusion") not in PASSING]


def existing_issue(issues):
    """The one tracking issue: an EXACT title match. Several exact matches pick the oldest."""
    matches = [issue for issue in issues if issue["title"] == TITLE]
    return min(matches, key=lambda issue: issue["number"]) if matches else None


def failed_section(failed, gate_result, listing_error):
    """The 'Failed jobs' paragraph. Three cases: the listing failed, nothing failed (so the gate
    itself ended the run), or the named jobs."""
    if listing_error is not None:
        return "Failed jobs: could not be listed (%s), open the run" % listing_error
    if not failed:
        return ("Failed jobs: none of the gated jobs failed; `CI gate` itself ended as %s, "
                "see its log" % gate_result)
    return "Failed jobs:\n" + "\n".join("- `%s` (%s)" % (name, conclusion) for name, conclusion in failed)


def issue_body(url, section):
    return ("The scheduled CI run (`ci.yml`, 03:00 UTC) did not pass `CI gate`.\n\n"
            "Run: %s\n\n%s\n\n"
            "Each further red nightly adds a comment here instead of a new issue. "
            "Close this issue once the nightly is green again." % (url, section))


def comment_body(url, section):
    return "Failed again: %s\n\n%s" % (url, section)


def decide(issues, url, section):
    """(issue number, body). A None number means open a new issue; otherwise comment on it."""
    existing = existing_issue(issues)
    if existing is None:
        return None, issue_body(url, section)
    return existing["number"], comment_body(url, section)


def input_problem(env):
    if not REPO_RE.fullmatch(env.get("GITHUB_REPOSITORY", "")):
        return "GITHUB_REPOSITORY must be owner/repo"
    if not RUN_ID_RE.fullmatch(env.get("GITHUB_RUN_ID", "")):
        return "GITHUB_RUN_ID must be a number"
    return None


def list_jobs(gh, repo, run_id):
    return parse_jobs(gh(["api", "--paginate", "--jq", ".jobs[]",
                          "repos/%s/actions/runs/%s/jobs?per_page=100" % (repo, run_id)]))


def lookup_issues(gh, repo, sleep):
    """The open issues, read whole. A failed or garbled read is retried; a full page is not, since
    retrying cannot make the list shorter."""
    last = None
    for attempt in range(LOOKUP_ATTEMPTS):
        try:
            issues = parse_issues(gh(["issue", "list", "--repo", repo, "--state", "open",
                                      "--json", "number,title", "--limit", str(LIST_LIMIT)]))
        except (GhError, ValueError) as error:
            last = error
            if attempt + 1 < LOOKUP_ATTEMPTS:
                sleep(RETRY_DELAY_S)
            continue
        if len(issues) >= LIST_LIMIT:
            raise ValueError("%d open issues reached --limit %d, so the exact-title lookup cannot be "
                             "trusted" % (len(issues), LIST_LIMIT))
        return issues
    raise last


def main(env, gh=run_gh, out=sys.stdout, err=sys.stderr, sleep=time.sleep):
    gate_result = env.get("CI_GATE_RESULT", "")
    if gate_result == "success":
        out.write("CI gate passed: nothing to alert.\n")
        return 0
    problem = input_problem(env)
    if problem:
        err.write("::error::nightly-alert: %s\n" % problem)
        return 1
    repo = env["GITHUB_REPOSITORY"]
    run_id = env["GITHUB_RUN_ID"]
    url = "%s/%s/actions/runs/%s" % (env.get("GITHUB_SERVER_URL", "https://github.com"), repo, run_id)

    # A failed jobs listing does not suppress the alert: it is said in the body, and the job fails.
    listing_error = None
    jobs = []
    try:
        jobs = list_jobs(gh, repo, run_id)
    except (GhError, ValueError) as error:
        listing_error = str(error)
    section = failed_section(failed_jobs(jobs), gate_result or "missing", listing_error)

    try:
        issues = lookup_issues(gh, repo, sleep)
    except (GhError, ValueError) as error:
        err.write("::error::nightly-alert failed closed: the open issues could not be read (%s); "
                  "nothing written\n" % error)
        return 1
    number, body = decide(issues, url, section)

    try:
        if number is not None:
            gh(["issue", "comment", str(number), "--repo", repo, "--body", body])
            out.write("Commented on tracking issue #%d: %s\n" % (number, url))
        else:
            created = gh(["issue", "create", "--repo", repo, "--title", TITLE, "--body", body])
            out.write("Opened tracking issue: %s\n" % created.strip())
            new_number = parse_issue_number(created)
            gh(["issue", "edit", str(new_number), "--repo", repo, "--add-label", ",".join(LABELS),
                "--milestone", MILESTONE])
    except (GhError, ValueError) as error:
        err.write("::error::nightly-alert failed closed: %s\n" % error)
        return 1
    if listing_error is not None:
        err.write("::error::nightly-alert: the failed jobs could not be listed (%s); the alert names none\n"
                  % listing_error)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(dict(os.environ)))
