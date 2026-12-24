---
description: Check SonarCloud status for a pull request (alias for sonarcloud-status)
allowed-tools: Bash
---

Check SonarCloud status for a pull request.

Usage:
- /sonarcloud-branch 48    - Check PR #48
- /sonarcloud-branch       - Interactive: prompt for PR number

Use the `sonar` CLI to check quality gate status and issues:

Ask for the quality gate first and list issues only if that call succeeds: `sonar list issues` prints
"No issues found" and exits 0 even for a project or PR that does not exist (#781). A failed gate call
(HTTP 404) means **nothing was checked** — report the error, never a pass. The verdict is
`projectStatus.status` from the gate, not the issue list: duplication fails it with no issues listed.

For a PR (new code only):

```bash
sonar api get "/api/qualitygates/project_status?projectKey=shevchenkcoigor_storm&pullRequest=$@" &&
  sonar list issues --project shevchenkcoigor_storm --pull-request "$@" --format table
```

For a branch (develop/master/main):

```bash
sonar api get "/api/qualitygates/project_status?projectKey=shevchenkcoigor_storm&branch=develop" &&
  sonar list issues --project shevchenkcoigor_storm --branch develop --format table
```

Note: Auth is stored in the OS keychain via `sonar auth login`.
