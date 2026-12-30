#!/usr/bin/env python3
"""A sanitizer build compiles every translation unit with its sanitizer (issue #1154).

The `storm` library was created before cmake/sanitizers.cmake was included, so it was compiled
without the sanitizer while both sanitizer jobs stayed green. scripts/ci/check_sanitizer_flags.py
reads the configured build's compile_commands.json, and ci.yml runs it in every sanitizer leg.
The script runs here against hand-written build directories; the step's wiring is pinned.

Stdlib unittest only, no syntax newer than Python 3.9.

    python3 scripts/ci/tests/test_check_sanitizer_flags.py
"""
import json
import pathlib
import re
import sys
import tempfile
import unittest

from test_tidy_pr_step import job_block, step_body, step_names

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2] / "lib"))
import testing  # noqa: E402

SCRIPT = testing.REPO_ROOT / "scripts" / "ci" / "check_sanitizer_flags.py"
PRESETS = testing.REPO_ROOT / "CMakePresets.json"
STEP = "Check every translation unit is sanitized"


def unit(source, *flags):
    return {"directory": "/build", "file": source,
            "command": " ".join(("clang++",) + flags + ("-c", source))}


def check(sanitizer, commands):
    """Run the script on a build directory; None leaves that file out, a str is written as is."""
    with testing.scratch_dir_in_repo("sanitizer-flags-") as build:
        if sanitizer is not None:
            (build / "CMakeCache.txt").write_text("USE_SANITIZER:STRING=%s\n" % sanitizer)
        if commands is not None:
            text = commands if isinstance(commands, str) else json.dumps(commands)
            (build / "compile_commands.json").write_text(text)
        return testing.run([sys.executable, SCRIPT, build], merge_stderr=True)


class FlagsTest(unittest.TestCase):
    def assert_exit(self, code, ran):
        self.assertEqual(ran.returncode, code, ran.stdout)

    def test_every_unit_instrumented_passes(self):
        ran = check("thread", [unit("/s/a.cppm", "-fsanitize=thread"), unit("/s/b.cpp", "-fsanitize=thread")])
        self.assert_exit(0, ran)

    def test_one_uninstrumented_unit_fails_and_is_named(self):
        ran = check("thread", [unit("/s/lib.cppm", "-g"), unit("/s/test.cpp", "-fsanitize=thread")])
        self.assert_exit(1, ran)
        self.assertIn("/s/lib.cppm", ran.stdout)
        self.assertNotIn("/s/test.cpp", ran.stdout)

    def test_another_sanitizer_is_not_enough(self):
        self.assert_exit(1, check("thread", [unit("/s/a.cpp", "-fsanitize=address")]))

    def test_half_of_a_combined_sanitizer_fails(self):
        self.assert_exit(1, check("address,undefined", [unit("/s/a.cpp", "-fsanitize=address")]))

    def test_separate_flags_add_up(self):
        ran = check("address,undefined", [unit("/s/a.cpp", "-fsanitize=address", "-fsanitize=undefined")])
        self.assert_exit(0, ran)

    def test_no_recover_is_not_a_sanitizer_flag(self):
        ran = check("undefined", [unit("/s/a.cpp", "-fno-sanitize-recover=undefined")])
        self.assert_exit(1, ran)

    def test_a_later_no_sanitize_turns_it_off_again(self):
        # Clang applies these left to right, so a per-target opt-out leaves the unit unchecked.
        for off in ("-fno-sanitize=thread", "-fno-sanitize=all"):
            with self.subTest(off):
                self.assert_exit(1, check("thread", [unit("/s/a.cpp", "-fsanitize=thread", off)]))

    def test_a_later_sanitize_turns_it_on_again(self):
        ran = check("thread", [unit("/s/a.cpp", "-fno-sanitize=all", "-fsanitize=thread")])
        self.assert_exit(0, ran)

    def test_a_cmake_list_names_several_sanitizers(self):
        # -DUSE_SANITIZER="address;leak", as .claude/agents/git.md spells it.
        ran = check("address;leak", [unit("/s/a.cpp", "-fsanitize=address", "-fsanitize=leak")])
        self.assert_exit(0, ran)

    def test_memorywithorigins_compiles_with_memory(self):
        self.assert_exit(0, check("memorywithorigins", [unit("/s/a.cpp", "-fsanitize=memory")]))


