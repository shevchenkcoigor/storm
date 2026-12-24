#!/usr/bin/env python3
"""Self-test for the /sonarcloud-status and /sonarcloud-branch commands (issue #781).

`sonar list issues` prints "No issues found" and exits 0 for a project or PR that does not exist;
only the quality-gate call fails (HTTP 404). Each bash block of the command files is run here
against a fake `sonar` with that behaviour: the real CLI and SonarCloud are not touched.
"""
import os
import pathlib
import re
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2] / "lib"))
import testing  # noqa: E402

COMMANDS = [testing.REPO_ROOT / ".claude" / "commands" / name
            for name in ("sonarcloud-status.md", "sonarcloud-branch.md")]

PROJECT = "shevchenkcoigor_storm"
GATE_CALL = "api get /api/qualitygates/project_status?projectKey=%s&%s"
LIST_CALL = "list issues --project %s %s --format table"
# One entry per bash block, in file order: the PR block, then the branch block. The gate must ask
# about the same project and target as the list, or it answers for something else.
EXPECTED = [(GATE_CALL % (PROJECT, "pullRequest=48"), LIST_CALL % (PROJECT, "--pull-request 48")),
            (GATE_CALL % (PROJECT, "branch=develop"), LIST_CALL % (PROJECT, "--branch develop"))]

FAKE_SONAR = """#!/bin/sh
echo "$*" >> "$SONAR_LOG"
if [ "$1" = api ]; then
    if [ "$GATE" = missing ]; then echo "Access denied (HTTP 404)." >&2; exit 1; fi
    echo '{"projectStatus":{"status":"OK"}}'
else
    echo "No issues found"
fi
"""


def bash_blocks(path):
    return re.findall(r"^```bash\n(.*?)^```$", path.read_text(), re.MULTILINE | re.DOTALL)


class SonarStatusCommandsTest(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.bin = pathlib.Path(scratch.name)
        fake = self.bin / "sonar"
        fake.write_text(FAKE_SONAR)
        fake.chmod(0o755)

    def run_block(self, block, gate):
        """Run one block; return the result and the `sonar` calls it made."""
        log = self.bin / "calls"
        log.write_text("")
        env = dict(os.environ, PATH="%s%s%s" % (self.bin, os.pathsep, os.environ["PATH"]), GATE=gate,
                   SONAR_LOG=str(log))
        result = testing.run(["bash", "-c", block, "command", "48"], env=env)
        return result, log.read_text().splitlines()

    def each_block(self):
        for path in COMMANDS:
            blocks = bash_blocks(path)
            self.assertEqual(len(blocks), len(EXPECTED), "%s: expected a PR and a branch block" % path.name)
            for number, (block, calls) in enumerate(zip(blocks, EXPECTED)):
                yield "%s block %d" % (path.name, number), block, calls

    def test_missing_gate_is_an_error_not_a_clean_result(self):
        for name, block, (gate_call, _) in self.each_block():
            with self.subTest(name):
                result, calls = self.run_block(block, gate="missing")
                self.assertNotEqual(result.returncode, 0, "a 404 from the gate must fail the block")
                self.assertEqual(calls, [gate_call])
                self.assertNotIn("No issues found", result.stdout)

    def test_existing_gate_lists_the_issues_of_the_same_target(self):
        for name, block, expected in self.each_block():
            with self.subTest(name):
                result, calls = self.run_block(block, gate="ok")
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(calls, list(expected))

if __name__ == "__main__":
    unittest.main()
