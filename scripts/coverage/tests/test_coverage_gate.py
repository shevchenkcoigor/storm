#!/usr/bin/env python3
"""Tests for scripts/coverage/coverage_gate.py (issue #765).

One module owns what used to be two sourced bash helpers (`line_coverage.sh`,
`pg-default-connstr.sh`) plus the gate logic that commit.sh and CI's `coverage` job each
spelled out (commit.sh dropped its copy in #793; CI's job remains): read the line percentage from the lcov summary, compare it to 100.0, report
the uncovered lines (`format_ranges`, `uncovered_by_file`, merged in from the former
uncovered_lines.py, #776), and check that the PostgreSQL tests can run (#1133).

The parser is a plain function, tested on fixture text. The CLI runs as a subprocess for
what only a process shows (exit codes, stdout), with `psql` stubbed. pg-check's default
connection string is held equal to tests/test_db_helpers.h, and neither the test presets
(except `off` in *-sqlite) nor commit.sh and coverage-run-batched.sh set one (#1145). Those
two scripts run under /bin/bash (macOS: bash 3.2, #689), so they are scanned for bash-4-only
constructs.

Stdlib unittest only, no syntax newer than Python 3.7.

    python3 scripts/coverage/tests/test_coverage_gate.py
"""
import json
import os
import pathlib
import re
import subprocess
import sys
import tempfile
import unittest

REPO_ROOT = pathlib.Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO_ROOT / "scripts" / "lib"))
sys.path.insert(0, str(REPO_ROOT / "scripts" / "coverage"))
import testing  # noqa: E402
from coverage_gate import (DEFAULT_PG_CONNSTR, LCOV_RELATIVE_PATH, PG_OFF, format_ranges,  # noqa: E402
                           parse_line_coverage, uncovered_by_file)

GATE = REPO_ROOT / "scripts" / "coverage" / "coverage_gate.py"
COMMIT = REPO_ROOT / "commit.sh"
BATCHED = REPO_ROOT / "scripts" / "coverage" / "coverage-run-batched.sh"
PRESETS = REPO_ROOT / "CMakePresets.json"

DEFAULT = "dbname=storm_db"
HELPER = REPO_ROOT / "tests" / "test_db_helpers.h"


def summary(line_percent):
    """A realistic `lcov --summary` (lcov 2.x). functions/branches carry percentages too:
    anchoring on the wrong row would gate against ~81% or ~92%."""
    return "\n".join([
        "[100%] Built target coverage-run",
        "Summary coverage rate:",
        "  source files: 24",
        "  lines.......: %s%% (8613 of 8613 lines)" % line_percent,
        "  functions...: 80.6% (4100 of 5087 functions)",
        "  branches....: 92.1% (812 of 882 branches)",
        "",
    ])


class ParseLineCoverageTest(unittest.TestCase):
    def test_full_coverage(self):
        self.assertEqual(parse_line_coverage(summary("100.0")), "100.0")

    def test_partial_coverage(self):
        self.assertEqual(parse_line_coverage(summary("99.8")), "99.8")

    def test_lines_row_wins_over_functions_and_branches(self):
        self.assertEqual(parse_line_coverage(summary("97.3")), "97.3")

    def test_last_lines_row_wins(self):
        self.assertEqual(parse_line_coverage(summary("42.0") + summary("100.0")), "100.0")

    def test_no_lines_row_gives_none(self):
        text = "error: build failed\n  functions...: 80.6% (1 of 2)\n"
        self.assertIsNone(parse_line_coverage(text))

    def test_empty_input_gives_none(self):
        self.assertIsNone(parse_line_coverage(""))


