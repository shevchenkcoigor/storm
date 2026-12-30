#!/usr/bin/env python3
"""CI must fail, not skip, when PostgreSQL is unreachable (issue #1133).

Without STORM_REQUIRE_PG a PostgreSQL test that cannot connect is skipped and the job stays green,
so every step of ci.yml that points the tests at a server has to set the variable too.

Stdlib unittest only, no syntax newer than Python 3.9.

    python3 scripts/ci/tests/test_ci_requires_pg.py
"""
import unittest

import test_tidy_pr_step as workflow  # step_body / step_names

CONNSTR = "\n          STORM_PG_CONNSTR:"
REQUIRE = '\n          STORM_REQUIRE_PG: "1"\n'
PG_STEPS = (("test", "Test"), ("coverage", "Run coverage and enforce 100% line threshold"))


class CiRequiresPgTest(unittest.TestCase):
    def test_every_pg_step_requires_pg(self):
        for job, step in PG_STEPS:
            with self.subTest(job=job, step=step):
                body = "\n" + workflow.step_body(job, step)
                self.assertIn(CONNSTR, body)
                self.assertIn(REQUIRE, body)

    def test_no_other_step_uses_a_server(self):
        # A new step with a connection string has to be listed in PG_STEPS.
        # Every mention counts: `export`, an inline prefix or a flow-style `env:` sets it too.
        uses = [line for line in workflow.WORKFLOW.read_text().splitlines() if "STORM_PG_CONNSTR" in line]
        self.assertEqual(len(uses), len(PG_STEPS), "add the new step to PG_STEPS")


if __name__ == "__main__":
    unittest.main()
