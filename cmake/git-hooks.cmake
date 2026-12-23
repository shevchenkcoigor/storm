# Wire git's pre-commit hook path (issue #651; the guard is issue #995).
#
# Only Storm checked out as its own top-level project writes core.hooksPath. A
# consumer that pulls Storm in with add_subdirectory / FetchContent / CPM keeps
# its own hooks: PROJECT_IS_TOP_LEVEL is FALSE there. A Storm source tree with
# no .git inside another repository is left alone too: `git config` walks up and
# would write to the enclosing repository. A worktree's .git is a file, which
# EXISTS matches.
#
# Covered by scripts/commit/tests/test_git_hooks_cmake.py.
if(PROJECT_IS_TOP_LEVEL AND EXISTS "${PROJECT_SOURCE_DIR}/.git")
  execute_process(
    COMMAND git config core.hooksPath .githooks
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
    ERROR_QUIET)
endif()
