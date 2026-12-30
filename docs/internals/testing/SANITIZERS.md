# Sanitizer Builds

Storm provides sanitizer-enabled CMake presets for catching memory, concurrency, and undefined-behavior bugs at runtime.

## Available Presets

| Preset | Sanitizers | Detects | SQLite-only variant |
|--------|-----------|---------|-------------------|
| `ninja-asan-ubsan` | ASAN + LSAN + UBSAN | Memory errors, leaks, undefined behavior | `ninja-asan-ubsan-sqlite` |
| `ninja-tsan` | TSAN | Data races in `thread_local` patterns | `ninja-tsan-sqlite` |
| `ninja-msan` | MSAN | Reads from uninitialized memory | `ninja-msan-sqlite` |

> **Note**: ASAN, TSAN, and MSAN are mutually exclusive — they cannot be combined in a single build.

> **MSAN is not run in CI.** Under `import std;` (#326), GTest's static `TEST()`
> registration move-constructs `std::string` through the MSAN-instrumented std
> module, and MSAN reports the SSO buffer as uninitialized — aborting the binary
> before any test body runs. This is a false positive in clang-p2996's MSAN +
> `import std;` combination, so the preset produces no signal; the matrix entry
> was removed from `.github/workflows/ci.yml` (not merely `continue-on-error`).
> It is kept as a local-only preset for future investigation. See
> [MSAN_LIBC_FIX.md](MSAN_LIBC_FIX.md) and issue #326.

## Quick Start

```bash
# Configure + build + test with ASAN+UBSAN
cmake --preset ninja-asan-ubsan && cmake --build --preset ninja-asan-ubsan
ctest --preset ninja-asan-ubsan

# SQLite only (skips PostgreSQL)
ctest --preset ninja-asan-ubsan-sqlite

# Configure + build + test with TSAN
cmake --preset ninja-tsan && cmake --build --preset ninja-tsan
ctest --preset ninja-tsan

# TSAN SQLite only
ctest --preset ninja-tsan-sqlite

# Configure + build + test with MSAN
cmake --preset ninja-msan && cmake --build --preset ninja-msan
ctest --preset ninja-msan

# MSAN SQLite only
ctest --preset ninja-msan-sqlite
```

Every test preset fails when it finds no tests (`noTestsAction: error`, #1151), so running one
before building is an error rather than a pass.

## Every Translation Unit Is Instrumented

`cmake/sanitizers.cmake` adds its flags with `add_compile_options()`, which reaches only the targets
created after it, so the root `CMakeLists.txt` includes it before `add_library(storm)`. Until #1154 it
did not: the library was compiled without the sanitizer while the sanitizer jobs passed.

CI's `ninja-asan-ubsan` and `ninja-tsan` legs check this after configuring, before building
(`scripts/ci/check_sanitizer_flags.py`): every entry of `compile_commands.json` must carry the flags.
The check needs only a configure. The local-only `ninja-msan` preset fails it: `cmake/sanitizers.cmake`
never adds the `-fsanitize=memory` flags.

```bash
scripts/ci/check_sanitizer_flags.py build/tsan
```

## What Each Sanitizer Catches

### ASAN — AddressSanitizer
- Buffer overflows (stack, heap, global)
- Use-after-free
- Use-after-return / use-after-scope
- Double-free, invalid free

### LSAN — LeakSanitizer (bundled with ASAN on Linux)
On Linux, **LSAN is automatically included in ASAN** — no separate preset needed.
It runs at program exit and reports any memory that was allocated but never freed.
The `ninja-asan-ubsan` test preset sets `ASAN_OPTIONS=detect_leaks=1` to make this explicit.

### UBSAN — UndefinedBehaviorSanitizer
- Signed integer overflow
- Null pointer dereference
- Out-of-bounds array access
- Invalid enum values
- Misaligned pointer use

By default UBSan prints a finding and carries on, and the process exits 0.
`-fno-sanitize-recover=undefined` (`cmake/sanitizers.cmake`, #1151) makes a finding end the process
with a non-zero exit however the tests are started.

The `ninja-asan-ubsan` test preset also sets `UBSAN_OPTIONS=print_stacktrace=1:abort_on_error=1`,
which adds a stack trace and turns that exit into an abort. CI runs the test presets (#1152), so it
gets these options; `ctest --test-dir` or the binary run by hand does not.

### TSAN — ThreadSanitizer
- Data races between threads
- Lock-order inversions
- Races on `thread_local` storage

Particularly relevant for Storm's `thread_local` connection pattern.
The test preset uses `jobs: 8`: one process per `storm_tests` shard (#994), like every other preset.

### MSAN — MemorySanitizer

- Reads from uninitialized memory (stack, heap, globals)
- Use-of-uninitialized-value in conditionals, function args, returns

MSAN with origin tracking (`-fsanitize-memory-track-origins`) is enabled by default in the `ninja-msan` preset. This reports **where** the uninitialized memory was allocated, making bugs much easier to diagnose.

The test preset sets `MSAN_OPTIONS=abort_on_error=1:print_stats=1`.

> **Important**: MSAN requires **every library in the dependency chain** to be compiled with MSAN instrumentation. The custom `clang-p2996` toolchain (libc++, libc++abi, libunwind) must be built with `-fsanitize=memory`. Uninstrumented libraries produce false positives.

## Build Directories

Each sanitizer preset uses its own binary directory to avoid cache conflicts:

| Preset | Binary dir |
|--------|-----------|
| `ninja-debug` | `build/debug` |
| `ninja-asan-ubsan` | `build/asan-ubsan` |
| `ninja-tsan` | `build/tsan` |
| `ninja-msan` | `build/msan` |

## Important Notes

- **No coverage**: Sanitizer presets do not enable `ENABLE_COVERAGE`. Coverage and sanitizers conflict — use `ninja-debug` for coverage.
- **Sharded tests (#994)**: CTest runs `storm_tests` as `STORM_TEST_SHARDS` (8) GoogleTest shards, not one process per test case, and the sanitizer test presets run the shards in parallel (`jobs: 8`). Process-per-case isolation was kept for no sanitizer: a shard still runs every test case and its threads under the sanitizer, so nothing goes unchecked; what is lost is attribution — a LeakSanitizer report at exit names the shard, not the test case (rerun that shard with `--gtest_filter` to narrow it). `-DSTORM_TEST_SHARDS=0` restores one CTest test per case. The CI ASAN/TSAN legs were the slowest (test step 757-1103 s and 422-694 s over five runs, 2026-12-14/15), so they gain the most (CI runs these presets, #1152); the sharded time there is not yet measured.
- **Stack traces**: All presets add `-fno-omit-frame-pointer` for accurate stack traces in sanitizer reports.
- **False positives**: TSAN may produce false positives if SQLite or libpq were not compiled with TSAN. If you see races only in third-party code, suppress them with a TSAN suppression file.

- **False positives (MSAN)**: MSAN is the strictest sanitizer — any uninstrumented library call can trigger false positives. If you see reports only in third-party code (e.g., SQLite, libpq), ensure those libraries were built with MSAN or suppress the specific reports.