class CliTest(unittest.TestCase):
    def gate(self, *args, **kwargs):
        env = dict(os.environ, NO_COLOR="1")
        env.pop("GITHUB_ACTIONS", None)
        return testing.run([GATE] + list(args), env=env, **kwargs)

    def test_script_is_executable(self):
        self.assertTrue(os.access(str(GATE), os.X_OK), "%s is not executable" % GATE)

    def test_line_coverage_prints_the_number(self):
        result = self.gate("line-coverage", input=summary("99.8"))
        self.assertEqual((result.returncode, result.stdout), (0, "99.8\n"))

    def test_line_coverage_with_no_row_prints_nothing_and_succeeds(self):
        # A no-match must come back empty for the caller's own loud error.
        result = self.gate("line-coverage", input="nothing\n")
        self.assertEqual((result.returncode, result.stdout), (0, ""))

    def test_check_passes_at_100(self):
        result = self.gate("check", input=summary("100.0"))
        self.assertEqual((result.returncode, result.stdout), (0, "Line coverage: 100.0%\n"))

    def test_check_fails_below_100_with_the_real_number(self):
        with tempfile.TemporaryDirectory() as tmp:
            result = self.gate("check", input=summary("99.8"), cwd=tmp)
        self.assertEqual(result.returncode, 1)
        self.assertIn("Line coverage: 99.8% (required: 100.0%)", result.stdout)

    def test_check_lists_the_uncovered_ranges_per_file(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = os.path.realpath(tmp)
            lcov_dir = os.path.join(root, "build", "debug", "coverage")
            os.makedirs(lcov_dir)
            records = ["SF:%s/src/a.cpp" % root, "DA:1,4", "DA:3,0", "DA:5,0", "DA:6,0", "DA:7,0",
                       "DA:8,2", "end_of_record", "SF:%s/src/b.cpp" % root, "DA:1,1", "end_of_record"]
            with open(os.path.join(lcov_dir, "coverage-filtered.lcov"), "w") as lcov:
                lcov.write("\n".join(records) + "\n")
            result = self.gate("check", input=summary("99.8"), cwd=root)
        self.assertEqual(result.returncode, 1)
        self.assertIn("src/a.cpp", result.stdout)
        self.assertIn("Lines: 3, 5-7", result.stdout)
        self.assertNotIn("src/b.cpp", result.stdout)

    def test_check_with_an_unparseable_summary_fails_loudly(self):
        result = self.gate("check", input="error: build failed\n")
        self.assertEqual(result.returncode, 1)
        self.assertIn("Could not parse line coverage", result.stdout)

    def test_check_on_empty_input_fails(self):
        self.assertEqual(self.gate("check", input="").returncode, 1)

    def test_unknown_command_is_a_usage_error(self):
        self.assertEqual(self.gate("bogus").returncode, 2)

    def test_github_actions_failure_carries_an_error_annotation(self):
        env = dict(os.environ, NO_COLOR="1", GITHUB_ACTIONS="true")
        with tempfile.TemporaryDirectory() as tmp:
            result = testing.run([GATE, "check"], env=env, input=summary("99.8"), cwd=tmp)
        self.assertIn("::error::Line coverage 99.8% is below the required 100.0%", result.stdout)


class FormatRangesTest(unittest.TestCase):
    def test_empty_input_gives_empty_string(self):
        self.assertEqual(format_ranges([]), "")

    def test_single_line(self):
        self.assertEqual(format_ranges([7]), "7")

    def test_consecutive_lines_collapse_to_a_range(self):
        self.assertEqual(format_ranges([10, 11, 12]), "10-12")

    def test_gaps_split_ranges(self):
        self.assertEqual(format_ranges([5, 10, 11, 12, 20]), "5, 10-12, 20")

    def test_two_adjacent_lines_are_a_range(self):
        self.assertEqual(format_ranges([3, 4]), "3-4")

    def test_trailing_singleton_after_range(self):
        self.assertEqual(format_ranges([1, 2, 9]), "1-2, 9")


class UncoveredByFileTest(unittest.TestCase):
    def test_collects_only_zero_count_lines(self):
        lcov = "SF:/r/a.cpp\nDA:1,3\nDA:2,0\nDA:3,0\nend_of_record\n"
        self.assertEqual(uncovered_by_file(lcov), [("/r/a.cpp", [2, 3])])

    def test_fully_covered_file_is_omitted(self):
        lcov = "SF:/r/a.cpp\nDA:1,1\nend_of_record\nSF:/r/b.cpp\nDA:4,0\nend_of_record\n"
        self.assertEqual(uncovered_by_file(lcov), [("/r/b.cpp", [4])])

    def test_multiple_files_keep_order(self):
        lcov = "SF:b\nDA:2,0\nSF:a\nDA:1,0\n"
        self.assertEqual(uncovered_by_file(lcov), [("b", [2]), ("a", [1])])

    def test_ignores_branch_and_function_records(self):
        lcov = "SF:a\nFN:1,f\nFNDA:0,f\nBRDA:1,0,0,0\nDA:5,0\n"
        self.assertEqual(uncovered_by_file(lcov), [("a", [5])])

    def test_count_with_checksum_field_is_parsed(self):
        # `DA:<line>,<count>[,<checksum>]` — the count is the second field only.
        self.assertEqual(uncovered_by_file("SF:a\nDA:6,0,abc\nDA:7,2,abc\n"), [("a", [6])])

    def test_no_records_gives_empty_list(self):
        self.assertEqual(uncovered_by_file(""), [])

    def test_crlf_input(self):
        self.assertEqual(uncovered_by_file("SF:a\r\nDA:1,0\r\n"), [("a", [1])])


class UncoveredCliTest(unittest.TestCase):
    """`uncovered` reads one fixed path under its cwd and takes no arguments."""

    def run_cli(self, lcov_text, *args):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp).resolve()
            if lcov_text is not None:
                lcov = root / LCOV_RELATIVE_PATH
                lcov.parent.mkdir(parents=True)
                lcov.write_text(lcov_text.replace("/r", str(root)))
            return subprocess.run(
                [sys.executable, str(GATE), "uncovered"] + list(args), cwd=str(root),
                stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                universal_newlines=True, check=False)

    def test_missing_file_prints_nothing_and_succeeds(self):
        result = self.run_cli(None)
        self.assertEqual((result.returncode, result.stdout), (0, ""))

    def test_prints_relative_path_and_ranges(self):
        result = self.run_cli("SF:/r/src/a.cpp\nDA:1,0\nDA:2,0\nDA:9,0\n")
        self.assertEqual(result.returncode, 0)
        self.assertIn("src/a.cpp", result.stdout)
        self.assertNotIn("/r/src/a.cpp", result.stdout)
        self.assertIn("1-2, 9", result.stdout)

    def test_unparseable_lcov_prints_fallback_note(self):
        result = self.run_cli("SF:/r/a.cpp\nDA:1,1\n")
        self.assertIn("could not parse uncovered lines from lcov", result.stdout)

    def test_logical_pwd_through_a_symlink_still_gives_relative_paths(self):
        # bash printed paths relative to the LOGICAL $PWD (/tmp/x), while getcwd()
        # is the physical one (/private/tmp/x on macOS). The SF: lines hold whichever
        # the build recorded, so the helper must honour $PWD when it names the cwd.
        with tempfile.TemporaryDirectory() as tmp:
            real = pathlib.Path(tmp).resolve() / "real"
            link = pathlib.Path(tmp).resolve() / "link"
            (real / LCOV_RELATIVE_PATH).parent.mkdir(parents=True)
            (real / LCOV_RELATIVE_PATH).write_text("SF:%s/src/a.cpp\nDA:1,0\n" % link)
            link.symlink_to(real)
            env = dict(os.environ, PWD=str(link))
            result = subprocess.run([sys.executable, str(GATE), "uncovered"], cwd=str(link), env=env,
                                    stdout=subprocess.PIPE, universal_newlines=True, check=False)
        self.assertIn("src/a.cpp", result.stdout)
        self.assertNotIn(str(link), result.stdout)

    def test_stale_pwd_falls_back_to_the_real_cwd(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp).resolve()
            (root / LCOV_RELATIVE_PATH).parent.mkdir(parents=True)
            (root / LCOV_RELATIVE_PATH).write_text("SF:%s/src/a.cpp\nDA:1,0\n" % root)
            env = dict(os.environ, PWD="/definitely/not/here")
            result = subprocess.run([sys.executable, str(GATE), "uncovered"], cwd=str(root), env=env,
                                    stdout=subprocess.PIPE, universal_newlines=True, check=False)
        self.assertIn("src/a.cpp", result.stdout)
        self.assertNotIn(str(root) + "/", result.stdout)

    def test_no_color_env_gives_plain_text(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp).resolve()
            (root / LCOV_RELATIVE_PATH).parent.mkdir(parents=True)
            (root / LCOV_RELATIVE_PATH).write_text("SF:%s/src/a.cpp\nDA:1,0\n" % root)
            env = dict(os.environ, PWD=str(root), NO_COLOR="1")
            result = subprocess.run([sys.executable, str(GATE), "uncovered"], cwd=str(root), env=env,
                                    stdout=subprocess.PIPE, universal_newlines=True, check=False)
        self.assertNotIn("\033", result.stdout)
        self.assertIn("  src/a.cpp\n    Lines: 1\n", result.stdout)

    def test_empty_no_color_keeps_the_colors(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp).resolve()
            (root / LCOV_RELATIVE_PATH).parent.mkdir(parents=True)
            (root / LCOV_RELATIVE_PATH).write_text("SF:%s/src/a.cpp\nDA:1,0\n" % root)
            env = dict(os.environ, PWD=str(root), NO_COLOR="")
            result = subprocess.run([sys.executable, str(GATE), "uncovered"], cwd=str(root), env=env,
                                    stdout=subprocess.PIPE, universal_newlines=True, check=False)
        self.assertIn("\033[", result.stdout)

    def test_arguments_are_rejected(self):
        # No path comes from the command line: a stray argument is a usage error.
        result = self.run_cli("SF:/r/a.cpp\nDA:1,0\n", "/etc/passwd")
        self.assertEqual((result.returncode, result.stdout), (2, ""))