class UnusableBuildTest(unittest.TestCase):
    """Nothing to judge is exit 2, never a pass."""

    def test_unusable_build_directories(self):
        good = [unit("/s/a.cpp", "-fsanitize=thread")]
        cases = {"no CMakeCache.txt": (None, good), "no sanitizer configured": ("", good),
                 # What CMake really caches for the option() default.
                 "sanitizer option OFF": ("OFF", good),
                 "no compile_commands.json": ("thread", None), "no translation units": ("thread", []),
                 "broken compile_commands.json": ("thread", "[{"),
                 "entry without a command": ("thread", [{"file": "/s/a.cpp", "arguments": ["clang++"]}]),
                 "unbalanced quote": ("thread", [{"file": "/s/a.cpp", "command": "clang++ \"a"}]),
                 "not a list of entries": ("thread", {"file": "/s/a.cpp"})}
        for name, (sanitizer, commands) in cases.items():
            with self.subTest(name):
                ran = check(sanitizer, commands)
                self.assertEqual(ran.returncode, 2, ran.stdout)
                # python3 itself exits 2 for a missing script, so the message is checked too.
                self.assertIn("cannot check", ran.stdout)
                self.assertNotIn("Traceback", ran.stdout)


class ConfinementTest(unittest.TestCase):
    def test_a_build_directory_outside_the_repository_is_not_read(self):
        # Sonar S8707: the path comes from the command line.
        with tempfile.TemporaryDirectory() as tmp:
            build = pathlib.Path(tmp)
            (build / "CMakeCache.txt").write_text("USE_SANITIZER:STRING=thread\n")
            (build / "compile_commands.json").write_text(json.dumps([unit("/s/a.cpp", "-fsanitize=thread")]))
            ran = testing.run([sys.executable, SCRIPT, build], merge_stderr=True)
        self.assertEqual(ran.returncode, 2, ran.stdout)
        self.assertIn("outside the repository", ran.stdout)


class CiStepTest(unittest.TestCase):
    def sanitizer_legs(self):
        presets = json.loads(PRESETS.read_text())["configurePresets"]
        sanitized = {p["name"]: p["binaryDir"] for p in presets
                     if "USE_SANITIZER" in p.get("cacheVariables", {})}
        legs = set(re.findall(r"\n          - preset: (\S+)", job_block("test")))
        return {name: sanitized[name] for name in legs & set(sanitized)}

    def test_the_step_cannot_be_quietly_switched_off(self):
        body = step_body("test", STEP)
        self.assertIn("        if: >-\n"
                      "          env.RUN_HEAVY != 'false'\n"
                      "          && (matrix.preset == 'ninja-asan-ubsan' || matrix.preset == 'ninja-tsan')\n"
                      "        env:\n", body)
        self.assertNotIn("continue-on-error", body)

    def test_every_sanitizer_leg_runs_the_check(self):
        legs = self.sanitizer_legs()
        self.assertTrue(legs, "ci.yml's test job has no sanitizer leg")
        condition = step_body("test", STEP)
        for name, binary_dir in legs.items():
            with self.subTest(preset=name):
                self.assertIn("matrix.preset == '%s'" % name, condition)
                # The step derives the build directory from the preset name.
                self.assertEqual(binary_dir, "${sourceDir}/build/" + name[len("ninja-"):])

    def test_it_checks_the_configured_build_before_building(self):
        names = step_names("test")
        self.assertEqual(names[names.index("Configure"):names.index("Build") + 1],
                         ["Configure", STEP, "Build"])
        body = step_body("test", STEP)
        self.assertIn("PRESET: ${{ matrix.preset }}", body)
        self.assertIn('run: python3 scripts/ci/check_sanitizer_flags.py "build/${PRESET#ninja-}"\n', body)


if __name__ == "__main__":
    unittest.main()
