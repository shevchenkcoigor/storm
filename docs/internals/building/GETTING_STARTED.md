# Getting Started

Storm builds against a custom Clang with C++26 reflection (`clang-p2996`). Two
ways to get a working build environment — but first, one command that is not
about the toolchain at all.

## First, after cloning — wire the pre-commit hook

```bash
git config core.hooksPath .githooks
```

`core.hooksPath` is local git config: it lives in `.git/config`, is never
cloned, and no CI job can see it (CI does not commit). Until you set it,
`.githooks/pre-commit` — and therefore `commit.sh`, which runs clang-format
and the test suite that CLAUDE.md rule #3
says never to skip — does not run on your commits, with nothing in the output
to say so (issue #651).

Two other places set it for you, and neither is a substitute for running it
yourself:

- a successful `cmake --preset …` (`cmake/git-hooks.cmake` sets it as a side effect, only when Storm is the top-level project with its own `.git`, so a project that consumes Storm keeps its own hooks path, #995),
  which is no help before your first configure, or in a clone that has no
  toolchain to configure with;
- `.claude/hooks/session-start.sh`, for Claude Code sessions only.

It is idempotent, so re-running it costs nothing. To confirm:

```bash
git config --get core.hooksPath   # → .githooks
```

Note that the hook needs the toolchain to do its work: in a clone without one,
a commit touching C++ or cmake now **fails** rather than silently skipping the
checks. That is the intended direction. Without a local toolchain you can still
build and run tests in the `storm-ci` image (Option 1 below), but committing C++
or cmake changes needs the native toolchain. A commit that runs tests, and the
coverage gate, also need a running PostgreSQL, which the image does not ship
([setup](../testing/TESTING.md#postgresql-access-for-commits)).

## Option 1 (recommended) — Build via Docker

Use the prebuilt `storm-ci` image. It bundles clang-p2996, libc++, and all
system dependencies. No toolchain build from source.

```bash
git clone https://github.com/spiritEcosse/storm.git
cd storm

# One-shot release build inside the image.
docker run --rm -v "$(pwd):/storm" -w /storm \
    ghcr.io/shevchenkcoigor/storm-ci:latest \
    bash -c "cmake --preset ninja-release && cmake --build --preset ninja-release"

# Or drop into an interactive shell for iterative work.
docker run --rm -it -v "$(pwd):/storm" -w /storm \
    ghcr.io/shevchenkcoigor/storm-ci:latest
```

The image's entrypoint creates the `${sourceDir}/../clang-p2996` symlink Storm's
`CMakePresets.json` expects, regardless of where you mount the workspace.

The same image runs in CI, so a green local build is a strong predictor of
green CI.

## Option 2 — Build clang-p2996 from source

If you can't use Docker (e.g. host doesn't support it, or you're working on the
toolchain itself), follow the upstream build instructions for
[bloomberg/clang-p2996](https://github.com/bloomberg/clang-p2996) and place the
result at `../clang-p2996` (sibling to the Storm source tree). Expect a
multi-hour build.

Once `../clang-p2996/build/bin/clang` exists, the standard preset commands work:

```bash
cmake --preset ninja-release
cmake --build --preset ninja-release
```

## Interrupted CPM clone

If a configure is killed while CPM is cloning a dependency, `.cache/CPM/<name>/<hash>/` keeps a
`.git` but an empty working tree, and CPM reuses it as a cache hit forever. Configure detects this
and stops, naming the directory; delete that directory and configure again. In CI, delete
the `cpm-*` Actions cache instead.

## Python and PyYAML

The tests and benchmarks convert their YAML corpora to JSON at build time, so the Python 3
CMake finds must be able to `import yaml`. Configure checks this and stops with the
interpreter's path if it can't; it never installs anything. Either install PyYAML into that Python
(`<python> -m pip install pyyaml`; a Homebrew Python refuses a bare `pip install` as
"externally managed", so use a venv — `python3 -m venv ~/.venvs/storm &&
~/.venvs/storm/bin/pip install pyyaml` — or an OS package such as `pacman -S python-yaml` /
`apt install python3-yaml`), or point CMake at a Python that
has it — delete `CMakeCache.txt` first if a different one is already cached:

```bash
cmake --preset ninja-debug -DPython3_EXECUTABLE=/path/to/python3
```

## Next steps

- Common workflows: [COMMON_TASKS.md](COMMON_TASKS.md)
- Running tests: [TESTING.md](../testing/TESTING.md)
- Coverage: [CODE_COVERAGE.md](../testing/CODE_COVERAGE.md)
- Adding features: [ADDING_FEATURES.md](ADDING_FEATURES.md)