class PgCheckCliTest(unittest.TestCase):
    """`pg-check` runs a query through `psql` (stubbed here): a server that answers but refuses the role is a failure."""

    REFUSED = 'psql: error: FATAL:  Peer authentication failed for user "storm_db"'

    def run_check(self, psql_script, connstr=DEFAULT):
        with tempfile.TemporaryDirectory() as tmp:
            if psql_script is not None:
                psql = pathlib.Path(tmp) / "psql"
                psql.write_text("#!/bin/sh\n" + psql_script)
                psql.chmod(0o755)
            env = dict(os.environ, PATH=tmp)
            env.pop("STORM_PG_CONNSTR", None)
            if connstr is not None:
                env["STORM_PG_CONNSTR"] = connstr
            return testing.run([sys.executable, GATE, "pg-check"], env=env)

    def test_login_succeeds(self):
        result = self.run_check("echo t\n")
        self.assertEqual((result.returncode, result.stdout), (0, ""))

    def test_refused_login_fails_and_says_why(self):
        result = self.run_check("echo '%s' >&2\nexit 2\n" % self.REFUSED)
        self.assertEqual(result.returncode, 1)
        self.assertIn("Peer authentication failed", result.stdout)

    def test_a_role_that_cannot_create_schemas_fails(self):
        # The tests create a schema per process: a login without CREATE cannot run them.
        result = self.run_check("echo f\n")
        self.assertEqual(result.returncode, 1)
        self.assertIn("CREATE", result.stdout)

    def test_missing_psql_is_not_a_pass(self):
        result = self.run_check(None)
        self.assertEqual(result.returncode, 1)
        self.assertIn("psql", result.stdout)

    def test_an_unset_connection_string_checks_the_default_database(self):
        # The tests fall back to it, so the check has to log in there too (#1145).
        result = self.run_check('echo "$*" >&2\nexit 2\n', None)
        self.assertEqual(result.returncode, 1)
        # "-d": the stub's echo of its arguments, not the "PostgreSQL at [...]" prefix.
        self.assertIn("-d " + DEFAULT, result.stdout)

    def test_an_empty_string_is_not_replaced_by_the_default(self):
        # libpq reads "" as "use the PG* defaults", and so do the tests.
        result = self.run_check("exit 2\n", "")
        self.assertIn("PostgreSQL at []", result.stdout)

    def test_off_is_not_a_pass(self):
        result = self.run_check("echo t\n", "off")
        self.assertEqual(result.returncode, 1)
        self.assertIn("turned off", result.stdout)

    def test_a_failure_names_the_connection_string(self):
        result = self.run_check('echo "$*" >&2\nexit 2\n', "host=ci-pg dbname=x")
        self.assertEqual(result.returncode, 1)
        self.assertIn("PostgreSQL at [host=ci-pg dbname=x]", result.stdout)
        self.assertIn("-d host=ci-pg dbname=x", result.stdout)

    def test_a_string_libpq_rejects_fails_although_psql_accepts_it(self):
        # `psql -d storm_db` reads a database name; PQconnectdb("storm_db") is an error.
        result = self.run_check("echo t\n", "storm_db")
        self.assertEqual(result.returncode, 1)
        self.assertIn("connection string", result.stdout)

    def test_uri_and_empty_strings_reach_psql(self):
        for connstr in ("postgresql:///storm_db", "postgres:///storm_db", ""):
            with self.subTest(connstr=connstr):
                self.assertEqual(self.run_check("echo t\n", connstr).returncode, 0)

    def test_runs_a_query_without_prompting_for_a_password(self):
        result = self.run_check('echo "$*" >&2\nexit 2\n')
        self.assertIn("-w", result.stdout)
        self.assertIn("-d " + DEFAULT, result.stdout)
        self.assertIn("has_database_privilege", result.stdout)


