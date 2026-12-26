# Compile-Time Analysis

Where Storm's build time actually goes, measured rather than assumed, and what
moves it. All numbers below are measurements on a 4-core dev container
(clang-p2996, `ninja-debug` unless stated), reproducible with the methods in
[Method](#method).

**Summary**: the build is dominated by the ~110 hand-written test TUs, not by
the YAML-driven test corpus. Each test TU used to pay a **~5.8 s fixed floor**
before its first assertion, **entirely frontend** — Backend is 0.03 s. The gtest
PCH removed most of that floor; what survives it is measured in
[After the PCH](#after-the-pch-issue-633).

---

## Where the time goes

Object compiles only, ninja edges deduplicated (a C++ module edge emits both
`.pcm` and `.o` and must be counted once):

| bucket | files | sec | % | avg |
|---|---:|---:|---:|---:|
| hand-written test TUs | 110 | 2558 | **85.2%** | 23.3s |
| storm library modules | 35 | 216 | 7.2% | 6.2s |
| YAML corpus TUs | 4 | 159 | **5.3%** | 39.7s |
| mock test binaries | 6 | 54 | 1.8% | 9.0s |

The `mock test binaries` rows in this file predate #787, which removed the
preloaded libpq mock and its two binaries; later measurements have no such bucket.

Total ≈ **3003 s** of compile CPU. Release is ~32% more expensive again (3954 s)
despite Debug carrying coverage instrumentation — `-O2` over this much template
instantiation costs more than the instrumentation does.

By test directory: `query/` 42.6%, `schema/` 24.3%, `crud/` 19.3%, `yaml/` 6.2%.

That table is the **baseline**, before any of [What was fixed](#what-was-fixed) —
its 23.3 s average per test TU is the pre-PCH figure, when each TU still paid the
5.8 s floor below.

### Re-measured after #634 (2026-09-08)

Everything above is arithmetic from that baseline minus per-change deltas. This
is an actual whole-build measurement of the current tree, so the two can be
compared for *shape* — but **not** subtracted for a saving: it is a different
machine, and the doc's own rule applies (read the deltas within a section, not
absolute seconds across sections).

Method exactly as in [Method](#method), and reproducible with
`scripts/compile_time/ninjalog_stats.py`: `rm -rf build/debug`, configure + build
`ninja-debug` to completion, then

```
scripts/compile_time/ninjalog_stats.py build/debug/.ninja_log
```

which deduplicates on `(start, end, cmdhash)` and counts object compiles only —
the 217 module-scan edges (`.ddi`/`.dd`/`.modmap`, 48 s together) are excluded,
as they are above, and reported separately so the exclusion stays visible.

| bucket | files | sec | % | avg |
|---|---:|---:|---:|---:|
| hand-written test TUs | 110 | 1518 | **73.8%** | 13.8s |
| storm library modules | 70 | 336 | 16.3% | 4.8s |
| YAML corpus TUs | 5 | 104 | 5.1% | 20.9s |
| other (gtest/gmock, std module, tools, deps) | 8 | 52 | 2.5% | 6.5s |
| mock test binaries | 6 | 47 | 2.3% | 7.9s |

Total **2059 s** of object-compile CPU over 199 edges, **397 s wall** (≈5.2x
effective parallelism on 4 cores). Test TUs come out at 110 and mock binaries at
6, both matching the baseline exactly, which is what makes the rows comparable;
the `storm library modules` row deliberately does not — 70 here counts the
synthesized-module BMI edges that the baseline's 35 (`.cppm` files only) leaves
out.

**Host for this measurement** — recorded because the baseline's is not, and the
absolute seconds mean nothing without it:

| | |
|---|---|
| CPU | Intel Xeon @ 2.80 GHz, **4 vCPU** |
| RAM | 16 GB |
| kernel / host OS | Linux 6.18.44-fc-v24, Ubuntu 24.04.4 LTS (sandboxed microVM) |
| disk | virtio `/dev/vda`, ext4 |
| container | `docker/ci/Dockerfile` (Manjaro base) |
| compiler | clang-p2996 21.0.0git, commit `9ffb96e3` |
| cmake / ninja | 4.4.3 / 1.13.2 (default `-j`, i.e. 6 jobs on 4 cores) |
| preset | `ninja-debug` (coverage instrumentation on) |
| tree | commit `27c0f0f` (#634 landed) |

Do **not** read `3003 -> 2059` as a 31% win. The changes in
[What was fixed](#what-was-fixed) sum to roughly -350 to -450 s; the rest of the
gap is hardware. Attributing it properly needs the baseline re-run on this same
host, which has not been done.

## The per-TU floor

This is the **pre-PCH** floor — the measurement that motivated precompiling
gtest. Probe TUs whose entire body is `int p(){return 0;}` (min of 3 runs each,
warm):

| probe | sec | delta |
|---|---:|---|
| empty | 0.0 | — |
| `#include <gtest/gtest.h>` | 2.2 | **+2.2** |
| + `import std;` | 2.4 | +0.2 |
| + `import storm;` | 4.3 | **+2.1** |
| + `test_db_helpers.h` + `shared/models.h` (the pre-#634 umbrella) | 5.8 | **+1.4** |

`-ftime-trace` on a TU containing one `EXPECT_TRUE(true)`: Frontend 6.28 s,
**Backend 0.03 s**. Parsing (`Source`) is 3.09 s of it; the rest is 448 function
and 1197 class instantiations, in a file that instantiates nothing of its own.

Two counter-intuitive results worth keeping:

- **A module import is nearly free until something uses it.** `import std;` and
  `import storm;` in isolation measure 0.0 s — BMI loading is lazy. The 2.1 s
  above appears only *alongside* gtest: the cost is reconciling storm's BMI
  against the textual libc++ declarations gtest drags in, not deserialising the
  BMI as such.
- **Inside storm, the cost is concentrated.** Over the gtest baseline:
  `storm_db_sqlite` +0.0 s, `storm_orm_utilities` +0.2 s,
  `storm_orm_statements_join` +0.8 s, `storm_orm_schema` +1.0 s,
  **`storm_orm_queryset` +1.6 s** — of a +2.1 s total for the umbrella `storm`.

  The second of these is an artefact of the empty probe body and does **not**
  survive re-measurement — see [After the PCH](#after-the-pch-issue-633).

## After the PCH (issue #633)

Numbers in this section are from a **different, faster host** than the rest of
the document (gtest alone: 1.65 s here vs 2.2 s above), so read the deltas, not
the absolute seconds.

Precompiling gtest did not only remove gtest's own share of the floor. It
removed most of `import storm;` with it, which is exactly what the causal story
above predicts — once gtest arrives already serialised, there are no textual
libc++ declarations left to reconcile against:

| probe (body `int p(){return 0;}`) | textual gtest | gtest via PCH |
|---|---:|---:|
| gtest | 1.65 | 0.04 |
| + `import std;` | 1.72 | 0.05 |
| + `import storm;` | 3.10 | 0.29 |
| **cost of `import storm;`** | **+1.38** | **+0.24** |

An empty body understates it, because declarations come out of the PCH lazily
and a probe that never mentions `EXPECT_*` never pulls them. With a body that
uses gtest for real, all three variants via the PCH:

| body | no storm | + `import storm;` | delta |
|---|---:|---:|---:|
| `EXPECT_TRUE(true)` | 0.14 | 0.65 | +0.51 |
| strings + vectors | 0.25 | 0.99 | +0.74 |
| `TYPED_TEST` | 0.23 | 1.02 | +0.79 |
| strings + vectors, textual gtest | 1.82 | 3.31 | +1.49 |

So the surviving cost of `import storm;` is **+0.5 to +0.8 s per TU**, scaling
with how much gtest the TU uses — roughly **55-90 s** over the suite, not the
~230 s that issue #633 was opened against.

### What that residual actually is

`-ftime-trace` on `import storm_orm_queryset;` against a gtest-only baseline,
same body, `-ftime-trace-granularity=0`. Of the +0.63 s:

| bucket | delta |
|---|---:|
| `ParseDeclarationOrFunctionDefinition` | +0.29 |
| `PerformPendingInstantiations` | +0.16 |
| `CodeGen Function` + `DebugType` | +0.18 |
| `InstantiateFunction` + `InstantiateClass` | +0.18 |
| `ReadAST` + `Module Load` + `Load External Specializations` | **+0.06-0.10** |

Reading the BMI is under a sixth of it. The rest is **gtest's own
instantiations getting slower**. The heaviest entries with storm imported are,
in order, `testing::internal::CmpHelperEQ`, `EqHelper::Compare`,
`PrintToString`, `UniversalPrint`, and `std::__can_be_converted_to_string_view` /
`std::is_convertible` — gtest and libc++ templates. **No storm declaration
appears anywhere in the top instantiations.**

The mechanism, then, is not that storm is expensive to load. It is that storm's
declarations join the lookup set, and every later template instantiation in the
TU pays for the larger set. That single fact predicts every other result here:
the cost tracks gtest usage rather than storm usage; `storm_orm_queryset`'s own
body costs ~0; putting `import storm;` in the PCH makes things *worse*; and
narrowing what a module exports cannot help, because the cost is in the set
existing, not in what is reachable through it.

It also scales with the size of the declaration set added, not merely with the
act of importing — leaf modules are genuinely free. Over a gtest-only baseline
of 0.24 s, with a real gtest body:

| import | sec | delta |
|---|---:|---:|
| `storm_db_concept`, `storm_db_sqlite`, `storm_orm_generator`, `storm_orm_transaction` | 0.25-0.27 | ~0.00 |
| `storm_orm_where`, `storm_orm_fields`, `storm_orm_statements_orderby` | 0.35-0.41 | +0.10-0.16 |
| `storm_orm_statements_base` | 0.49 | +0.25 |
| `storm_orm_statements_select` | 0.59 | +0.35 |
| **queryset's own imports, without `storm_orm_queryset`** | **0.91** | **+0.67** |
| `storm_orm_queryset` | 0.88 | +0.64 |
| `storm` (umbrella) | 0.95 | +0.71 |

The decisive row is the second-to-last: importing everything
`storm_orm_queryset` imports, but *not* `storm_orm_queryset` itself, costs the
same as importing it. Its own content contributes nothing measurable. The
umbrella adds only +0.07 s on top of it, so even a perfectly narrowed umbrella
is worth ~8 s over the suite.

## What one average TU is made of

[The per-TU floor](#the-per-tu-floor) and [After the PCH](#after-the-pch-issue-633) measure
probes — TUs with a synthetic body. This section measures a **real** one by ablating it and
recompiling: `tests/crud/test_conditional_update.cpp`, 449 lines, 34 `TYPED_TEST` blocks, picked
for its shape rather than its size — one `TYPED_TEST` suite over both backends, a fixture with
three models, and bodies that are query chains and assertions and nothing else, which is what
most of the 110 hand-written test TUs are. It is deliberately NOT picked by comparing its 11.48 s
against the 13.8 s per-TU mean in [Re-measured after #634](#re-measured-after-634-2026-09-08):
that mean is of per-edge **wall** times from a `-j6`-on-4-cores build, and this section's seconds
are serial, uncontended, min-of-3 replays. The two are not the same quantity. The run used
`scripts/tu_ablation.py`, since removed (it is in git history, before the commit that deleted
it); each column below is internally consistent, so read a column against
itself and never against another section's seconds.

| step | A: sec | A: Δ | B: sec | B: Δ | what the step adds |
|---|---:|---:|---:|---:|---|
| `n=0` — every test block deleted | 2.07 | — | 2.00 | — | includes, the gtest PCH, `import storm;`, models + `fields::` proxies |
| `trivial1-1model` — one block, body `EXPECT_TRUE(true)`, fixture on one model | 5.58 | +3.51 | 5.32 | +3.32 | gtest's typed-test registration and `StormTestFixture<Person>`'s table machinery, ×2 backends |
| `trivial1` — same, fixture on the file's three models | 6.74 | +1.16 | 5.89 | +0.57 | `ensure_tables` for `Message` and `TimestampedRecord`, ×2 |
| `full` — all 34 blocks | 11.48 | **+4.74** | 10.62 | **+4.73** | the bodies: 22 distinct WHERE shapes, 8 `update<>` packs, 117 assertions |

Two independent sessions, A and B, because one is not enough — see
[the measurement mistake](#the-measurement-mistake-this-cost-worth-not-repeating) this section
paid for. **Read the three-way split, which both sessions agree on, and not the individual
seconds:**

| layer | A | B |
|---|---:|---:|
| entering the TU | 2.07 (18%) | 2.00 (19%) |
| fixture + typed-test registration | 4.67 (41%) | 3.89 (37%) |
| the test bodies | 4.74 (41%) | 4.73 (45%) |

**The bodies are ~41-45% of the TU and the fixture is another ~37-41%.** Neither dominates,
which is why "the tests are slow" has no single fix — and the entry cost that the probe sections
above measure is the smallest of the three. `-ftime-trace` agrees on the middle layer: under the
first block's `TypeParameterizedTest` (3.12 s on the PG side) sits `TestFactoryImpl::CreateTest`
(2.82 s), then `StormTestFixture::on_setup` (1.39 s), then `storm::test::ensure_tables` (1.38 s).

What does NOT reproduce is the fixture's per-model slope: the same two extra models cost 1.16 s in
A and 0.57 s in B. Treat an extra fixture model as **~0.3-0.6 s**, and do not quote a point value.

Two further ablations say the bodies are not reachable either. Both keep every assertion and
every query shape, changing only how they are spelled:

| variant | A: Δ | B: Δ | reading |
|---|---:|---:|---|
| `merge` — all 34 bodies concatenated into ONE block, each in its own scope | −0.57 (−5.0%) | −0.17 (−1.6%) | a `TYPED_TEST` block's wrapper is nearly free |
| `sink` — every `EXPECT_*`/`ASSERT_*` replaced by a variadic no-op that still instantiates its arguments | −0.61 (−5.3%) | −0.11 (−1.0%) | so is gtest's comparison and printing machinery |
| `merge+sink` | −1.48 (−12.9%) | −0.58 (−5.5%) | **more** than additive in both sessions |

These deltas are the ones that move most between sessions — a factor of 3 — so the honest reading
is their **ceiling**, not their value: together the two levers are worth **at most ~13%, and
possibly ~5%**. The rest of the ~4.7 s is the distinct query shapes themselves — the six
comparison operators, `IN`/`BETWEEN`/`LIKE`/`== null`, the `AND`/`OR` combinations the testing
checklist requires. Cutting them is the same trade as
[dropping the second backend](#dropping-the-second-backend-from-typed_test), and gets the same
answer: the coverage is cheap. So the only levers inside a test file cost either failure
granularity (one merged block reports one failure) or diagnostic quality (a no-op assertion prints
nothing), for a single-digit percentage. Neither is worth taking.

### The fixture-model audit — measured, and empty

~0.3-0.6 s per extra fixture model looks like free money: a fixture naming a model no test uses
pays it for nothing. Audited across all 116 `tests/**/*.cpp` files (the 110 above is the
`ninjalog_stats.py` bucket, which excludes the mock-binary TUs) — every `StormTestFixture<...>`
model list
against the rest of its own file — and there are **two** candidates, one of them false. `Course`
in `tests/query/test_many_to_many_modifiers.cpp` is never named again but is the m2m target of
`Student`, so its table must exist. The one real leftover is `Message` in
`tests/query/test_setop.cpp:17`. That is one model's worth across the whole tree. Recorded so
nobody re-runs the audit expecting more.

### Inside the fixture layer — and why its biggest item cannot be moved

[The decomposition above](#what-one-average-tu-is-made-of) leaves the fixture and typed-test
registration as ~37-41% of a TU, its largest unexplored layer. A ladder of hand-written probe TUs
splits it — each rung adds exactly one thing over the previous, and each is compiled by replaying a
real TU's command, the same method as `scripts/compile_time/compile_time_probe.py`. The rungs are minimal TUs, so
read the deltas and not the totals; the ladder itself was ad-hoc and is not shipped, since the table
below says exactly what each rung contains:

| rung | Δ | what it adds |
|---|---:|---|
| a plain `TEST_F` over `::testing::Test` | +0.08-0.13 | gtest having a fixture at all |
| the same made `TYPED_TEST` over `DatabaseTypes` | +0.17-0.23 | **gtest's typed-test machinery, both backends** |
| a fixture touching only `QuerySet<Person, Conn>` statics | +0.67-0.75 | `set_`/`clear_default_connection`, ×2 |
| `pg_schema_init` + `rollback_test_txn` | **+1.07** | the PG isolation helpers in `tests/test_db_helpers.h` |
| `ensure_tables<Conn, Person>` | +0.85-1.14 | storm's `SchemaStatement` DDL generator, ×2 |
| two more models in the fixture | +0.30-0.45 | the per-model slope |

**gtest is ~10% of the layer, not its bulk** — the typed-test registration that the trace makes look
dominant (`TypeParameterizedTest` 3.12 s) is dominant only because everything else nests *inside*
it. The single most expensive item is `tests/test_db_helpers.h`'s six `std::format` calls: swapping
them for concatenation in the probe took that rung from +1.07 to +0.22, so **`std::format`
instantiation alone was 0.85 s per TU** — more than storm's own DDL generator — for setup that runs
once per process.

That looked like ~85 s over the suite for a test-only, coverage-neutral change. It is not
available:

- **Moving the six calls into a separately-compiled TU does not build.** Neither does replacing
  them with concatenation, nor keeping only one that formats an `int`. All three fail the same way:
  `definition with same mangled name '_ZNSt3__17vformat…' as another definition`, in *other* TUs
  (`test_upsert.cpp`, `test_select_large.cpp`, …). The header's textual `<format>` and the imported
  `std` module each define those specializations, and it is the header's own `std::format` calls —
  instantiated early, in the global module — that make them merge. Remove the instantiations and
  the two definitions collide.
- **Keeping exactly one call that formats a `std::string` does build**, which locates the
  requirement precisely: `format<std::string&>` is the specialization the reconciliation needs. But
  it saves nothing measurable — three interleaved rounds give −0.17 s and −0.08 s on two TUs, with
  the baseline side spreading wider than that. The cost is the *specialization*, not the number of
  call sites, so keeping one keeps the bill.

So the 0.85 s is real and load-bearing at once. It is a compiler-interaction cost
([COMPILER_ISSUES.md](../compiler/COMPILER_ISSUES.md) territory, and the same `<format>` fragility
[the PCH attempt hit](#import-storm-inside-the-pch--a-regression-not-a-win-633)), not a test-code
cost, and it moves only if the textual/modular `std` reconciliation stops needing a witness.

**The probe said otherwise, and the probe was wrong.** The concatenation rung compiled fine as a
standalone probe because a minimal TU never instantiates `CollatedField` — the `where.cppm`
`std::format` call whose merge the header was silently underwriting. A probe establishes a cost; it
cannot establish that a change is *possible*. Build the tree before believing a probe's saving.

## The YAML corpus is not the problem

It registers **494 of the suite's 3093 tests (16%) for 5.3% of compile time**.
Inside the heaviest of its four TUs (36.5 s), `-ftime-trace` splits as: template
instantiation ~55%, codegen ~20%, and the consteval JSON parsing that the corpus
is often blamed for — `EvaluateAsConstantExpr` 1.6 s + `EvaluateAsInitializer`
2.8 s — **~5-8%**.

Per registered test the corpus costs 0.32 s against ~0.98 s for hand-written
tests, but that comparison is confounded: hand-written TUs pay the fixed floor
110 times and test structurally heavier things. The honest statement is that the
whole question is bounded by ~160 s in either direction, so **compile time is not
a good reason to keep or drop the corpus**.

Note that the cost driver is the number of *distinct compile-time queries*, not
the corpus format. Hand-porting the same cases pays the same instantiation.

---

## What was tried and rejected

Each of these looked promising and was killed by measurement.

### ccache — safe, but the BMIs are not byte-reproducible

Measured twice, with opposite conclusions. The second measurement (ccache
**4.14**, issue #630) supersedes the first, which is kept below only to say why
it was wrong. The ccache version the first round used was not recorded, but the
difference is methodological, not a version difference — see there.

Test TUs cache beautifully: 8.8 s → **0.13 s**, 100% cacheable, direct hit.
`.cppm` compiles are 100% uncacheable (`unsupported_source_language:
c++-module`) and fall through at no cost, so the 85% of build time that lives
in the ~110 test TUs is the part in play. Two preconditions:

- `CCACHE_SLOPPINESS=pch_defines,time_macros` is **mandatory** — without it the
  gtest PCH makes every test TU uncacheable (`Result:
  could_not_use_precompiled_header`), reported as a flat 0% cacheable with no
  other explanation.
- The launcher must not reach `.cppm` compiles expecting hits; it costs nothing
  but never returns any.

**ccache 4.14 is module-aware and safe here.** Its log shows `Hashing module
file …bmi` for every BMI in CMake's `.modmap`, so a rebuilt module interface
changes the cache key. The `#embed` corpus is covered too, by a different
route: direct mode misses on those 4 TUs (`direct_cache_miss`) and ccache falls
back to running the preprocessor, whose output carries the embedded bytes
(`preprocessed_cache_hit`). Mutating `unified_cases_select.json` correctly
produced a miss.

**What kills it is that BMIs are not byte-reproducible.** Two back-to-back
`--precompile` runs of the same untouched `src/storm.cppm` differ in content
*and in size* (14,933,024 vs 14,933,008 bytes; the first difference is a
~20-byte signature region at offset 11860). `-Xclang -fno-pch-timestamp` does
not help. Because ccache hashes the BMI bytes, **every BMI rebuild permanently
invalidates every downstream test-TU entry**. On 5 test TUs:

| scenario | hits | wall |
|---|---:|---:|
| objects deleted, BMIs untouched | 5/5 | 125 ms |
| `touch` 2 module sources (content identical), BMIs rebuilt | 0/5 | 30.7 s |
| same churn again | 0/5 | 29.9 s |
| objects deleted, BMIs untouched again | 5/5 | 152 ms |

So hits occur exactly while the BMIs on disk are unchanged, which excludes
every workflow that motivates a compiler cache: `rm -rf build`, a fresh
worktree (which the branching rules mandate per branch, and which also moves
the source paths), a CI run in a fresh container, and any branch switch
touching `src/`. What remains is a branch flip or `git stash pop` touching
**only** `tests/` — real, but narrow. Not wired in.

The upstream dependency worth watching is **clang BMI reproducibility**, not
ccache's module support. Any compiler cache that hashes BMIs inherits this;
one that does not hash them is unsafe. `sccache` was not measured.

#### The superseded first round

The earlier round concluded "ccache does not hash the BMIs a TU imports" from
this observation — editing `src/orm/queryset.cppm` and recompiling a test TU
through ccache returns a HIT with a byte-identical object:

```
before editing the module : md5=7a7510190425  hits=1
after  editing the module : md5=7a7510190425  hits=2
```

That reproduces on 4.14, and is **not** a stale hit. It only appears when the
TU's command line is replayed directly, without letting ninja rebuild the BMI
first — and against an unchanged BMI on disk, that object is exactly what a
cacheless clang would produce. Driven through ninja, the BMI is rebuilt before
its dependents and ccache misses (row 2 of the table above). The `#embed` half
of that finding is likewise obsolete, per the preprocessed-mode fallback above.

### UNITY_BUILD — mutually exclusive with module scanning

CMake **silently** disables `UNITY_BUILD` whenever `CXX_SCAN_FOR_MODULES` is ON,
with no warning:

```
CMAKE_CXX_SCAN_FOR_MODULES=OFF -> "Unity" edges in build.ninja: 4
CMAKE_CXX_SCAN_FOR_MODULES=ON  -> "Unity" edges in build.ninja: 0
```

Scanning cannot be turned off for these TUs, because a TU with `import std;` and
`CXX_SCAN_FOR_MODULES OFF` fails with `fatal error: module 'std' not found` — no
module map is generated for it.

### `extern template` — no effect on time

It works mechanically (object 10.9 MB → 10.2 MB, symbols 8404 → 7736) but does
not move compile time, because it suppresses codegen and codegen is 0.03 s of the
floor. An early "-47%" reading was a cold-cache artifact of the first compile in
a session; with warm caches and min-of-3 the effect is zero or slightly negative.

### `std::visit` over `ExpressionVariant` — swapped for a `switch`, no reproducible effect

`ExpressionVariant` has **28 alternatives** (27 before `InExpression<bool>`, #625), and `bind_params_direct` is templated on the
statement type, so libc++'s `__make_fmatrix` / `__visit_alt` tower is rebuilt once per backend in
every TU that runs a WHERE. Self-time attributable to that machinery in the TU above (containment
stack over `-ftime-trace`, 20219 events) is **0.77 s of 11.48 s — 6.7%**, which projected to
~100 s over the suite: bigger than anything in [What was fixed](#what-was-fixed) except the PCH,
library-side rather than test-side, and free of any coverage trade. It was worth trying.

Replaced both visit sites with one `visit_expression` helper — a `switch` over `index()` with 27
explicit cases and a `static_assert` on `variant_size_v` as the guard against an alternative being
added without its case. It is correct (3093 tests, 3092 passed and the 1 skip is the pre-existing
PG `COLLATE NOCASE` one) and runtime-neutral: Release A/B on `Storm/WHERE/.*`, 5 interleaved
rounds of 12 repetitions, cv 1.4-2.6%, worst delta **+0.23%** — an order of magnitude under the
noise, as expected since a switch over `index()` lowers to the same jump table.

**But the compile-time win does not reproduce.** Three interleaved rounds, rebuilding and
re-measuring each side (medians):

| TU | `std::visit` | `switch` | Δ |
|---|---:|---:|---:|
| `crud/test_conditional_update.cpp` | 10.95 | 11.25 | **+0.30 (+2.7%)** |
| `query/test_where.cpp` | 10.42 | 10.04 | **−0.38 (−3.6%)** |

Opposite signs, and the within-side spread (10.96-11.30 against 10.64-11.00) is the size of the
between-side gap. The mechanism is visible in libc++: `std::get_if<N>` reaches its alternative
through `__get_alt<N>` recursing down the union tail, so the change trades one template tower for
another of about the same cost. The 0.77 s is a real *label* for the work; it is not removed by
changing how the dispatch is spelled. Reverted.

What this does not close: the 0.77 s scales with the **number of alternatives**, and 27 is a
choice — `ComparisonExpr<T>`, `BetweenExpr<T>` and `InExpression<T>` contribute one alternative
per value type. Nesting the value variant inside a single node type would make the outer variant
~5-wide. Unmeasured, and a much larger refactor (every node's `to_sql`/`bind_impl`), so it is a
hypothesis, not a plan.

#### The measurement mistake this cost, worth not repeating

The first, uncontrolled reading of this change was **11.48 s → 10.70 s (−6.8%)**, matching the
trace's 0.77 s almost exactly — which is precisely what made it convincing. It was an artifact:
the two runs sat on opposite sides of a BMI rebuild, and the doc's own warm-up rule
([Method](#method)) does not cover a cold *rebuilt* BMI. The tell was in the same table and was
missed: `n=0` moved too (2.07 → 1.94), and a variant with no test blocks at all cannot be sped up
by a change inside a WHERE visitor. **Any single before/after spanning a library edit is
worthless here; interleave rebuild-and-measure rounds and read medians per side**, exactly as
`/benchmark` requires for runtime. Same trap, different resource — see the `extern template`
entry above, whose "-47%" died the same way.

### `import storm;` inside the PCH — a regression, not a win (#633)

The obvious follow-up to precompiling gtest is to precompile the storm import
alongside it, paying the reconciliation once instead of ~110 times. It is
mechanically possible and measurably worse.

CMake does not scan the PCH source for module imports — its
`compile_commands.json` entry carries no `@...modmap` — so the PCH build fails
outright with `fatal error: module 'std' not found`. Appending a real test TU's
modmap by hand gets it to build, and then:

| PCH contents | PCH build | TU (strings) | TU (`TYPED_TEST`) |
|---|---:|---:|---:|
| gtest only (shipping) | 2.15 | **1.00** | **1.01** |
| gtest, then `import storm;` | 8.07 | 1.27 | 1.31 |
| `import storm;`, then gtest | **compile error** | — | — |

Every TU gets **0.27-0.30 s slower**, which follows directly from the mechanism
above: the import does not amortise, it enlarges the lookup set that the PCH's
own contents are then resolved against. Importing storm *before* gtest does not
compile at all — the same textual-libc++-versus-module clash that already forces
four groups of files onto `SKIP_PRECOMPILE_HEADERS` in `tests/CMakeLists.txt`.

Folding the other lever's headers in fails the same way: a PCH of gtest +
`import storm;` + `test_db_helpers.h` + `test_models.h` dies on
`test_db_helpers.h`'s global-module forward declaration of
`storm::db::sqlite::Connection` (`declaration of 'Connection' in the global
module follows declaration in module storm_db_sqlite`). Dropping storm and
precompiling `test_db_helpers.h` alone — the half that needs no storm import —
breaks 3 of 4 sampled TUs inside libc++'s `<format>`
(`call to implicitly-deleted default constructor of 'formatter<...>'`), and the
one TU that still compiles is +0.08 s. So the ~150 s `test_db_helpers.h` lever
is **not** reachable by extending the PCH.

### Narrowing `storm_orm_queryset`'s exports (#633)

Issue #633's second proposed direction. There is nothing to narrow: importing
`storm_orm_queryset`'s dependency list *without* `storm_orm_queryset` costs
+0.67 s against +0.64 s for the module itself. The facade's own content is free;
the cost is the transitive surface a QuerySet consumer needs regardless.

### Tests importing submodules instead of the umbrella (#633)

Issue #633's first proposed direction. It works and it is small.

Of the ~110 test TUs, **9** import `storm` without needing
`storm_orm_queryset` — every other TU reaches `storm::QuerySet` through
`tests/test_models.h`'s fixtures. Three of the nine cannot be converted anyway:
`schema/test_valid_foreign_key_concept.cpp` and `query/test_fields_selector.cpp`
spell `primary`, and `schema/test_dialect_concepts.cpp` calls
`storm::begin` — names that exist only in the umbrella (`primary` is
#442's top-level re-export; converting would mean reverting those tests to
`storm::meta::`).

The remaining six, replayed with their own commands from
`compile_commands.json`:

| TU | `import storm;` | submodules | delta |
|---|---:|---:|---:|
| `schema/test_stitch_key.cpp` | 1.47 | 0.45 | −1.02 |
| `schema/test_valid_field_info_concept.cpp` | 0.96 | 0.37 | −0.60 |
| `schema/test_bindable_concept.cpp` | 3.27 | 1.90 | −1.37 |
| `db/test_statement_move.cpp` | 0.84 | 0.21 | −0.63 |
| `db/test_cache_invalidation.cpp` | 2.44 | 1.21 | −1.23 |
| `db/test_sqlite_tuning.cpp` | 4.98 | 2.94 | −2.04 |
| **total** | **13.97** | **7.08** | **−6.89** |

−6.9 s of ~3000 s (0.2%), in exchange for six test files naming internal module
names. Not adopted. `errors/test_error_construction.cpp` and
`yaml/test_init_dataset_size.cpp` already import submodules directly, so the
option remains open per-file if a TU ever needs it.

### Dropping the second backend from `TYPED_TEST`

Every `TYPED_TEST` over `DatabaseTypes` instantiates its body twice, once per
backend, which looks like an obvious 2x. It is not: measured by compiling real
TUs as-is, then again with `DatabaseTypes` narrowed to SQLite alone (bodies
untouched, min of 3, ccache off).

| TU | 2 backends | 1 backend | delta |
|---|---:|---:|---:|
| `schema/test_types.cpp` | 20.45 | 16.53 | **−19.2%** |
| `query/test_distinct.cpp` | 17.11 | 15.00 | −12.3% |
| `crud/test_conditional_update.cpp` | 13.75 | 11.57 | −15.8% |
| `query/test_sql_verify.cpp` | 12.10 | 10.52 | −13.1% |
| `query/test_collate.cpp` (control) | 12.10 | 12.21 | +0.9% |
| **total** | **75.51** | **65.83** | **−12.8%** |

`test_collate.cpp` is the control: it declares `SqliteTypes`, not
`DatabaseTypes`, so the edit could not reach it. Its +0.9% is the noise floor,
which puts the other four comfortably in signal.

So the second backend costs **~13%**, not ~50% — the two instantiations share
most of their work. Over the 2558 s the hand-written test TUs cost, that is
~330 s of a ~3000 s build (~11%): the largest single lever measured so far, and
the only one still available at that size.

**Not adopted, and not recommended.** It buys ~11% by deleting the PostgreSQL
half of the suite's coverage — the thing cross-backend tests exist for, and
which CLAUDE.md requires for exactly the failure class (SQLite and PG disagree
about what is an error) that composite-PK and FK work keeps hitting. Recorded
here so the trade is known and nobody has to re-measure it: the coverage is
cheap, at 13% of test compile time.

### Replacing GoogleTest — poor return

The ceiling is gtest's 2.2 s, but any framework includes standard headers
textually, so the +2.1 s storm/libc++ reconciliation stays regardless. That
ceiling is available from a PCH instead, without rewriting 3093 tests.

### Computing `col_def_buffer` once and passing it as an NTTP — half the win (#682)

The first fix for the per-column re-evaluation [below](#exact-size-create-table-buffer-682):
evaluate `col_def_buffer<D>()` once in the table builder and pass it to
`build_column_def` as a template argument. It removes the 0.66 s template-argument
hotspot and halves `arr`, but leaves every function instantiation in place
(16270 → 16270), costs a new 0.16 s `col_buf` initializer, and keeps both the
per-column buffer copy and the hand-maintained sizers. Superseded by writing columns
straight into one buffer sized by the writer itself, which is cheaper on every
counter and deletes code instead of adding a parameter.

### A per-field reflection cache in `SchemaStatement` — more work, not less (#670)

The hypothesis: `SchemaStatement` asks the same questions of each field several
times over (`identifier_of`, `dealias`, `find_fk_primary_key` in the column
builder, the FK-clause sizer, the CREATE TABLE sizer and the index builder), so
answer them once into a `static constexpr std::array<FieldMeta, N>` and read that
everywhere. Measured as an ablation against the
[lazy CREATE TABLE change](#lazy-per-dialect-create-table-sql-670) it shipped
beside, same host, deterministic event counts:

| TU | lazy only | lazy + `FieldMeta` |
|---|---:|---:|
| `test_orm_schema.cpp` — InstantiateFunction / EvaluateAsConstantExpr | 3387 / 17733 | 3415 / 17872 |
| `test_referential_integrity.cpp` — same | 3942 / 17413 | 3975 / 17611 |

It **adds** ~30 function instantiations and ~140-200 constant evaluations per TU
and moved no wall time. The cache is itself a `static constexpr` member, so it is
built eagerly for every instantiated `SchemaStatement<T>` — whether or not that
TU ever generates DDL — and each repeated query it replaced was already cheap,
memoised reflection. Dropped.

---

## What was fixed

| change | effect |
|---|---|
| removed dead `create_table_sql` globals from `tests/test_models.h` (referenced by nothing, but forced full consteval schema generation in all 89 including TUs) | −0.7 s/TU ≈ **−62 s** |
| `#embed` corpora declared as real build inputs (`OBJECT_DEPENDS`) | correctness |
| precompiled `<gtest/gtest.h>` for `storm_tests` | −2.15 s/TU ≈ **−220 s** (understated — see below) |
| `run_clang_tidy.py --diff` no longer reports a crashed clang-tidy as a clean pass | correctness |
| split `shared/models.h` + `tests/test_models.h` so a TU pulls only the models and helpers it uses (#634) | −0.67 s/TU ≈ **−64 s** |
| `SchemaStatement::create_table_sql<D>()` builds only the dialect a TU asks for (#670) | −8% function instantiations in a mostly-single-dialect schema TU, 0 in one using both; wall time below the noise floor — see [below](#lazy-per-dialect-create-table-sql-670) |
| CREATE TABLE written straight into one exact-size buffer, measured by the writer itself (#682) | slowest TU `test_ddl_execution_audit.cpp` 13.10 → 10.33 s (−21%, median of 3 alternated rounds), −16.8% function instantiations; ~−6% instantiations in a light schema TU — see [below](#exact-size-create-table-buffer-682) |

≈ **−344 s of ~3000 s (−11%)** — a sum of per-change deltas, not a measured
total. For an actual whole-build number on the current tree (with the host it
was taken on, which this baseline lacks), see
[Re-measured after #634](#re-measured-after-634-2026-09-08).

The gtest PCH row understates what it bought. It was measured as the removal of
gtest's own share of the floor, but it also took most of `import storm;` with it
— +1.38 s per TU down to +0.24-0.79 s, roughly another 100 s — because the
reconciliation it removes is between storm's BMI and gtest's *textual* libc++
declarations. See [After the PCH](#after-the-pch-issue-633).

### Test TUs compiled in groups (#1031)

A hand-written test TU pays a fixed ~2.2-2.8 s (PCH load, `import storm;`, fixtures, the first
model instantiation) however few tests it holds. The test TUs of `tests/crud`, `tests/query`, `tests/schema`,
`tests/db` and `tests/errors` can compile in groups: a generated TU `#include`s up to `STORM_TEST_GROUP_SIZE`
member `.cpp` files, with the textual includes that precede each member's first `import` hoisted to the top
(`scripts/group_test_sources.py`). The `_pg`/`_sqlite` split halves stay one TU each, since their `#pragma once`
body header would drop one half's tests in a shared TU.

Grouping is **off by default** (`STORM_TEST_GROUP_SIZE=0`). CI sets 8 on the jobs that build and run
`storm_tests`, except the PG 14 leg ([TESTING.md](../testing/TESTING.md#grouped-test-sources-1031)). It
trades a faster clean build for a slower one-file edit: a group recompiles all of its members when one of them changes.

Measured on WSL2 (32 cores, 14 GB), debug preset, median of 3 runs per arm, size 0 against size 8:

| clean `storm_tests` build | size 0 | size 8 |
|---|---:|---:|
| wall | 74.9 s | 60.6 s |
| user CPU | 1089 s | 714 s |
| peak RSS of the largest process | 2.9 GB | 2.2 GB |

| rebuild after touching one file | size 0 | size 8 |
|---|---:|---:|
| small group | ~15.7 s | ~21 s |
| heaviest group | ~14.7 s | ~27.6 s |

The slower one-file rebuild is why grouping stays off locally.

In CI (two attempts of run 51014952542 on PR #1037, December 2026, Build step against the median of 10 earlier
successful runs) the grouped jobs together took 17% and 19% less, about 7-8 runner-minutes per run. The figure
depends on which runs make the baseline, so read it as roughly a fifth. Per-job figures are noise: they moved by
tens of percent between runs of the same commit, and ungrouped control jobs moved between -15% and +10%. The
longest jobs, release and `clang-tidy` at about 8-10 minutes, did not get reliably shorter, and `clang-tidy` has
to stay ungrouped, so the wait for a PR is practically unchanged.

The tables after this paragraph are earlier M1 measurements, from when only `tests/crud` was grouped. They are
kept for the method and are not comparable with the WSL2 figures above.

M1, crud only. Objects only, serial (`-j1`), each size a fresh reconfigure with every crud `.cpp` touched,
edges summed from `.ninja_log`, one run each:

| group size | objects | sum of edges | longest edge |
|---|---:|---:|---:|
| 0 (off) | 27 | 76.7 s | 4.5 s |
| 4 | 12 | 48.9 s | 7.3 s |
| 8 | 9 | 41.6 s | 8.2 s |
| 12 | 8 | 38.8 s | 10.5 s |
| all 21 in one | 7 | 35.5 s | 16.4 s |

Size 8 saves about 46% of the crud compile CPU (76.7 s to 41.6 s), about 85% of the largest saving
measured (35.5 s with all 21 in one). The cost is the one-file edit: it rebuilds one group in about
8 s rather than one file in about 4.5 s.

M1, crud only. Clean `storm_tests` build (`cmake --build --target clean`, then the storm_tests target), default
`-j`, one run each:

| group size | real | user | sys |
|---|---:|---:|---:|
| 0 | 136.9 s | 756.7 s | 50.9 s |
| 8 | 137.8 s | 735.5 s | 50.6 s |

The clean build did not get faster in wall time, and the user-CPU drop (about 21 s, -3%) is smaller
than the serial replay predicts (about 35 s of crud CPU). Crud is 27 of the 164 `storm_tests` TUs at size 0
(146 at size 8), and the build averaged about 5.3 cores busy (user time over real time), so a 35 s CPU saving is
about 4-7 s of wall time at most. One run per arm cannot resolve a difference that small, so the
clean-build delta is "no measurable change" here, not a verified speedup. Superseded by the WSL2 measurement above, which groups all five test directories and does show a wall-clock change.

### Splitting `shared/models.h` per model (#634) — rejected on probes, adopted on measurement

Issue #634's proposal: every test TU parses 12 models and generates 49
field-selector proxies to use one, so give each model its own header. Measured
after the gtest PCH landed, on the same host as
[After the PCH](#after-the-pch-issue-633). Baseline **B** is
`gtest(PCH) + import storm; + import std; + test_db_helpers.h`; probes add a
generated header carrying the first N model structs and their `fields::` blocks.

The header block is genuinely expensive — more so than #634 measured, because the
PCH shrank everything around it:

| probe (empty body) | sec | Δ over B |
|---|---:|---:|
| A — without `test_db_helpers.h` | 0.40 | — |
| **B** — baseline | 0.49 | +0.09 |
| B + 1 model, no `fields::` proxy | 1.10 | +0.65 |
| B + 11 models, no proxies | 1.48 | +1.03 |
| **B + 1 model + its proxy** | **2.09** | **+1.64** |
| B + 3 models + 3 proxies | 2.11 | +1.66 |
| B + 5 models + 5 proxies | 2.42 | +1.97 |
| B + 7 models + 6 proxies | 2.54 | +2.09 |
| **B + 11 models + 6 proxies** | **2.59** | **+2.14** |
| B + full `shared/models.h` (12 + seed arrays) | 2.69 | +2.20 |
| B + full `test_models.h` (+ helpers, fixture) | 3.19 | +2.70 |

**The cost is an intercept, not a slope.** The first model and its first proxy
cost +1.64 s; the other ten models and five proxies together cost +0.50 s, about
0.05 s each. Split finer: the first annotated struct is +0.65 s, the first
`define_aggregate` + `FieldRef`/`Field` proxy is +0.99 s, each subsequent struct
~0.04 s, each subsequent proxy ~0.02 s. The seed arrays (`PEOPLE_25`,
`MESSAGES_8`) are +0.06 s — not worth moving.

Since every test TU needs at least one model, a per-model split cannot touch the
intercept. It can only recover the slope, and only for TUs that need one model.

> **Update (#796): the intercept figures above are stale.** The +0.65 s / +0.99 s
> (B + 1 model + proxy: +1.64 s) predate #670 / #682 / #686 / #694. Re-measured on
> `develop` at 20d3971 — replaying the real compile command of
> `tests/crud/test_conditional_update.cpp` on empty-body probes, `-ftime-trace`,
> min of 3, serial, `ninja-debug`, macOS arm64 — entering the reflection machinery
> costs **+0.11 s**, not ~1.6 s. The table above is kept as history.
>
> | probe (empty body) | sec | Δ |
> |---|---:|---:|
> | baseline: gtest (PCH) + `import storm;` + `import std;` | 0.43 | — |
> | + plain `Person` struct (no annotations) | 0.44 | +0.01 |
> | + `primary`/`unique`/`indexed` annotations | 0.45 | +0.01 |
> | + `storm_indexes` tuple | 0.45 | +0.00 |
> | + `fields::Person` proxy (`define_aggregate`) | 0.54 | +0.09 |
> | real `shared/models/person.h` | 0.53 | +0.11 |
>
> What is still paid is first *use*, not declaration (Δ vs `person.h`):
>
> | body added on top of `person.h` | sec | Δ |
> |---|---:|---:|
> | `QuerySet<Person>().where().order_by().limit().select()` | 1.63 | +1.10 |
> | `count().execute()` | 2.13 | +1.60 |
> | `SchemaStatement<Person>::create_table_if_not_exists` | 1.81 | +1.28 |
> | all three | 2.87 | +2.34 |
>
> The three alone sum to +3.98 s but cost +2.34 s together, so roughly 1-1.6 s is a
> shared fixed cost of the first statement instantiation for a model.
> `-ftime-trace` shows no single hotspot: `BasicQuerySet<Person,…>` 0.18 s,
> `BasicSelectStatement<Person,…>` 0.16 s, constant evaluation 0.11 s, then many
> instantiations of ≤0.06 s.
>
> **Caveats.** Different host from the numbers above — read the delta, not the
> absolute seconds. Empty-body probes, one model, one backend; min-of-3 with
> ~0.05-0.1 s noise. **Which change closed the gap was not bisected**;
> #670/#682/#686/#694 are the likely candidates, nothing more.
>
> **Inconclusive, not a recommendation:** per-TU `-g` costs 12-21% of compile time in
> a serial replay (2.81 s `-g` → 2.48 `-g1`/`-gline-tables-only` → 2.22 `-g0`;
> coverage flags ≈ 0), but a full cold `storm_tests` build did not show it — 183 s
> (`-g`), 183 s (`-gline-tables-only`), 218 s (`-g` again); the 19% run-to-run
> spread exceeds the effect.

**With a real body it recovers even less.** The probes above have trivial bodies;
a real TU calls `QuerySet<Person>` and `fields::Person`, which instantiates the
same machinery the intercept pays for. Same probes, body one `where().order_by()
.limit().select()` plus a `count().execute()`:

| probe (real body) | sec |
|---|---:|
| 1 model | 6.55 |
| 11 models | 6.88 |
| full `shared/models.h` | 7.15 |
| full `test_models.h` | 6.87 |

**~0.3-0.6 s on a ~6.9 s TU**, and note that full `test_models.h` measured
*below* full `shared/models.h` despite being a strict superset — the noise floor
at this magnitude is ~0.3 s, the same size as the effect. Extrapolated over the
89 including TUs that projects roughly **30 s of a ~3000 s build (~1%)**, against
#634's estimate of ~150 s.

The mechanism is the same one [After the PCH](#after-the-pch-issue-633) found for
`import storm;`: the cost is *entering* the reflection machinery, not the volume
pulled through it. `test_db_helpers.h`, which #634's title names alongside the
models, is +0.09 s and was never the problem.

#### What the probes missed, and why the split shipped anyway

Those probes vary only the *model* content, so they answer "how much do the
other eleven models cost" and not "how much does the umbrella cost". Two things
the split removes are outside what they varied:

Counts used below, since the earlier text says 89: **82 files** named
`test_models.h` at HEAD (81 TUs plus the umbrella's own usage example), and
**97 compilation units** reached `shared/models.h` through their include
closure — the extra 15 arrive via shared body headers. 97 is the denominator
for the extrapolation.

- **The helper block.** `make_record`/`make_updated_record`/`is_original_record`
  and `populate_join_test_data` are used by 2 and 2 TUs respectively, but every
  TU parsed them. The probe table above prices helpers+fixture together at
  +0.50 s and never separates them; the fixture is what almost every TU actually
  wanted.
- **TUs that need no shared model at all.** 14 of the 97 declare their own
  models and used the umbrella purely for `StormTestFixture`.

Measured A/B on the real tree rather than on probes — same host, same BMIs, the
split stashed and unstashed between runs, min of 3 after a warm-up, ccache off:

| TU | shared models it needs | before | after | Δ |
|---|---|---:|---:|---:|
| `db/test_pool.cpp` | Person | 7.02 | 5.64 | **−1.38** |
| `schema/test_ddl_execution_audit.cpp` | all 11 | 38.77 | 37.47 | **−1.30** |
| `crud/test_select.cpp` | Person | 11.45 | 10.31 | −1.14 |
| `schema/test_max_length.cpp` | none | 8.07 | 7.11 | −0.96 |
| `schema/test_types.cpp` | 7 | 23.90 | 23.14 | −0.76 |
| `schema/test_short_annotations.cpp` | none | 6.22 | 5.66 | −0.56 |
| `query/test_many_to_many_sqlite.cpp` | none | 10.99 | 10.64 | −0.35 |
| `query/test_where_temporal.cpp` | ExtendedTypes | 13.52 | 13.26 | −0.26 |
| `query/test_where.cpp` | 3 + seed array | 14.61 | 14.68 | +0.07 |

The decisive row is `test_ddl_execution_audit.cpp`. It needs *every* model, so
the per-model split cannot help it, and it still gained 1.30 s — that is the
helper block alone. **The intercept finding stands; it was just not the whole
cost.** Adopted on that basis, not on the per-model slope.

That row was measured with the audit TU on per-model includes. It **ships on the
umbrella instead**, deliberately: it is the only TU that wants every model, and
making it the umbrellas' one consumer is what keeps `test_models.h` and
`shared/models.h` compiled at all — a header nothing includes is never parsed and
rots silently. So its 1.30 s is given back on purpose, and the shipped saving is
the other eight rows:

mean **−0.67 s/TU**, median −0.66, 7 of 8 negative — ≈ **−64 s** over the 96
remaining TUs. Still about 2x what the probes projected, and the same magnitude
as the `create_table_sql` removal already in [What was fixed](#what-was-fixed).

### The schema module under `-ftime-trace` (#670)

Captured with `scripts/compile_time/time_trace.py` (see [Method](#method)) at granularity 0,
baseline develop `b199413`. **Different host from the rest of this document**:
native macOS arm64, 8 cores, `ninja-debug` (coverage flags included), and
another worktree's build shared the machine for part of the session (load
average up to 77) — so wall times below are best-of-3 and still wander by
several seconds between rounds. The event **counts** are deterministic and are
what the conclusions rest on.

**The BMI itself** (`src/orm/schema.cppm`, traced as its `--precompile` job):
3.4 s on the quietest round, of which **`WriteAST` — serializing the BMI — is
~70% (2.3 s)** and the whole frontend ~1.0 s (`ParseClass` 907 events / 0.43 s,
the largest single one `SchemaStatement` itself at ~0.3-0.9 s;
`InstantiateFunction` 201 events, almost all libc++ `vector<string>` /
`set<string>` machinery; constant evaluation 6697 events / 0.01 s). Nothing in
the module's own body is reflection-expensive: `SchemaStatement<T>` is a template
and is not instantiated until a consumer names a model. The change below leaves
every one of these counts identical, as it should.

**The consumers** are where schema cost lands. In `tests/schema/test_orm_schema.cpp`
(12 models, mostly SQLite DDL), top-level events naming `SchemaStatement` add up
to ~1.9 s of a ~7 s TU. The trace showed why: the largest of them was the
**class** instantiation — `SchemaStatement<Person>` 2.7 s — and inside it the
`EvaluateAsInitializer` of `sqlite_create_table_sql_array_` **and**
`pg_create_table_sql_array_`, for every model, in every TU.

#### Lazy per-dialect CREATE TABLE SQL (#670)

Those two arrays were `static constexpr` data members, and Clang instantiates a
`static constexpr` member's initializer together with its class. So any TU that
instantiated `SchemaStatement<T>` for any reason — `create_index_sql<T>()`,
`create_table_sql<T>()` for one dialect — paid the full consteval CREATE TABLE
build for **both** dialects. They are now a function-local `static constexpr`
inside `create_table_sql<D>()`, generated only for the dialect a TU asks for.
DDL text is unchanged (same `build_create_table_sql<D>()`; the suite's exact-DDL
assertions pass on both backends).

| TU | InstantiateFunction | EvaluateAsConstantExpr | best-of-3 wall, median of 3 rounds |
|---|---:|---:|---:|
| `test_orm_schema.cpp` before | 3683 | 18710 | 6.98 s |
| `test_orm_schema.cpp` after | **3387 (−8.0%)** | **17733 (−5.2%)** | 6.50 s |
| `test_referential_integrity.cpp` before | 3978 | 17557 | 8.32 s |
| `test_referential_integrity.cpp` after | 3942 (−0.9%) | 17413 (−0.8%) | 7.81 s |
| `test_types.cpp` before / after | 7216 / 7216 | 42314 / 42314 | — |

Same-load single traces of `test_orm_schema.cpp` show where it went:
`SchemaStatement<Person>` class instantiation **2.72 s → 1.02 s**, `<Task>`
1.13 → 0.33 s, `<Message>` 1.08 → 0.35 s, and the `*_create_table_sql_array_`
initializers gone from the class-instantiation path entirely.

**What it is worth is bounded by how many dialects a TU uses.** A `TYPED_TEST`
over both backends asks for both, and `test_types.cpp` gets nothing — its counts
are identical. The saving is real only where a model is instantiated but one
dialect (or no CREATE TABLE at all) is used. The wall-time column moves the
right way on both TUs that changed, by ~0.5 s, but this session's noise was
larger than that — and the "after" wall times come from a separate block of rounds
(the shipped code built as an ablation tree), not interleaved with the "before"
ones — so read it as consistent with the counts rather than as a measured number — per the [Method](#method) rule, a whole-build A/B on a quiet
host is what would turn it into seconds.

**Trade-off:** the consteval guards inside `build_create_table_sql<D>()` (the PG-only `has_pinned_bigint_pk` cross-check, the sizer-overflow `std::unreachable()` backstops — one exact-length check since [#682](#exact-size-create-table-buffer-682)) now fire per dialect, only in a TU that requests that dialect's DDL for a model — not for both on every instantiation.

#### Exact-size CREATE TABLE buffer (#682)

`tests/schema/test_ddl_execution_audit.cpp` is the slowest TU in the tree: ~61
models × 2 dialects through `TYPED_TEST`, so ~122 `build_create_table_sql<D>()`
evaluations. Traced at granularity 0 (same host and method as #670 above), the
`arr` initializer in `create_table_sql<D>()` was 1.08 s over 122 evaluations, and
a further **0.66 s / 416 events** sat on one line: `build_column_def<Index, D>`
declared its buffer as `ConstexprString<col_def_buffer<D>()>`. A consteval call in
a template argument is **not memoised** — it is re-evaluated for every column
instantiation, and the #361 backstop `col.len >= col_def_buffer<D>() - 1` ran it
once more per column inside `arr`. `col_def_buffer` loops every field
(`identifier_of`) and folds `max_composite_fk_columns_len`, so the DDL build was
O(fields²) per model per dialect.

Three steps, each measured (deterministic counts, `test_ddl_execution_audit.cpp`):

| variant | InstantiateFunction | EvaluateAsConstantExpr | EvaluateAsRValue | `arr` |
|---|---:|---:|---:|---:|
| baseline (develop `82e7cfd`) | 16270 | 84303 | 66908 | 1.08 s |
| `col_def_buffer` computed once, passed as an NTTP | 16270 | 84009 | 66908 | 0.59 s (+0.16 s `col_buf`) |
| columns appended straight into the table buffer (hand sizers kept) | 15352 | 79782 | 60813 | 0.39 s |
| **+ buffer sized by running the writer against `ClauseSizer` (shipped)** | **13539 (−16.8%)** | **72521 (−14.0%)** | **55206 (−17.5%)** | 0.29 s |

What shipped is the last row. Each column is written straight into the CREATE
TABLE sink (`append_column_def<Index, D>(sql)`) — no per-column `ConstexprString`,
whose by-value copy into the table SQL was itself a measurable share of `arr` —
and the whole statement is sized by running the **same writer** against
`detail::ClauseSizer` (since #727 `utilities::LengthCounter`) first, the technique `build_junction_sql` already used
(#504). That made the hand-maintained sizers dead, and they were deleted:
`col_def_buffer`, `column_size_budget`/`ColumnSizeBudget`, `calculate_column_defs_size`,
`calculate_create_table_sql_size`, `fk_references_len`/`max_fk_references_len`,
`max_default_clause_len`/`max_max_length_clause_len`, and the composite-FK
column/constraint size helpers — about 300 lines whose only job was to predict
text the writer then emitted, and which #361, #412, #413, #493, #504 and #506 each
had to widen by hand when a clause grew. The buffer is now exact (it used to carry
`XL_BUFFER` = 100 bytes of slack per table), and the backstop becomes
`sql.len != size - 1` → `std::unreachable()`: if the sink and `ConstexprString`
ever counted differently the build fails rather than truncating.

Wall time, best-of-3 per round, three rounds alternated A/B/A/B/A/B with a BMI
rebuild before each (per [Method](#method)):

| TU | baseline rounds | shipped rounds | median Δ |
|---|---|---|---:|
| `test_ddl_execution_audit.cpp` | 13.04 / 13.10 / 13.43 s | 10.33 / 10.24 / 10.56 s | **−2.77 s (−21%)** |
| `test_orm_schema.cpp` (12 models, mostly one dialect) | 4.47 / 4.30 / 4.57 s | 4.99 / 4.18 / 4.25 s | −0.21 s, within noise |

The second TU's counts move the same way (InstantiateFunction 3404 → 3198, −6.1%;
EvaluateAsConstantExpr 18164 → 17231, −5.1%), but that is below its wall-time noise
floor. The saving scales with columns × dialects actually generated, so the
heavy DDL TU is where it shows. DDL text is unchanged — the writer's append
sequence is the same, only the buffer it lands in moved — and the suite's
exact-DDL assertions pass on both backends.

**What is left in the DDL path is not worth chasing.** After the change the
largest DDL events are `arr` (0.29 s / 122) and the exact sizing pass (~0.12 s /
122); everything above them in the trace is per-model concept checking (below)
and gtest. The class-scope `index_sql_strings_` is still built eagerly per model
(#670's lesson) but was not on this TU's top list.

**Follow-up, done in #686:** `count_primary_key_flavours<T>()` (`model_concepts.cppm`)
was evaluated twice per model — once by `ModelPrimaryKeyValid`, once by
`ModelPrimaryKeyPartLimit`. See [the #686 entry](#primary-key-counts-evaluated-once-per-model-686).

### Memoised reflection lookups (#694)

After #682 the DDL text was no longer the cost. A bottom-up micro-lab (one generated
TU per primitive, swept over N, slope fitted; Apple M1, clang-p2996 Release, no
assertions) priced what the remaining per-model work is made of:

| primitive | cost |
|---|---:|
| trivial template instantiation | ~10 µs |
| `-O0` codegen, one function | ~70 µs |
| consteval: one loop step / one `constexpr` call | ~2 µs / ~11 µs |
| `std::meta::nonstatic_data_members_of(^^T, …)` | ~1.3 ms + ~75 µs per field, **every call** |
| `std::meta::annotations_of(member)` | ~0.4 ms, every call |
| the same member list read back from a variable template | ~1.7 µs |

Stock Apple clang 17 runs the consteval calibration at the same speed, so this is
clang's tree-walking evaluator, not the toolchain build. The two `<meta>` queries are
not compiler builtins: they are libc++ code run by that evaluator (`members_of` builds a
`std::vector`, then copies and filters it twice). The rule that matters: **a consteval
call is never memoised; a template instantiation is.**

Measured against the real BMIs with generated models, instantiating `SchemaStatement<M>`
(concepts + `BaseStatement` statics) cost **~56 ms + ~4.5 ms per field**, and both
dialects' `CREATE TABLE` text only ~30 ms more. That per-model work re-derives the same
answers over and over: 26 call sites run `nonstatic_data_members_of(^^T)` for the same
`T`, and every flag predicate re-runs `annotations_of` — `is_primary_member` alone is up
to four calls per field, looped by every model concept.

The fix memoises both, in variable templates that hold **plain values**:

- **The member list:** `data_members_of_v<T>` (in `storm_orm_field_attr`) is a
  `std::array<std::meta::info, N>` built once per `T`. The 26 `^^T` scans read it. The
  `Entity` concept's structural `requires` probe stays a raw call.
- **The annotation answers:** `has_annotation_type<Tag>`, `fk_annotation_type_of`,
  `max_length_of` and `annotation_type_specializing` (in `relation_meta`) each store their
  *answer* (`bool` / `std::optional<info>` / `std::optional<std::size_t>`) per member, in a
  variable template. A predicate's `member` is not a constant expression, so it reaches
  that template through `memoised<R>` in the leaf module `storm_orm_reflection_cache`,
  which is `extract<R>(substitute(var_template, args))`.

Wall time, best-of-3 per round, three rounds alternated develop/branch, same host:

| TU | develop rounds | #694 rounds | median Δ |
|---|---|---|---:|
| `test_ddl_execution_audit.cpp` | 16.37 / 15.30 / 15.36 s | 11.31 / 11.48 / 11.34 s | **−26.2%** |
| `test_orm_schema.cpp` | 6.02 / 5.99 / 6.00 s | 5.74 / 5.74 / 5.74 s | −4.3% |
| `query/test_distinct.cpp` | 10.10 / 10.12 / 10.09 s | 9.87 / 9.88 / 9.97 s | −2.2% |

The absolute seconds are higher than #682's 10.3 s because the host was loaded; the
rounds do not overlap. Of the −26.2%, the annotation answers alone are −16.5% and the
member list adds the rest.

Two variants were measured and dropped:

| variant | DDL TU | why dropped |
|---|---:|---|
| one per-member list of annotation types, shared by every predicate | −25.3% | worse: the answers are already memoised per (tag, member), so a shared list saves only each tag's first scan, and it costs a second `annotations_of` (one to size the array, one to fill it) |
| `ConstexprString::append` as one `std::char_traits<char>::copy` instead of a per-char loop | −26.6% | noise: 4.3x faster per append in isolation (322 → 75 µs for 23 chars), but the DDL writes too few characters for it to show |

**Memoise values, never `define_static_array` storage.** The first version stored both
lists as `std::span`s into `define_static_array` storage. It passed every test and broke
`storm_bench` (Release): `storm_benchmark_*` instantiate the statements for
`storm::benchmark::User` inside their BMI, and an importer reading that span back gets
"initializer of `data_members_of_v<User>` is not a constant expression". No `tests/` TU
had that shape, a model instantiated inside a module and then used from an importer, so
`tests/schema/test_bmi_fk_module.cppm` + `test_reflection_cache_bmi.cpp` now are that
shape. Against the span version that pair does not compile (clang-p2996 crashes); a
`std::array` or a scalar crosses the BMI like any `static constexpr` value.

Three things worth knowing before reading a trace of this change:

- **Event counts go the wrong way.** `EvaluateAsConstantExpr` rises on the DDL TU, because
  every `substitute` lookup is an evaluation of its own. Each is far cheaper than the
  `annotations_of` it replaces, so here the count is not a cost proxy, unlike #670/#682,
  where it was.
- **What no cache removes:** the first reflection query on a fresh class costs ~4.5 ms
  once per class (measured in Storm's module context), and the `SchemaStatement<M>`
  class-body instantiation itself is ~13 ms per model.
- **#262 and the BMI.** A member list or memoised answer built inside a module BMI is now
  reused by its importers, so member reflections do cross a BMI on this path. The BMI
  regression test above queries annotations (FK, `max_length`) through that path and
  passes; it is the test to extend if #262 resurfaces.

### Primary-key counts evaluated once per model (#686)

`ModelPrimaryKeyValid` and `ModelPrimaryKeyPartLimit` both sit on `BaseStatement<T>`'s
constraint list and each called `count_primary_key_flavours<T>()`. Clang does not
memoise consteval calls, so the member scan ran twice per model in every TU that
instantiates a statement. Both concepts now read
`primary_key_counts_v<T>`, an `inline constexpr` variable template — instantiated once
per `T`, on first use, so it stays lazy (it is a namespace-scope variable template, not
the class-scope static of #670).

Deterministic `-ftime-trace` event counts (`scripts/compile_time/time_trace.py`, one run each):

| TU | `EvaluateAsConstantExpr` | `EvaluateAsInitializer` |
|---|---:|---:|
| `test_ddl_execution_audit.cpp` (61 models) | 136202 → 126542 (−9660) | 21777 → 21838 (+61) |
| `test_distinct.cpp` (2 models) | 56356 → 55860 (−496) | 5841 → 5843 (+2) |

The removed evaluations are ~158 per model on the audit TU. The `EvaluateAsInitializer`
increase is the one new variable-template initializer per model.

**Wall time: within noise.** Three alternated before/after rounds, each the best of 3
`-ftime-trace` replays (a rebuild of the library between sides):

| TU | before | after | median Δ |
|---|---|---|---:|
| `test_ddl_execution_audit.cpp` | 7.706 / 7.878 / 7.827 s | 7.716 / 7.729 / 7.758 s | −0.10 s (−1.3%) |
| `test_distinct.cpp` | 6.856 / 6.941 / 6.971 s | 6.964 / 6.947 / 6.881 s | +0.006 s |

The audit TU's −0.10 s is about what 61 removed member scans predict (~1% of the
compile), but it is the same size as the spread between the "before" rounds (0.17 s), so
it is not a claimed win. `test_distinct.cpp` has too few models to show anything. An
earlier attempt at these rounds was discarded: it ran under heavy outside load and the
same unchanged build timed 13.3 s then 30.6 s.

Concept names and logic are unchanged; the one visible difference is that a failing
`ModelPrimaryKeyPartLimit` now prints `primary_key_counts_v<T>.columns <= …` as its
constraint text (no test matches on it). The full suite passes (3129 passed, 1
self-skipped).

### Cheaper column and index name checks (#1110)

`ModelColumnNamesUnique` (#918) and `ModelIndexNamesValid` (#1026) run once per model in every TU
that uses it. Both rendered every name into a `std::vector<std::string>` and sorted it. Now:

- **Columns:** `column_name_parts` / `composite_fk_column_name_parts` (`field_attr.cppm`) return the
  pieces of a name, and the DDL writers render those same pieces. A plain lowercase identifier is
  compared in place; only an FK column or a name with an uppercase letter is rendered. The
  check no longer instantiates its own function template per member. FK models take the same path.
- **Indexes:** the members with an automatic index are collected in one scan. With fewer than two
  indexes nothing can collide, so no name is built. `needs_auto_index` asks for the primary key last.

Cost added per model, in ms: (TU with 17 generated models - TU with 1) / 16, best of 5 per round, median
of 3 rounds with develop `fe2412b9` and the change interleaved. WSL2, debug with coverage, no other
busy process. FKs replace plain `int`/`std::string` fields; the FK targets are in both TUs, so they
are not counted.

| Instantiated per model | fields | FKs | before | after | delta |
|---|---:|---|---:|---:|---:|
| `SchemaStatement<M>` class | 3 | none | 25.9 | 25.8 | 0% |
|  | 12 | none | 55.9 | 48.7 | -13% |
|  | 12 | 1 | 60.7 | 50.4 | -17% |
|  | 12 | 3 | 67.2 | 58.5 | -13% |
|  | 12 | 1 composite | 61.9 | 51.4 | -17% |
|  | 12 | 2 composite | 63.8 | 54.2 | -15% |
|  | 40 | none | 153.1 | 114.4 | -25% |
| + SQLite table and index SQL | 3 | none | 39.0 | 37.8 | -3% |
|  | 12 | none | 110.3 | 98.3 | -11% |
|  | 12 | 3 | 136.2 | 125.5 | -8% |
| only `ModelColumnNamesUnique<M>` | 12 | none | 19.7 | 10.1 | -48% |
|  | 12 | 3 | 18.9 | 10.2 | -46% |
| only `ModelIndexNamesValid<M>` | 12 | none | 12.8 | 6.7 | -48% |
|  | 12 | 3 | 19.5 | 15.1 | -22% |

The percentages are shares of the per-model cost in that row, **not** of a TU or of a build; the build
time was not measured. The rows with one check alone also pay for the model's first annotation lookups,
which the class shares with its other checks, so they do not add up to the class rows. With 3 fields the
rounds of the two trees overlap, so no gain is established there.

A model with two or more indexes (three FKs above) still renders its index names, so it gains less there.

Two things that did not work:

- **Counting the indexes first, then collecting them.** Slower than the code it replaced (15.0 and
  17.8 ms against 13.1 ms, 12 fields, no FK, one round): the annotation lookups are the cost, and a
  second scan repeats them.
- **Comparing the columns pair by pair, without a sort.** About as fast at 12 fields, but the 201
  columns of `WideInsertRow` hit the constexpr step limit and the model stopped compiling. The sorted
  version raises that limit: 800 columns with 5-byte names compile, where 400 failed before.

The verdicts are unchanged: 2400 random models (case, 63-byte cut, `_id`, composite, nullable and const FKs,
relation containers, declared indexes) got the same answer from both concepts on both trees, 845 of them
rejected for columns and 998 for indexes.

### Two correctness bugs found along the way

**`#embed` is invisible to the dependency scanner.** Clang does not list an
embedded file in the depfile, so ninja recorded no edge from the consuming object
to the JSON (`ninja -t deps` showed none). Editing a `tests/test_cases/*.yaml`
regenerated the JSON and left the objects stale — the suite kept running the
previous corpus, green. The benchmark corpus had the identical bug.

**A crashed clang-tidy read as success.** `--diff` counted only `": error:"` and
`": warning:"` lines, and a SIGSEGV prints neither. `--full` already treated an
unexpected crash as failure; `--diff` did not.

### A build-state trap worth recognising

If a build is interrupted (Ctrl-C, OOM kill, a killed CI job), ninja's
`.ninja_deps` can be left truncated. Every subsequent build then prints

```
ninja: warning: premature end of file; recovering
```

and rebuilds the whole `import storm;` dependency graph despite unchanged
sources — indistinguishable from "compilation is just slow". `ninja -t recompact`
followed by **one build that runs to completion uninterrupted** restores true
incremental behaviour (verified: the next build was `no work to do`, 0 s).

---

### One shared `<meta>` module (#756)

A textual `#include <meta>` in a module's global fragment makes that module's BMI carry its own
copy of the `<meta>` declarations. 32 of 45 modules did, and the size gives it away: those BMIs
were 10.7 MB at the very least (a 35-line module included), median 12.9 MB, against a median
0.4 MB for the 13 modules without it. Every TU that imports them loads and merges all those copies.

`src/storm_std_meta.cppm` now holds the one textual include and re-exports the ~20 `std::meta` names
the tree uses; the other modules `import storm_std_meta;`. `compile_time_probe.py --body real`,
`--counts 1,11 --runs 5`, develop and the branch interleaved, two rounds each, debug preset:

| Probe | develop | #756 |
|---|---|---|
| 1 model + `fields::` proxies | 3.35 / 3.34 s | 1.61 / 1.61 s |
| 11 models + `fields::` proxies | 3.62 / 3.63 s | 1.84 / 1.84 s |
| full `test_models.h` | 3.78 / 3.77 s | 1.93 / 1.92 s |
| `.pcm` total under `CMakeFiles/storm.dir` | 475 MB | 127 MB |

About −52% per TU, repeatable to 0.01 s. The per-model increments (+0.23 s for 11 models, +0.31 s for
the full header, against +0.27 and +0.43 on develop) barely moved, so the saving is the fixed
import cost, not the model cost. Debug only; release and the Python build compile and pass but
were not timed. The probe's two "structs only" rows report FAILED on develop and on the branch alike.

Side effects worth knowing: the bare `^^std::optional` does not reflect through `import std;` (a
using-declarator), so such reflections go through a concrete specialization instead of a textual
include of the std header, which would put its declarations back into the BMI; and clang-tidy
needs `STORM_CLANG_TIDY` to include `<meta>` textually in the modules it crashes on (see
COMPILER_ISSUES.md, Finding A). `-fmodules-reduced-bmi`,
tried separately on develop, took the full-header TU from 2.49 to 2.16 s (its own same-session baseline, a faster
machine state than the table above), but only with the `std` module built without it; it was not
combined with this change.

### One shared `plf_hive` module (#1032)

The same shape as #756, one header later: `#include <plf_hive/plf_hive.h>` sat in the global fragment of
five modules (`queryset`, `select`, `setop`, `aggregate`, `distinct`), so each of their BMIs carried its own
copy of `plf::hive` and of the libc++ headers it pulls. `src/storm_plf_hive.cppm` now holds the one textual
include in `src/`, and `import storm;` re-exports `plf::hive`, so the tests and benchmark modules dropped
theirs too (`anchors_raw.cpp`, which imports no Storm module, keeps it).

Measured on WSL2 (32 cores, 14 GB), debug preset, `STORM_TEST_GROUP_SIZE=0` in both trees, develop `000129e0`
and the change interleaved, no other compiler running. `.pcm` total under `CMakeFiles/storm.dir`: 115 MB -> 65 MB.

Per TU, the real compile command replayed, median of 5:

| TU | develop | #1032 | delta |
|---|---:|---:|---:|
| `query/test_where.cpp` | 4.001 s | 3.809 s | -5% |
| `query/test_values.cpp` (also dropped its own include) | 4.520 s | 4.180 s | -8% |
| `crud/test_select.cpp` | 2.920 s | 2.785 s | -5% |
| `schema/test_orm_schema.cpp` | 3.362 s | 3.190 s | -5% |
| `query/test_distinct.cpp` (also dropped its own include) | 6.382 s | 6.194 s | -3% |

That is 0.135 to 0.340 s per TU. The spread (max - min) within an arm was 0.04 to 0.26 s, with one outlier
arm at 0.46 s (`test_where.cpp` on develop).

Clean `storm_tests` build (`clean`, then the `storm_tests` target) at `-j 3`, median of 3:

| | develop | #1032 | delta |
|---|---:|---:|---:|
| wall | 238.2 s | 225.8 s | -5.2% |
| user CPU | 617.8 s | 580.5 s | -6.0% |

Every run of the change was faster than every develop run (wall 224.9-230.1 s against 235.3-241.2 s). `-j 3`
is not the default job count, so the wall figure does not carry over to a wider build. Release build
time was not measured.

### No `std::format` in modules or shared test headers

A cumulative probe ladder (the exact command of `tests/query/test_where.cpp`, gtest PCH, min of 4)
put the first real query at +1.1 s over a TU that only declares the model:

| rung | sec | step |
|---|---:|---:|
| `import storm;` + gtest + `person.h`, small gtest body | 0.59 | |
| + `QuerySet<Person> qs;` | 1.27 | +0.68 |
| + `.where(...)` | 1.67 | +0.40 |
| + `.order_by().limit().select()` | 1.69 | +0.02 |

Almost none of it is constant evaluation (+0.13 s for the whole query). It is code generation:
`-ftime-trace` counts 2161 more `CodeGen Function` events, each then run through the backend and
given debug info. Two groups account for nearly all of them:

- **~470 functions of `std::format` machinery (~0.45 s).** The bare `QuerySet<Person>` declaration
  reached one `std::println` — the abort message in `DefaultConnection::get()` — and that alone
  instantiated the formatting stack (float formatting and Unicode tables included) in the importing
  TU. A probe with nothing but `std::format("{}", 1)` costs the same 0.47 s.
- **676 `std::variant` functions (~0.40 s)** for `ExpressionVariant`, on the first `where()` — the
  per-alternative cost already recorded [above](#stdvisit-over-expressionvariant--swapped-for-a-switch-no-reproducible-effect).

Removing the `println` alone changed only the probe: real TUs still generated the stack, first from
the `std::format` calls that build clause text in `where.cppm` / `value_bind.cppm` /
`statements/base.cppm`, and — once those were gone — from `tests/test_db_helpers.h`, which 99 test
files include. Only with **every** reachable call removed does a TU stop paying:

| TU | before | `src/` format-free | + test headers format-free | format fns |
|---|---:|---:|---:|---:|
| probe: full query | 1.69 | 1.22 | 1.21 | 459 → 0 |
| `test_where.cpp` | 5.33 | 5.20 | 4.96 | 558 → 0 |
| `test_ddl_execution_audit.cpp` | 9.69 | 9.76 | 9.26 | 473 → 0 |
| `test_aggregate.cpp` (formats in its own body) | 5.72 | 5.58 | 5.53 | still present |
| `test_distinct.cpp` (formats in its own body) | 7.90 | 7.86 | 7.74 | still present |

Seconds are min of 4, same HEAD; an unchanged tree re-measured within 0.3 s on the real TUs, so
only the two format-free rows are a claimed win (−0.37 s and −0.43 s, 4-7%). The function counts
are deterministic. After the change 92 of 126 test objects contain no formatting code (`nm`); the
other 34 call `std::format` in their own `.cpp`, where it costs only that TU. Projected over the 92
that is ~35 s of CPU per clean build — an estimate; no clean-build A/B was run.

All 14 library call sites and the 34 in ten test headers were plain concatenation or zero-padded
integers, now `+=` appends, `utilities::zero_padded()` and `storm::test::numbered()`. The emitted
text is unchanged: the padding helper and the date/time conversions are pinned by
`test_utilities_modules.cpp` (negative years included), the WHERE text by the existing
`test_fields_sql_parity.cpp` literals, and `full_unsigned` by the suite's round-trip tests.
`full_unsigned` on anything but a 64-bit unsigned member is now a compile error, because
`zero_padded` takes `uint64_t` and `std::format` used to print a signed value's sign. This deliberately departs from SonarCloud S6185 for those files.
`scripts/ci/check_no_std_format.py` keeps it that way: one new call in a widely included header
restores the full cost for every TU that includes it, and nothing else would notice.

## Remaining levers

| lever | ceiling | note |
|---|---:|---|
| ~~`import storm;` per TU~~ | ~~230 s~~ | **Closed by measurement (#633).** The gtest PCH already took it from +1.38 s to +0.5-0.8 s per TU. What remains is gtest's own instantiations slowing down because storm's declarations are in the lookup set — not storm being loaded — so it is not reachable from storm's side. Both directions #633 proposed were measured and rejected above; together they are worth ~15 s. |
| ~~`test_db_helpers.h` + `shared/models.h`~~ | ~~150 s~~ | **Done (#634), for ~half the reason the issue gave.** The model cost is an *intercept* — the first model and its first `fields::` proxy are +1.64 s, the other eleven models +0.50 s — so the per-model split reaches only the slope. What made it worth doing is the part the probes bundled in with the models: the helper block every TU parsed for 2 TUs' benefit, and the 14 TUs that need no shared model at all. Measured **−0.67 s/TU ≈ −64 s** as shipped, not the ~150 s estimated nor the ~30 s the probes projected. `test_db_helpers.h` itself is +0.09 s and was never the problem. See [above](#splitting-sharedmodelsh-per-model-634--rejected-on-probes-adopted-on-measurement). |
| the test bodies themselves | ≤13% of a TU, not recommended | **Closed by measurement.** Of an average TU the bodies are ~41-45% and the fixture another ~37-41% ([above](#what-one-average-tu-is-made-of)). Inside the bodies the only levers are merging every `TYPED_TEST` into one block and neutering the assertions — together worth 12.9% in one session and 5.5% in another, so ≤13% is a ceiling, not a value. Both keep full coverage but cost failure granularity and diagnostic quality respectively. The rest is the distinct query shapes, i.e. the checklist's coverage. |
| `ExpressionVariant`'s 28 alternatives | ~25-30 s (~1% of the suite build), measured (#798) — **not worth it** | Compile time is roughly linear in the OUTER alternative count (~15-40 ms per alternative per TU). A prototype nesting the value types (non-template `ComparisonExpr`/`BetweenExpr`/`InExpression` over a 9-way `FilterValue`, outer variant 28 → 6) compiled and passed the suite, and measured **-0.24 s / -0.25 s (-4.5% / -4.8%)** on two real ~5 s debug TUs (5 interleaved replays, medians), about 25-30 s over ~110 TUs. Against that: a refactor of every node's `to_sql`/`bind_impl` and the builders, and an extra nested `std::visit` on every WHERE bind — the hot path, target >= 95% of raw SQLite — whose cost was never measured (benchmarking is CI-only). Closed without merging; revisit only if the `bench-ratio` job shows a nested bind is free. |
| the fixture + registration layer | ~0 reachable | **Closed by measurement.** Split into its axes [above](#inside-the-fixture-layer--and-why-its-biggest-item-cannot-be-moved): gtest's typed-test machinery is only ~10% of it, and the largest single item — 0.85 s per TU of `std::format` instantiation in `tests/test_db_helpers.h` — cannot be removed, moved, or reduced without the textual/modular `std` reconciliation collapsing in unrelated TUs. What remains is storm's `QuerySet` statics (~0.7 s) and its DDL generator (~0.9 s), both of which a test genuinely uses. |
| first use of a model in a statement | ~1.1-1.6 s per TU, shared across operations | **The remaining open surface (#796).** Declaring a model is now cheap — struct, annotations, indexes and `fields::` proxy together are **+0.11 s**; the ~1.6 s "reflection intercept" this row used to carry no longer reproduces ([above](#splitting-sharedmodelsh-per-model-634--rejected-on-probes-adopted-on-measurement)). What is still paid is the first statement instantiation for a model: +1.10 s for a `select()` chain, +1.60 s for `count()`, +1.28 s for `create_table_if_not_exists`, but only +2.34 s for all three together, so ~1-1.6 s is a fixed cost shared between them. `-ftime-trace` shows no single hotspot. Library-side, so it would benefit users and not only tests. Caveats: empty-body probes, one model, one backend, ±0.05-0.1 s; which change closed the old gap was not bisected. Measure a prototype before opening it as work. |
| `storm_orm_schema`'s BMI serialization | ~2-7 s per library build, unmeasured as a saving | `WriteAST` is ~70% of building `schema.cppm`'s BMI; its frontend is ~1 s ([above](#the-schema-module-under--ftime-trace-670)). Paid once per library rebuild, not per test TU, so it bounds incremental rebuilds after a schema edit rather than the full build. Whether it is this module's own declarations or the imported ones it references (it imports `storm_orm_statements_base` and five more, re-exporting none) that dominate is not yet split. In the consumers, the largest remaining `SchemaStatement` instantiation is `create_index_sql`/`build_all_index_sql` (~1 s for `Person`) — single-dialect already, so laziness does not reach it. |
| clang's bytecode constant interpreter | unmeasured; blocked | `-fexperimental-new-constant-interpreter` runs plain consteval ~3.7x faster (calibration 6.77 → 1.84 s), and constant evaluation is ~44% of the heaviest TU. **Blocked (#693):** it cannot evaluate `<meta>` yet, so 33 of 44 modules fail to build with it (`value_bind` also on `std::format`); the 11 that pass save ~0.3 s once per library build. Per-module flags would not reach the cost anyway, which lands in the TUs that instantiate templates over models. Re-test on each toolchain bump. Independent of [#694](#memoised-reflection-lookups-694), which cuts the number of evaluations rather than their speed, so they would stack. |

---

## Method

Three scripts implement the measurements below, so a later investigation re-runs
them rather than rebuilding the harness (and rediscovering the mistakes in the
bullets that follow). Two of them answer "what does one TU pay" from different
angles; `ninjalog_stats.py` answers "where does the whole build's time go". They
share one replay harness, `scripts/compile_time/compile_replay.py`, so they agree on what
a timed compile is:

| script | answers |
|---|---|
| `scripts/compile_time/compile_time_probe.py` | what a TU pays before its first assertion — generates probes carrying N models from `shared/models/`, replays a real TU's command against each, reports deltas |
| `scripts/compile_time/ninjalog_stats.py` | where the whole build's time goes — parses `.ninja_log` into the bucket table above, deduplicating module edges and excluding scan edges |
| `scripts/compile_time/time_trace.py` | where ONE TU's (or one module's) time goes inside the compiler — replays it with `-ftime-trace -ftime-trace-granularity=0`, best of N, and prints clang's `Total <event>` aggregates plus the longest `InstantiateFunction`/`InstantiateClass`/`ParseClass`/constant-evaluation events, optionally `--filter`ed by detail |

```bash
python3 scripts/compile_time/compile_time_probe.py
python3 scripts/compile_time/compile_time_probe.py --body real
scripts/compile_time/ninjalog_stats.py build/debug/.ninja_log     # after a build from scratch
python3 scripts/compile_time/time_trace.py src/orm/schema.cppm
python3 scripts/compile_time/time_trace.py \
    tests/schema/test_orm_schema.cpp --filter SchemaStatement --top 15
```

Both replay scripts refuse to run if `compile_commands.json` shows a
compiler launcher, since timing through a cache measures nothing.

**Timing a test TU needs one compile entry per test file** (#1031). Grouping is off by default, so a plain
configure has them. After a configure with `-DSTORM_TEST_GROUP_SIZE=8` (what CI does), a grouped member has
no entry of its own, and `time_trace.py` / `compile_time_probe.py` fail with a message that names this flag:
reconfigure with `-DSTORM_TEST_GROUP_SIZE=0` first.

`typed_test_cost.py` (second-backend cost: ~13%, not 2x) and `tu_ablation.py`
(decomposing one TU by dropping bodies, merging blocks and neutering assertions)
were removed once their findings were recorded here; both are in git history.
To redo the second-backend measurement by hand, narrow `DatabaseTypes` in
`tests/test_db_helpers.h` to SQLite alone and compare replayed times.

- **Per-TU timing**: replay a TU's exact command from `compile_commands.json`
  with `-o` stripped, serially, min of 3 runs. Timing through `ninja` instead adds
  the scan step and roughly ±2 s of noise; the replay harness holds ±0.1-0.3 s.
- **Always disable ccache when timing.** `CMAKE_CXX_COMPILER_LAUNCHER` set with
  `CACHE ... FORCE` survives removal of the module that set it — `cmake -U
  CMAKE_CXX_COMPILER_LAUNCHER .` clears it. A stale launcher silently served
  objects in 0.2 s and invalidated a whole measurement round.
- **Warm up before measuring.** The first compile in a session is inflated by
  cold page cache for the module BMIs — this produced a fake 47% win once.
- **A warm-up does not cover a REBUILT BMI, and one before/after pair is not a
  result.** To compare two versions of the library, the two runs necessarily sit
  on opposite sides of a BMI rebuild, and that alone moved a TU by ~0.8 s here —
  enough to manufacture a 7% win that three interleaved rounds erased. Rebuild
  and re-measure each side several times, alternating sides, and read the median
  per side, exactly as `/benchmark` requires for runtime. A cross-check that
  costs nothing: a change confined to one code path must leave the variants that
  never reach it (the `n=0` ablation row) unmoved — if those shift too, the run is drifting, not
  the code. See
  [the std::visit entry](#stdvisit-over-expressionvariant--swapped-for-a-switch-no-reproducible-effect).
- **Whole-build breakdown**: parse `.ninja_log`, deduplicating on
  `(start, end, cmdhash)` — one module compile emits both a `.pcm` and a `.o`
  and logs a line per output, so the raw log double-counts every module edge.
  `scripts/compile_time/ninjalog_stats.py` implements this; measure a build from scratch, as
  the log accumulates across runs.
- **Inside one TU**: `-ftime-trace`, then aggregate `InstantiateFunction` /
  `InstantiateClass` / `Source` events by `args.detail` — `scripts/compile_time/time_trace.py`.
  It needs no extra preset or build tree: it replays from an existing build's
  `compile_commands.json` and writes the trace to `build/time-trace/`, so default
  builds are untouched. Prefer its event **counts** for an A/B — they are
  deterministic, while the durations carry the same noise as any replay.
- **A module interface unit is two compiler jobs.** For a `.cppm` the driver runs
  `-emit-module-interface` and then `-emit-obj` *from that BMI*, and both write
  the one `-ftime-trace` file — so a naive `-c` replay reports only the second,
  which never parses the source (`schema.cppm` read as **0.1 s** that way, against
  ~3.4 s for the real BMI build). `time_trace.py` traces a `.cppm` with
  `--precompile`, and drops the modmap's `-fmodule-output` so a replay can never
  overwrite the build's own BMI (which would make ninja rebuild every importer).
