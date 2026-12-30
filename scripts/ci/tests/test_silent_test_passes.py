#!/usr/bin/env python3
"""A test run must not report success when it should fail (issue #1151).

Two ways it did:

* UBSan prints a finding and carries on, so the process exits 0. The REAL
  cmake/sanitizers.cmake is included from a harness project whose stand-in for the fetched
  cmake-scripts adds only -fsanitize=undefined (no network, and no ASan, which the self-test
  does not need). The harness builds a program with a signed overflow and runs it.
* `ctest --preset` on a tree with nothing built printed "No tests were found!!!" and exited 0.
  Every test preset of the REAL CMakePresets.json runs in a throwaway copy with no build.

The harness includes the module before its target; it does not check where the root
CMakeLists.txt includes it.

Needs cmake, ctest, ninja and a C++ compiler. Stdlib unittest, no syntax newer than Python 3.7.

    python3 scripts/ci/tests/test_silent_test_passes.py
"""
import json
import os
import pathlib
import shutil
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2] / "lib"))
import testing  # noqa: E402

PRESETS = testing.REPO_ROOT / "CMakePresets.json"
SANITIZERS_CMAKE = testing.REPO_ROOT / "cmake" / "sanitizers.cmake"

# Each of these can turn a test green without the fix, or red with it.
ENV = {key: value for key, value in os.environ.items()
       if key not in ("UBSAN_OPTIONS", "CTEST_NO_TESTS_ACTION", "CXXFLAGS", "LDFLAGS")}

HARNESS = """cmake_minimum_required(VERSION 3.16)
project(ubsan_harness LANGUAGES CXX)
set(cmake-scripts_SOURCE_DIR "${{CMAKE_CURRENT_SOURCE_DIR}}")
include("{module}")
add_executable(overflow overflow.cpp)
"""

CMAKE_SCRIPTS_STAND_IN = """function(add_sanitizer_support)
  add_compile_options(-fsanitize=undefined)
  add_link_options(-fsanitize=undefined)
endfunction()
"""

OVERFLOW = """#include <limits.h>
#include <stdio.h>
int main(int argc, char**) {
    int value = INT_MAX;
    value += argc;
    printf("carried on: %d\\n", value);
    return 0;
}
"""


def presets(kind):
    return json.loads(PRESETS.read_text())[kind]


def require(tool):
    if not shutil.which(tool):
        raise AssertionError(tool + " not found on PATH")


class UbsanFindingFailsTheProcessTest(unittest.TestCase):
    def test_signed_overflow_exits_non_zero(self):
        require("cmake")
        sanitizer = next(p for p in presets("configurePresets")
                         if p["name"] == "ninja-asan-ubsan")["cacheVariables"]["USE_SANITIZER"]
        with tempfile.TemporaryDirectory() as tmp:
            source = pathlib.Path(tmp)
            (source / "CMakeLists.txt").write_text(HARNESS.format(module=SANITIZERS_CMAKE))
            (source / "sanitizers.cmake").write_text(CMAKE_SCRIPTS_STAND_IN)
            (source / "overflow.cpp").write_text(OVERFLOW)
            for command in (["cmake", "-G", "Ninja", "-S", source, "-B", source / "build",
                             "-DUSE_SANITIZER=" + sanitizer],
                            ["cmake", "--build", source / "build"]):
                built = testing.run(command, env=ENV, merge_stderr=True)
                self.assertEqual(built.returncode, 0, built.stdout)
            ran = testing.run([source / "build" / "overflow"], env=ENV, merge_stderr=True)
        self.assertIn("runtime error", ran.stdout)
        self.assertNotEqual(ran.returncode, 0, ran.stdout)


class EmptyTestRunFailsTest(unittest.TestCase):
    def test_every_test_preset_fails_when_nothing_is_built(self):
        require("ctest")
        names = [p["name"] for p in presets("testPresets") if not p.get("hidden")]
        self.assertTrue(names, "CMakePresets.json has no test preset")
        with tempfile.TemporaryDirectory() as tmp:
            shutil.copy(str(PRESETS), tmp)
            for name in names:
                with self.subTest(preset=name):
                    ran = testing.run(["ctest", "--preset", name], cwd=tmp, env=ENV, merge_stderr=True)
                    # The message proves ctest got as far as looking for tests.
                    self.assertIn("No tests were found", ran.stdout)
                    self.assertNotEqual(ran.returncode, 0, ran.stdout)


if __name__ == "__main__":
    unittest.main()