class PgConnstrDefaultTest(unittest.TestCase):
    """The test helper owns the default connection string (#1145); nothing else passes one."""

    def helper_constant(self, name):
        found = re.search(r'%s = "([^"]*)"' % name, HELPER.read_text())
        self.assertIsNotNone(found, "%s is missing from %s" % (name, HELPER))
        return found.group(1)

    def test_pg_check_logs_in_where_the_tests_do(self):
        self.assertEqual(DEFAULT_PG_CONNSTR, self.helper_constant("kDefaultPgConnstr"))
        self.assertEqual(PG_OFF, self.helper_constant("kPgOff"))

    def test_only_the_sqlite_presets_set_the_variable_and_only_to_off(self):
        # A preset's `environment` replaces an exported value, so any other one would
        # make it impossible to point the tests at another server.
        data = json.loads(PRESETS.read_text())
        # Test presets inherit the environment of their configure preset.
        for preset in data["configurePresets"]:
            self.assertNotIn("STORM_PG_CONNSTR", preset.get("environment", {}), preset["name"])
        presets = data["testPresets"]
        sqlite_only = [p for p in presets if p["name"].endswith("-sqlite")]
        self.assertTrue(sqlite_only, "no *-sqlite test preset")
        for preset in presets:
            with self.subTest(preset=preset["name"]):
                environment = preset.get("environment", {})
                if preset in sqlite_only:
                    self.assertEqual(environment.get("STORM_PG_CONNSTR"), PG_OFF)
                else:
                    self.assertNotIn("STORM_PG_CONNSTR", environment)

    def test_the_shell_scripts_set_no_default_of_their_own(self):
        for script in (COMMIT, BATCHED):
            code = [line for line in script.read_text().splitlines() if not line.lstrip().startswith("#")]
            with self.subTest(script=script.name):
                # No mention at all: `${VAR:=...}` and `unset` change the server too.
                self.assertFalse([line for line in code if "STORM_PG_CONNSTR" in line])


