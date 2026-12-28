# FUZZING.md — libFuzzer Stress Testing

Storm uses **libFuzzer** (built into the custom Clang at `../clang-p2996/`) to stress-test the **runtime SQL binding and execution layer** — the only part of the ORM that can produce crashes or undefined behaviour at runtime. Compile-time SQL generation is safe by construction.

## What Is Fuzzed

| Harness | What it tests |
|---------|--------------|
| `fuzz_where_string` | String WHERE filters: the six comparisons, `IN`, `BETWEEN`, `LIKE` — **result-checked** against a raw-SQL twin (see [Result-checking harnesses](#result-checking-harnesses-the-oracle)) |
| `fuzz_where_int` | Integer WHERE filters: the six comparisons, `IN`, `BETWEEN`, and three terms nested with AND / OR — **result-checked** the same way |
| `fuzz_where_int64` | The same filters on an `int64_t` column — **result-checked** the same way |
| `fuzz_where_double` | The same filters on a `double` and a `float` column — **result-checked** the same way |
| `fuzz_where_bool` | `==`, `!=` and `IN` on a `bool` column (it has no ordering and no `BETWEEN`, #997), and three terms nested with AND / OR — **result-checked** the same way |
| `fuzz_where_optional` | `std::optional<int>` and `std::optional<std::string>` columns: rows with and without NULLs written by INSERT (single, bulk) and UPDATE (single, bulk, `where().update<cols...>()`), then the filters of `fuzz_where_int`, `is_null()`, `is_not_null()`, `==` / `!=` `std::nullopt` and `LIKE` — **result-checked** the same way |
| `fuzz_blob` | `std::vector<uint8_t>` and `std::optional` of one through the same five writes, read back, and the NULL tests (a BLOB column has no comparison, #997) — **result-checked** the same way |
| `fuzz_like_pattern` | LIKE patterns with adversarial input (null bytes, `%`, `_`, quotes, unicode, the pattern length limit) — **result-checked** the same way |
| `fuzz_having` | `having()` on `group_by<key>().count()`, with an int, `std::string`, `double` and `std::optional<int>` key: the filters of `fuzz_where_int`, `LIKE` and the NULL tests, before and after `count()` — **result-checked** the same way |
| `fuzz_aggregate_where` | `count`, `count_distinct`, `sum`, `avg`, `min`, `max` and a chain of five, plain, with `where()`, with a join and with both; the chain per group under a `having()` — **result-checked** the same way |
| `fuzz_group_by_combinations` | Any combination of WHERE, HAVING, LIMIT, OFFSET, ORDER BY (ascending, or descending in the last key) and an INNER or LEFT join on a `group_by()` query, each run twice with other binds — **result-checked** the same way |
| `fuzz_batch_insert` | Batch insert sizes around the SQLite 999-parameter limit |
| `fuzz_connection_string` | Malformed connection strings passed to `DefaultConnection::set()` |
| `fuzz_update` | UPDATE — single object, bulk (`std::span`), `where().update<cols...>()`, `update_all<cols...>()` — **result-checked** the same way |
| `fuzz_delete` | DELETE — single object, bulk (`std::span`, on both sides of one and two 799-key chunks), `where().erase()`, `erase_all()` — **result-checked** the same way |

### How harnesses work

Each harness receives a random byte sequence from libFuzzer and uses it as **runtime parameter values** — the SQL template itself never changes. This is intentional: Storm's compile-time SQL generation cannot produce invalid SQL at runtime, so only the runtime binding layer (parameter values, batch sizes, connection strings) is worth fuzzing.

| Harness | What varies each iteration |
|---------|---------------------------|
| `fuzz_where_string` | Byte 0 → mode (raw bytes, or bytes mapped to an alphabet of wildcards, quotes, both cases, NUL, UTF-8 pieces), the rest → the text every filter is bound to; the seeded names derive from it |
| `fuzz_where_int` | Bytes 0-7 → two `int` values bound to every filter; the next four → the shape and operators of the nested expression; the seeded values derive from the two ints |
| `fuzz_where_int64` | As `fuzz_where_int`, with two `int64_t` values in bytes 0-15 |
| `fuzz_where_double` | Two `double` and two `float` values, each any bit pattern, a special value (NaN, ±infinity, -0.0, the limits) or a small fraction; then the nested expression of each column; the seeded values derive from the four |
| `fuzz_where_bool` | Bytes 0-1 → two `bool` values; the next four → the nested expression; one true and one false row are seeded |
| `fuzz_where_optional` | Two `int` values, the mode byte of `fuzz_where_string` and a text of up to 24 bytes, the number of rows inserted one by one, the rows each UPDATE changes and the rows their new values come from, then the nested expressions |
| `fuzz_blob` | Byte 0 → row count (1-8), byte 1 → how many are inserted one by one, then the rows' blobs (empty, from an alphabet with NUL, or any bytes; up to 48 bytes) and those of each UPDATE |
| `fuzz_like_pattern` | As `fuzz_where_string`, the text being the LIKE pattern; modes 248-255 repeat it up to SQLite's pattern length limit or one byte past it, and seed a name the whole repeated pattern matches |
| `fuzz_having` | Two `int` values, a mode byte and a text of up to 24 bytes, two `double` values, the values of the summed column, then the nested expressions; the group keys derive from the operands |
| `fuzz_aggregate_where` | The operands of `fuzz_having`, then the join type, the nested WHERE over four columns, its term on the joined table and the HAVING |
| `fuzz_group_by_combinations` | Byte 0 → a bitmask of the clauses, byte 1 → the join, byte 2 → the keys, then the operands of `fuzz_having`, the terms and the LIMIT and OFFSET (0-11, `INT_MAX`, or any other `int` from 0 up) |
| `fuzz_batch_insert` | Input **size** (mod 1100) → batch count; byte **values** → row field values; probes around the SQLite 999-param boundary |
| `fuzz_connection_string` | Fuzz bytes → raw connection string passed to `DefaultConnection::set()` |
| `fuzz_update` | Byte 0 → operation, byte 1 → seeded row count (1-8), then the operation's objects / SET-column pack / WHERE expression / prototype, and last the seed rows' values |
| `fuzz_delete` | Byte 0 → operation, byte 1 → bulk span size (0-7, or 799 / 1598 with an offset of -3..+4), then the spare row count, the row that refuses deletion, the name prefix, and the operation's keys or WHERE operands |

In `fuzz_batch_insert` and `fuzz_connection_string` SQL errors are **expected and caught**, and only crashes or sanitizer reports (ASAN/UBSAN) indicate real bugs. The other harnesses also check what the operation *did* — next section.

## Result-checking harnesses (the oracle)

A harness that only checks "no crash" passes a wrong row, a wrong stored value or a lost UPDATE silently. The result-checking harnesses (#120) compare the result against SQLite itself, through the shared helper `fuzz/fuzz_oracle.h`:

- **Two databases per input.** The operation runs through Storm on DB A (the thread's `DefaultConnection`) and as hand-written SQL, with the same bound values, on DB B — a raw `sqlite3` handle whose schema is replayed from DB A's `sqlite_master` (`open_twin`), so the twin's DDL is exactly what Storm emitted.
- **Full dump + diff.** `dump()` reads every user table ordered by its primary key; `first_difference()` compares the two dumps cell by cell (storage class and bytes; column affinity converts some values before they are stored, so e.g. `'1'` written to an INTEGER column is stored as `1` and cannot be told apart). SQLite is the reference for WHERE, collation and NULL semantics — nothing is re-implemented in C++.
- **Writes.** `check_write()` checks one write: both sides agree on success, Storm left no transaction open, and the two dumps are equal.
- **Returned rows.** A read harness compares what the SELECT returned instead of the databases: `check_rows()` sets Storm's objects against the rows of the hand-written SELECT on DB B, cell by cell. `check_returned()` adds that both sides fail together, with the same message.
- **`Where`, `comparison()`, `null_test()`, `combine()`, `nest()`** build a Storm expression and its hand-written SQL side by side.
- **Fresh state per input.** Both databases are rebuilt and reseeded at the start of every input, so a crash file reproduces on its own.
- **`fuzz_fail(...)`** prints the reason and both dumps, then `std::abort()`s. The result-checking harnesses have no `catch (...)` at all (Storm reports errors through `std::expected`, so an escaping exception is itself a finding), and libFuzzer keeps the input as a `crash-*` reproducer.
- **`ByteReader`** decodes the input. `<fuzzer/FuzzedDataProvider.h>` is not installed in the native clang-p2996 toolchain (it lives only in the compiler-rt sources), so the helper carries a tiny reader instead; reads past the end yield zeros, so every input — the empty one too — decodes to a complete operation.
- **`StatementLog`** records the SQL Storm actually executed on DB A (`sqlite3_trace_v2`), and `check_update_set_columns()` requires every UPDATE's SET list to be exactly the expected columns, each once. An UPDATE from which no SET column parses fails too, so a change in Storm's spacing or quoting cannot make the check pass vacuously.

`fuzz_update` checks, for every input:

| Property | How |
|---|---|
| Error agreement | Storm failing while the raw SQL succeeds, or the reverse, is a finding; both failing is fine (the model has `unique` + `max_length<12>` on `name`, so duplicate and over-long names fail on both sides) |
| Rows affected | On success, the `sqlite3_total_changes()` delta of DB A equals DB B's |
| PK unchanged, unmatched rows byte-identical | Implied by the cell-by-cell diff: the twin never writes a key and leaves unmatched rows as seeded, so A must too |
| Empty `where()` refused | `update<cols...>()` with no `where()` must return the refusal error, run no SQL, and leave DB A byte-identical to the seed |
| Exact SET list | Every executed UPDATE assigns exactly the expected columns, each once: the listed pack plus `updated_at` when unlisted, or every non-PK column for a whole-row update (a key in SET, a missing column or a duplicate all fail); a successful non-empty operation must have run an UPDATE |

The WHERE of a conditional update is one term, two terms joined by AND / OR, or three terms nested either way — `(t1 op t2) op t3` and `t1 op (t2 op t3)` — over the six comparison operators, `in`, `between` and `is_null` / `is_not_null`. The twin parenthesises every subexpression, so Storm emitting a nested AND/OR without its parentheses changes the matched rows (AND binds tighter than OR) and is caught; two-term shapes alone could not show it.

**auto_update columns.** Storm stamps an `auto_update` column with `now()` at bind time whenever it writes a row — on the whole-row paths always, and on the column-list paths whether or not the caller lists the column (`bind_conditional_set` in `update.cppm` binds a listed `auto_update` member as `now()` too, not the caller's value). The twin cannot reproduce `now()`, so it writes the sentinel `<now>` there; the comparison accepts on DB A a timestamp between the clock reads before and after the Storm call (taking the earlier and later of the two, since `system_clock` is not monotonic), and — when the operation reads the clock once (a single statement) — the same timestamp on every stamped row. Every other cell is compared exactly.

**Why the SET-list check exists.** Mutant M16 of #937 (`&&` → `||` in `UpdateGrammar::is_unlisted_auto_update`) appends a listed `auto_update` column a second time: `SET value=?, updated_at=?, updated_at=?`. Both placeholders are bound to the same `now()` and SQLite keeps the rightmost assignment, so the stored rows are identical and no row comparison can see the bug on SQLite (PostgreSQL rejects the statement). The exact SET-list check catches it within the first handful of inputs.

`fuzz_delete` checks, for every input:

| Property | How |
|---|---|
| Error agreement | A trigger, copied to the twin with the schema, refuses to delete one fuzz-chosen row, so both sides must fail together |
| Exactly the listed / matched rows are gone | The cell-by-cell diff against one hand-written `DELETE` |
| A chunked erase is atomic | The twin deletes every key with one statement, so a refusal in a later chunk must leave the rows of the earlier chunks in place on DB A |
| No transaction left open | `sqlite3_get_autocommit()` on DB A after the operation |
| Empty `where()` refused | `erase()` with no `where()` must return the refusal error, run no SQL, and leave DB A as seeded |

The chunk size is `EraseGrammar::MAX_CHUNK_ROWS`: `999 * 4 / 5 = 799` keys for a one-column key, 399 for a two-column one. The harness model has a one-column key, so the composite row-value `IN` list is not fuzzed.

The `fuzz_where_*` harnesses and `fuzz_like_pattern` share `fuzz/fuzz_where.h`, and check for every query:

| Property | How |
|---|---|
| Exactly the matching rows are returned | Storm's objects, sorted by primary key, against the hand-written `SELECT ... ORDER BY "id"`: every column of every row, so a missing, extra, repeated or misread row fails |
| Error agreement | `fuzz_like_pattern` crosses `SQLITE_LIMIT_LIKE_PATTERN_LENGTH`, which SQLite reports while stepping: Storm must return the same SQLite error message as the raw SQL, not the rows read so far |

The rows are derived from the operands, because a random number or string matches no unrelated row: numbers at, next to and between the two values, zero and the limits of the type; names equal to the text, cut, one byte longer, one bit apart, in the other case, cut at the first NUL, and with the wildcards expanded. LIKE stays SQLite's own (ASCII case folding, no escape character, a stop at an embedded NUL), so nothing about it is modelled here.
A NaN operand is bound as NULL by SQLite on both sides and matches no row; NaN is never stored, because the column is `NOT NULL`.

`fuzz_where_optional` and `fuzz_blob` check the writes as well: Storm, not raw SQL, inserts and updates the rows of DB A (`open_inserted`, `check_updates`), and `check_write()` runs after every write. That is what tells an empty text or BLOB from NULL (#881), a NULL left over from the previous row, and a BLOB cut at a NUL byte. A `std::nullopt` operand compiles only in `==` and `!=`, where it means `IS NULL` / `IS NOT NULL`; `in(std::nullopt)`, an ordering against it and a `std::optional` operand are compile errors, so they are not fuzzed.

The three aggregate harnesses share `fuzz/fuzz_aggregate.h`, and check for every query:

| Property | How |
|---|---|
| Exactly the right groups and totals | Every key and aggregate, cell by cell, against the hand-written `SELECT`. A row with more or fewer columns than Storm's result type fails too. Without ORDER BY both results are sorted first; with it (always, under a LIMIT or OFFSET) the order must match. SQLite returns groups in ascending key order even without an ORDER BY, so only the descending form in `fuzz_group_by_combinations` can show that Storm lost the clause |
| Binding order | WHERE and HAVING have operands of different types and values, and `fuzz_group_by_combinations` runs each query again with the operands swapped, on the cached statement |
| Column names in a join | The joined table has columns named like the base one's, and the twin qualifies every column, so an unqualified name fails as ambiguous |
| SUM overflow | One input in four sums values near the limits of `int64_t`. Both sides must fail with `integer overflow`. When a single row's `a + b` overflows, SQLite returns a REAL instead, and the twin counts that as the error Storm must report (#1011). Any other error of the raw SQL fails, even if Storm reports the same one |

A HAVING operand is a grouped column, because Storm has no expression for an aggregate (`HAVING COUNT(*) > n`). The twin writes `COALESCE(SUM(x), 0)`, since Storm returns 0 for the SUM of no values, and `CAST(MIN(x) AS REAL)`, since MIN and MAX return `std::optional<double>`. That COALESCE also covers a SUM of +∞ and -∞, which is NULL in SQLite and 0 in Storm.

### Adding a result-checking harness

Include `<sqlite3.h>`, `<cstdio>` and `<cstdlib>` (and `<meta>` for selectors) **before** `import storm; import std;`, then `#include "fuzz_oracle.h"` after them. Per input: decode the operation with `ByteReader`, open DB A with `open_storm_db<Model>()`, then `open_twin(a)`, seed both databases with the same raw SQL (`must_run`), run the Storm operation and its raw twin, then `check_write` (for a SELECT, `check_returned`). A WHERE on `FuzzModel` or `FuzzScalarModel` needs only `open_seeded` and `check_select` from `fuzz_where.h`; `check_numeric` runs every comparison of a numeric column. Another model needs a `Table<Model>` specialization, there or in the harness. `check_refused` covers an operation Storm must refuse. Each harness only chooses the operation and writes its twin.

## Build

```bash
cmake --preset ninja-fuzz

cmake --build --preset ninja-fuzz
```

Binaries are placed in `build/fuzz/fuzz/`.

### Design notes

The fuzz preset compiles **both the storm library and fuzz harnesses** with
`-fsanitize=address,fuzzer-no-link`. Using the same compilation flags for all
targets is required because the sanitizer configuration is recorded in each
BMI/PCM — if the library and harnesses had different flags, clang would refuse
to load the library's precompiled modules in the harness TUs.

Only the **link step** for harnesses uses `-fsanitize=address,fuzzer` (which
pulls in the libFuzzer runtime and replaces `main()`). The storm library
(`libstorm.a`) uses `-fsanitize=address` at link time only.

## Run a Harness

### Quick smoke test (100 iterations)

```bash
./build/fuzz/fuzz/fuzz_where_string     -runs=100
./build/fuzz/fuzz/fuzz_where_int        -runs=100
./build/fuzz/fuzz/fuzz_where_int64      -runs=100
./build/fuzz/fuzz/fuzz_where_double     -runs=100
./build/fuzz/fuzz/fuzz_where_bool       -runs=100
./build/fuzz/fuzz/fuzz_where_optional   -runs=100
./build/fuzz/fuzz/fuzz_blob             -runs=100
./build/fuzz/fuzz/fuzz_like_pattern     -runs=100
./build/fuzz/fuzz/fuzz_having           -runs=100
./build/fuzz/fuzz/fuzz_aggregate_where  -runs=100
./build/fuzz/fuzz/fuzz_group_by_combinations -runs=100
./build/fuzz/fuzz/fuzz_batch_insert     -runs=50
./build/fuzz/fuzz/fuzz_connection_string -runs=100
./build/fuzz/fuzz/fuzz_update            -runs=100
./build/fuzz/fuzz/fuzz_delete            -runs=100
```

### Run all harnesses at once

```bash
mkdir -p corpus/where_string corpus/where_int corpus/where_int64 corpus/where_double corpus/where_bool corpus/where_optional corpus/blob corpus/like_pattern corpus/having corpus/aggregate_where corpus/group_by_combinations corpus/batch_insert corpus/connection_string corpus/update corpus/delete crashes

for harness in fuzz_where_string fuzz_where_int fuzz_where_int64 fuzz_where_double fuzz_where_bool fuzz_where_optional fuzz_blob fuzz_like_pattern fuzz_having fuzz_aggregate_where fuzz_group_by_combinations fuzz_batch_insert fuzz_connection_string fuzz_update fuzz_delete; do
    ./build/fuzz/fuzz/$harness corpus/${harness#fuzz_}/ -artifact_prefix=crashes/ -max_total_time=60
done
```

libFuzzer saves interesting inputs to the per-harness corpus directories automatically. Subsequent runs resume from the saved corpus for faster coverage.

> **Note:** libFuzzer may write binary-named corpus files directly to the working directory in addition to the specified corpus subdirectory. These files are not gitignored by pattern (binary names are unpredictable), so run `git clean -f` from the project root after a fuzz session to remove them. The `corpus/` and `crashes/` directories are gitignored and are not affected.

### Time-bounded fuzzing (recommended for development)

```bash
./build/fuzz/fuzz/fuzz_where_string -max_total_time=60
```

### Corpus-based fuzzing (finds more bugs over time)

```bash
mkdir -p corpus crashes

# Run with corpus directory — libFuzzer saves interesting inputs automatically
./build/fuzz/fuzz/fuzz_where_string corpus/ -artifact_prefix=crashes/ -max_total_time=300
```

On subsequent runs libFuzzer resumes from the saved corpus:

```bash
./build/fuzz/fuzz/fuzz_where_string corpus/ -artifact_prefix=crashes/
```

## Reproduce a Crash

When libFuzzer finds a crash it writes a file like `crash-<sha1hash>`. For a result-checking harness the crash is the oracle's `std::abort()`, and the log above it shows the failed check and both database dumps. Reproduce it with:

```bash
./build/fuzz/fuzz/fuzz_where_string crash-<hash>
```

The ASAN stack trace points directly to the bug:

```
==12345==ERROR: AddressSanitizer: heap-buffer-overflow
    #0 0x... in storm::orm::... storm/src/orm/statements/select.cppm:42
    #1 0x... in LLVMFuzzerTestOneInput fuzz/fuzz_where_string.cpp:38
```

## LeakSanitizer (LSAN)

LSAN is included automatically with ASAN (`-fsanitize=address`) — no extra flags are needed to enable it.

### Per-mutation vs at-exit checks

libFuzzer normally calls `__lsan_do_recoverable_leak_check()` **after every mutation** to catch leaks early. However, it automatically disables per-mutation checks when the target accumulates memory in global state across iterations — for example, a persistent SQLite connection or statement cache that lives for the whole process lifetime. From libFuzzer's perspective that memory looks like a growing leak after each iteration, but it is intentionally retained. libFuzzer backs off to avoid false positives and prints:

```
INFO: libFuzzer disabled leak detection after every mutation.
      Most likely the target function accumulates allocated
      memory in a global state w/o actually leaking it.
```

**LSAN at process exit still runs** and is a genuine check. It fires once after all iterations complete.

`fuzz_batch_insert` always triggers this message because its global DB connection and statement cache hold memory throughout the run. The other harnesses may also trigger it depending on the corpus.

### Why exit-only LSAN is still effective

Any per-insert memory leak accumulates across all iterations and becomes large and obvious at exit. For example, a 100-byte leak per insert × 50,000 runs = ~5 MB reported at shutdown. The only blind spot would be a leak that frees itself before process exit, which is pathological.

### Running LSAN explicitly

```bash
# Run all harnesses with exit-time LSAN using saved corpus (fast — reuses prior coverage)
for harness in fuzz_where_string fuzz_where_int fuzz_where_int64 fuzz_where_double fuzz_where_bool fuzz_where_optional fuzz_blob fuzz_like_pattern fuzz_having fuzz_aggregate_where fuzz_group_by_combinations fuzz_batch_insert fuzz_connection_string fuzz_update fuzz_delete; do
    ASAN_OPTIONS=detect_leaks=1:leak_check_at_exit=1 \
        ./build/fuzz/fuzz/$harness corpus/${harness#fuzz_}/ -runs=50000
done
```

A clean run produces no `LeakSanitizer` output. Any leak prints a stack trace and exits with a non-zero code.

## Interpreting ASAN Output

| Report type | Meaning |
|-------------|---------|
| `heap-buffer-overflow` | Read/write past the end of a heap allocation |
| `stack-buffer-overflow` | Read/write past a stack array |
| `use-after-free` | Access to memory after it was freed |
| `heap-use-after-free` | Same as above, on the heap |
| `SEGV` | Null or wild pointer dereference |

Stack frames show `file:line` for all code compiled with debug info (`-g`). The fuzz preset enables `-g` on all harnesses.

## In CI

The `fuzz` job in `.github/workflows/ci.yml` (#531) configures and builds `ninja-fuzz`, then
smoke-runs every harness for a fixed 2000 inputs (`-runs=2000 -seed=1 -len_control=0`: seconds, the same inputs every run, no corpus kept).
`-len_control=0` allows long inputs from the start. `fuzz_where_double` reads up to 36 bytes, and with libFuzzer's
default fewer than 1% of its 2000 inputs had even 12; with the flag 65% had 32 or more (measured without ASAN). Any
crash, ASAN/LSAN report or timeout fails the job; the per-harness logs and crash inputs are uploaded
as the `fuzz-smoke` artifact. Each harness runs in a scratch working directory of its own, because
`fuzz_connection_string` creates a SQLite file for every input it can open.

It is a smoke test that keeps the harnesses compiling and running, not a fuzz campaign: before it
existed nothing built `fuzz/`, and the harnesses had silently stopped compiling. It runs whenever
the heavy jobs do (`run_heavy`; `fuzz/**` and `cmake/fuzz.cmake` set it via `HAS_FUZZ_CHANGES`),
needs no PostgreSQL, and is gated by `CI gate`.

## Scheduled long run

`.github/workflows/fuzz.yml` (#941) does the actual fuzzing: every Sunday at 04:30 UTC, and on
dispatch (`gh workflow run fuzz.yml -f seconds=600`). It is not part of `CI gate`.

- **Harness list** — read from `fuzz/CMakeLists.txt`, one matrix leg per harness, in parallel.
  A new harness needs no edit to the workflow.
- **Time** — 600 seconds per harness by default. Measured on 2026-12-25 with 120 seconds: the build job took
  1 min 12 s, each harness leg 2.5-2.7 min. At 600 seconds that is about 11 min per leg and about 130 runner
  minutes for the twelve harnesses of that day (computed, not measured), so the run is weekly.
- **Corpus** — each leg restores the newest `fuzz-corpus-<harness>` artifact of its branch, fuzzes,
  drops inputs that add no coverage (`-merge=1`) and saves it again (kept 90 days). The restore step
  logs how many files it got and from which run. A corpus not refreshed for 90 days is gone.
- **Finding** — a crash, leak, timeout or result mismatch fails the leg, uploads the
  `fuzz-finding-<harness>` artifact (log and reproducer) and opens, or comments on, the issue
  `fuzz: long run failed`.

To reproduce, build `ninja-fuzz` and pass the crash file to the harness. To start from the CI corpus:
`gh run download <run-id> --name fuzz-corpus-<harness> --dir corpus/<harness>`.

## Fuzz Targets Are Excluded From ctest

The fuzz harnesses are **not registered with CTest**. They will not appear in `ctest --preset ninja-debug -N` and will not be run by the regular test suite.

## Adding a New Harness

1. Create `fuzz/fuzz_<name>.cpp` following the pattern in existing harnesses:
   - `LLVMFuzzerInitialize` — one-time DB setup
   - `LLVMFuzzerTestOneInput` — exercise one fuzz path; catch all exceptions (or, for a result-checking
     harness, check the result through `fuzz_oracle.h` — see [above](#adding-a-result-checking-harness))
   - Name fields with the `fields::FuzzModel.<member>` selectors declared in `fuzz_models.h`, and
     `#include <meta>` before `import storm; import std;` (the selectors need `std::meta::`)
2. Add `add_fuzz_harness(fuzz_<name>)` to `fuzz/CMakeLists.txt`
3. Add it to the `for harness in ...` list of the `fuzz` job's smoke step in `.github/workflows/ci.yml`
   (`scripts/ci/tests/test_fuzz_job.py` fails until both lists agree). The scheduled run needs no edit
4. Add the file to `KNOWN_UNPARSEABLE` in `scripts/tidy/clang_tidy_skiplist.py`: harnesses have no
   `compile_commands.json` entry, so clang-tidy cannot parse one on its own
5. Document it in the table at the top of this file

## References

- [libFuzzer documentation](https://llvm.org/docs/LibFuzzer.html)
- [AddressSanitizer documentation](https://clang.llvm.org/docs/AddressSanitizer.html)
- [docs/development/SANITIZERS.md](SANITIZERS.md) — ASAN/TSAN flag details for Storm
