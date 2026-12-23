#!/usr/bin/env python3
"""Tests for cmake/git-hooks.cmake: the configure-time core.hooksPath writer (issues #651, #995).

A configure of Storm wires `git config core.hooksPath .githooks` so a fresh clone or worktree
runs .githooks/pre-commit. Before #995 it did so unconditionally, in CMAKE_SOURCE_DIR, which
broke two ways:
  - Storm consumed via add_subdirectory / FetchContent / CPM: CMAKE_SOURCE_DIR is the
    CONSUMER's project, so the consumer's own hooks path was overwritten;
  - Storm sources without .git (a source archive) inside another repository: `git config`
    walks UP to the enclosing repository and writes there.

The guard is PROJECT_IS_TOP_LEVEL AND EXISTS "${PROJECT_SOURCE_DIR}/.git" (a worktree's .git is
a file, which EXISTS also matches).

Strategy: copy the REAL cmake/git-hooks.cmake into throwaway trees, configure them with the real
`cmake -S/-B` (LANGUAGES NONE, so no compiler), and read the resulting `git config --local`. The
trees are a top-level Storm (clone, worktree, source archive), and a consumer project that
add_subdirectory()s Storm. Only the cmake wrapper project is synthesized; the module under test is
not.

Needs git and cmake (>= 3.21 for PROJECT_IS_TOP_LEVEL; the harness uses 3.30 like the root).
Stdlib unittest, no syntax newer than Python 3.7.

    python3 scripts/commit/tests/test_git_hooks_cmake.py
"""
import os
import pathlib
import shutil
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2] / "lib"))
import testing  # noqa: E402

REPO_ROOT = testing.REPO_ROOT
MODULE = REPO_ROOT / "cmake" / "git-hooks.cmake"
ROOT_CMAKELISTS = REPO_ROOT / "CMakeLists.txt"
WIRED = ".githooks"
CONSUMER_HOOKS = "consumer-hooks"
OUTER_HOOKS = "outer-hooks"

ENVIRONMENT = testing.environment_without_git_hook_variables()

HARNESS_STORM = """cmake_minimum_required(VERSION 3.30)
project(storm LANGUAGES NONE)
include(cmake/git-hooks.cmake)
"""

HARNESS_CONSUMER = """cmake_minimum_required(VERSION 3.30)
project(consumer LANGUAGES NONE)
add_subdirectory(storm)
"""


def git(directory, *args):
    return testing.run(["git", "-C", str(directory)] + list(args), env=ENVIRONMENT, merge_stderr=True)


def local_hooks_path(directory):
    """core.hooksPath set in `directory`'s own repository (not inherited, not global), as a list."""
    result = git(directory, "config", "--local", "--get-all", "core.hooksPath")
    if result.returncode not in (0, 1):  # 1 is "not set"; anything else is git itself failing
        raise AssertionError("git config failed in %s: %s" % (directory, result.stdout))
    return result.stdout.split()


class GitHooksCmakeTest(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.tmp = pathlib.Path(os.path.realpath(scratch.name))

    # --- fixtures ---

    def make_git_repo(self, path, hooks=None):
        path.mkdir(parents=True, exist_ok=True)
        self.assertEqual(git(path, "init", "--quiet").returncode, 0)
        if hooks is not None:
            self.assertEqual(git(path, "config", "core.hooksPath", hooks).returncode, 0)
        return path

    def make_storm(self, directory, dotgit=True):
        """A Storm source tree: the real module plus a harness CMakeLists. `dotgit` decides whether
        the tree is its own repository (a clone) or a plain source archive."""
        (directory / "cmake").mkdir(parents=True, exist_ok=True)
        shutil.copy(str(MODULE), str(directory / "cmake" / "git-hooks.cmake"))
        (directory / "CMakeLists.txt").write_text(HARNESS_STORM, encoding="utf-8")
        if dotgit:
            self.make_git_repo(directory)  # init in place: the harness files are already there
        return directory

    def configure(self, source):
        build = self.tmp / ("build-" + source.name)
        return testing.run(["cmake", "-S", str(source), "-B", str(build)], env=ENVIRONMENT, merge_stderr=True)

    # --- scenarios ---

    def test_top_level_clone_is_wired(self):
        storm = self.make_storm(self.tmp / "storm")
        result = self.configure(storm)
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertEqual(local_hooks_path(storm), [WIRED])

    def test_top_level_worktree_is_wired(self):
        # A worktree's .git is a FILE; the guard's EXISTS must still match it.
        main = self.make_git_repo(self.tmp / "main")
        self.assertEqual(git(main, "-c", "user.name=Storm Test", "-c", "user.email=storm-test@example.com",
                             "-c", "commit.gpgsign=false", "commit", "--quiet", "--allow-empty",
                             "-m", "root").returncode, 0)
        worktree = self.tmp / "worktree"
        self.assertEqual(git(main, "worktree", "add", "--quiet", str(worktree)).returncode, 0)
        self.assertTrue((worktree / ".git").is_file(), "fixture: a worktree's .git should be a file")
        self.make_storm(worktree, dotgit=False)
        result = self.configure(worktree)
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertEqual(local_hooks_path(worktree), [WIRED])

    def test_source_archive_inside_another_repository_leaves_it_alone(self):
        # No .git inside Storm, but it is top-level: `git config` would walk up into `outer`.
        outer = self.make_git_repo(self.tmp / "outer", hooks=OUTER_HOOKS)
        storm = self.make_storm(outer / "storm", dotgit=False)
        result = self.configure(storm)
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertEqual(local_hooks_path(outer), [OUTER_HOOKS],
                         "the enclosing repository's core.hooksPath was overwritten")

    def test_consumer_keeps_its_own_hooks_path(self):
        # add_subdirectory()/FetchContent/CPM: Storm is not the top-level project. Both shapes
        # of the Storm checkout are covered: a git clone (CPM/FetchContent clone) and an archive.
        for dotgit in (True, False):
            with self.subTest(storm_has_dot_git=dotgit):
                consumer = self.make_git_repo(self.tmp / ("consumer-%s" % dotgit), hooks=CONSUMER_HOOKS)
                (consumer / "CMakeLists.txt").write_text(HARNESS_CONSUMER, encoding="utf-8")
                self.make_storm(consumer / "storm", dotgit=dotgit)
                result = self.configure(consumer)
                self.assertEqual(result.returncode, 0, result.stdout)
                self.assertEqual(local_hooks_path(consumer), [CONSUMER_HOOKS],
                                 "the consumer's core.hooksPath was overwritten")
                if dotgit:
                    # A dependency that is itself a clone is not wired either: only a top-level
                    # Storm writes its own hooks path (PROJECT_IS_TOP_LEVEL is the term that decides
                    # it). Without its own .git, `git -C storm` would read the consumer's repo instead.
                    self.assertEqual(local_hooks_path(consumer / "storm"), [],
                                     "a Storm clone consumed as a dependency was wired")

    def test_root_cmakelists_includes_the_module(self):
        # Wiring, not the guard: the root project must still reach the module, or nothing is wired.
        # An active line after project(): PROJECT_IS_TOP_LEVEL is unset before it.
        self.assertRegex(ROOT_CMAKELISTS.read_text(encoding="utf-8"),
                         r"(?ms)^project\(.*^include\(cmake/git-hooks\.cmake\)")


if __name__ == "__main__":
    unittest.main()