class NoBash4ConstructsTest(unittest.TestCase):
    """commit.sh runs under `#!/bin/bash`, bash 3.2 on macOS (#689): a bash-4 construct
    breaks there while CI's bash 5 accepts it. Comment lines are skipped; the pattern covers
    the common constructs, not every bash-4 feature."""

    BASH4 = re.compile(r"\b(mapfile|readarray|coproc)\b"
                       r"|\b(local|declare|typeset)\s+-[a-zA-Z]*[nAglu]"
                       r"|\$\{[a-zA-Z_][a-zA-Z_0-9]*(\[@\])?(,,?|\^\^?)")
    TARGETS = ("commit.sh", "scripts/coverage/coverage-run-batched.sh")

    def test_pattern_matches_what_it_claims_to(self):
        # A broken regex must not make the scan vacuous.
        samples = ["mapfile -t a < f", "  local -n r=$1", "declare -A m", "x=${v,,}",
                   "declare -l low", "y=${arr[@]^^}"]
        for sample in samples:
            self.assertTrue(self.BASH4.search(sample), sample)
        for fine in ("local -a ok", "x=${v:-,}"):
            self.assertFalse(self.BASH4.search(fine), fine)

    def test_targets_exist_and_use_no_bash4_constructs(self):
        for relative in self.TARGETS:
            path = REPO_ROOT / relative
            self.assertTrue(path.is_file(), "%s is missing" % relative)
            for number, line in enumerate(path.read_text().splitlines(), 1):
                if line.lstrip().startswith("#"):
                    continue
                self.assertFalse(self.BASH4.search(line), "%s:%d: %s" % (relative, number, line))


class CiCoverageBuildTest(unittest.TestCase):
    def test_the_job_builds_only_the_binary_coverage_runs(self):
        # The debug preset also enables tools, which the coverage run never executes (#960).
        workflow = (REPO_ROOT / ".github" / "workflows" / "ci.yml").read_text()
        job = re.search(r"\n  coverage:\n(.*?)(?=\n  [A-Za-z0-9_-]+:\n|\Z)", workflow, re.DOTALL)
        self.assertIsNotNone(job, "ci.yml has no `coverage:` job; update this test if it was renamed")
        # Every build of the debug preset, in `run: |` blocks too; `ninja-debug-coverage` is another preset.
        builds = re.findall(r"cmake --build --preset ninja-debug(?![-\w])[^\n]*", job.group(1))
        self.assertEqual(builds, ["cmake --build --preset ninja-debug --target storm_tests"])


if __name__ == "__main__":
    unittest.main()
