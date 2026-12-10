#pragma once

// Storm/INSERT/* raw anchors — split out of anchors_raw.cpp to keep that file
// under the project's per-file line budget (#552). NOT a standalone
// compilation unit: textually included from inside anchors_raw.cpp's unnamed
// namespace, after die()/open_memory_db()/exec()/prepare()/step_done_or_die()
// are already declared, so it relies on those (and on <benchmark/benchmark.h>,
// <sqlite3.h>, <format>, <string>, <array>, <span>, <vector> already being
// included there) — do not #include this file from anywhere else.

// The INSERT anchors model BenchPerson (id + name + age + salary, no UNIQUE),
// a deliberately narrow 4-field table — distinct from the full-Person table
// the SELECT/WHERE anchors use (kCreatePerson). Plain INTEGER PRIMARY KEY
// mirrors Storm's default schema (#379; see kCreatePerson note on AUTOINCREMENT).
constexpr auto kCreateBenchPerson = "CREATE TABLE person ("
                                    "id INTEGER PRIMARY KEY,"
                                    "name TEXT NOT NULL,"
                                    "age INTEGER NOT NULL,"
                                    "salary REAL NOT NULL"
                                    ")";

// Storm chunks a bulk INSERT at MAX_DB_VARIABLES / field_count_ rows. For the
// INSERT-benchmark model (BenchPerson: id + name + age + salary → field_count_
// = 4), that is 999 / 4 = 249 rows per multi-row VALUES statement
// (insert.cppm). N ≤ 249 → one bulk INSERT, no transaction (execute_bulk);
// N > 249 → BEGIN, one bulk INSERT per chunk, COMMIT (execute_chunked_bulk_*).
constexpr int kInsertChunkRows = 999 / 4;

// Build "INSERT INTO person(name, age, salary) VALUES (?,?,?),(?,?,?),..." for
// `rows` tuples, appending RETURNING id when `returning`. Mirrors Storm's
// multi-row VALUES SQL (insert_grammar.cppm build_bulk_insert_body).
auto build_bulk_insert_sql(int rows, bool returning) -> std::string {
    std::string sql = "INSERT INTO person(name, age, salary) VALUES ";
    for (int i = 0; i < rows; ++i) {
        sql += (i == 0) ? "(?,?,?)" : ",(?,?,?)";
    }
    if (returning) {
        sql += " RETURNING id";
    }
    return sql;
}

// One BenchPerson row as the Storm fixture holds it (CrudBenchmark::
// create_model): the rows are built once, outside the timed loop, and every
// iteration binds from them. `name` is restamped per iteration (stamp_names).
struct InsertRow {
    std::string name;
    int         age    = 0;
    double      salary = 0.0;
};

// The Storm fixture's BenchPerson dataset for N rows: index 0..N-1, name
// "P<index>" (overwritten by the first stamp), age 20 + index % 50, salary
// 30000 + index * 1000 (crud_benchmark.cppm create_model, base.cppm prepare).
auto make_insert_rows(int n) -> std::vector<InsertRow> {
    std::vector<InsertRow> rows;
    rows.reserve(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        rows.push_back(
                InsertRow{.name = std::format("P{}", i), .age = 20 + (i % 50), .salary = 30000.0 + (i * 1000.0)}
        );
    }
    return rows;
}

// Stamp a fresh counter-based name into every row, in its own pass before any
// bind, exactly as the Storm fixture's stamp_unique_names does — rows
// accumulate without a UNIQUE collision (the table has no UNIQUE(name)).
auto stamp_names(std::vector<InsertRow>& rows, int& counter) -> void {
    for (auto& row : rows) {
        row.name = std::format("P{}", counter++);
    }
}

// Bind `rows` (name, age, salary) tuples into a prepared multi-row INSERT,
// 1-based placeholder per column. Text is bound with its size and
// SQLITE_TRANSIENT, as Storm's sqlite bind_text does.
auto bind_bulk_rows(sqlite3_stmt* ins, std::span<const InsertRow> rows) -> void {
    int base = 0;
    for (auto const& row : rows) {
        sqlite3_bind_text(ins, base + 1, row.name.data(), static_cast<int>(row.name.size()), SQLITE_TRANSIENT);
        sqlite3_bind_int(ins, base + 2, row.age);
        sqlite3_bind_double(ins, base + 3, row.salary);
        base += 3;
    }
}

// Single-row INSERT ... RETURNING id, the way Storm's execute_single does it:
// step once to the RETURNING row, read the int64 id, then reset and check the
// reset's result — SQLite commits an autocommit write stopped at SQLITE_ROW
// on that reset, so a failed commit only shows up there (#953). The reset is
// done here, so this path does not go through run_chunked_pass (which would
// reset a second time).
auto run_insert_returning_one(sqlite3* db, sqlite3_stmt* ins, InsertRow const& row) -> void {
    bind_bulk_rows(ins, std::span(&row, 1));
    if (sqlite3_step(ins) != SQLITE_ROW) {
        die(db, "insert returning step");
    }
    benchmark::DoNotOptimize(sqlite3_column_int64(ins, 0));
    if (sqlite3_reset(ins) != SQLITE_OK) {
        die(db, "insert returning reset");
    }
}

// Shared "chunked bulk statement" shape: a full-chunk statement + count, an
// optional remainder statement + its row count, and whether the plan spans
// more than one statement (and so needs a transaction). Every bulk INSERT/
// UPDATE/DELETE anchor plan (here and in anchors_raw_crud.hpp) is built on this
// — InsertPlan adds one field for its RETURNING flag; the UPDATE_PK/DELETE_PK
// plans use it as-is or with one extra field for their own special case.
struct ChunkPlan {
    sqlite3_stmt* full_stmt      = nullptr;
    sqlite3_stmt* rem_stmt       = nullptr;
    int           full_chunks    = 0;
    int           remainder_rows = 0;
    bool          chunked        = false;
};

// Generic "BEGIN if chunked → process every full chunk → process the
// remainder, if any → COMMIT if chunked" driver — matches Storm's
// execute_bulk (no txn) vs execute_chunked_bulk_*/execute_chunked (txn)
// split (insert.cppm / erase.cppm) shared by every chunked bulk anchor in
// this file. `process_full`/`process_rem` each bind AND step their
// statement (they know how to check the result — every caller today uses
// step_done_or_die); this driver only resets afterward and manages the
// transaction boundary.
template <typename ProcessFull, typename ProcessRem>
auto run_chunked_pass(sqlite3* db, ChunkPlan const& plan, ProcessFull&& process_full, ProcessRem&& process_rem)
        -> void {
    if (plan.chunked) {
        exec(db, "BEGIN");
    }
    for (int c = 0; c < plan.full_chunks; ++c) {
        process_full(plan.full_stmt);
        sqlite3_reset(plan.full_stmt);
    }
    if (plan.rem_stmt != nullptr) {
        process_rem(plan.rem_stmt);
        sqlite3_reset(plan.rem_stmt);
    }
    if (plan.chunked) {
        exec(db, "COMMIT");
    }
}

// How Storm splits an N-row bulk INSERT into chunks: `full_chunks` full
// statements of kInsertChunkRows each, plus a `remainder_rows` tail (0 when
// N divides evenly). `chunked` is true when N spans more than one chunk, the
// condition under which Storm wraps the inserts in a transaction. The two
// prepared statements (one per distinct chunk shape) are built once and
// reused across timed iterations, mirroring Storm's cached prepares.
struct InsertPlan : ChunkPlan {
    bool returning = false;
};

auto make_insert_plan(sqlite3* db, int n, bool returning) -> InsertPlan {
    int const  full_chunks    = n / kInsertChunkRows;
    int const  remainder_rows = n % kInsertChunkRows;
    bool const chunked        = (full_chunks + (remainder_rows > 0 ? 1 : 0)) > 1;
    return InsertPlan{
            ChunkPlan{
                    .full_stmt      = full_chunks > 0
                                              ? prepare(db, build_bulk_insert_sql(kInsertChunkRows, returning).c_str())
                                              : nullptr,
                    .rem_stmt       = remainder_rows > 0
                                              ? prepare(db, build_bulk_insert_sql(remainder_rows, returning).c_str())
                                              : nullptr,
                    .full_chunks    = full_chunks,
                    .remainder_rows = remainder_rows,
                    .chunked        = chunked,
            },
            returning,
    };
}

// One timed batch over `rows` (already stamped). The RETURNING plan is only
// built for N=1 (see run_insert_benchmark) and runs Storm's single-row path;
// otherwise step every chunk in the plan, each binding the next slice of
// `rows`, wrapped in BEGIN/COMMIT only when plan.chunked — matching Storm's
// execute_bulk (no txn) vs execute_chunked_bulk_* (txn) split.
auto run_insert_chunks(sqlite3* db, InsertPlan const& plan, std::span<const InsertRow> rows) -> void {
    if (plan.returning) {
        run_insert_returning_one(db, plan.rem_stmt, rows.front());
        return;
    }
    std::size_t offset = 0;
    run_chunked_pass(
            db,
            plan,
            [&](sqlite3_stmt* stmt) {
                bind_bulk_rows(stmt, rows.subspan(offset, kInsertChunkRows));
                offset += kInsertChunkRows;
                step_done_or_die(db, stmt, "insert step");
            },
            [&](sqlite3_stmt* stmt) {
                bind_bulk_rows(stmt, rows.subspan(offset));
                step_done_or_die(db, stmt, "insert step");
            }
    );
}

// Shared batch INSERT driver for both anchors. Builds the table, the chunk
// plan and the row array once, then per timed iteration stamps fresh names
// and inserts state.range(0) rows the way Storm does (see run_insert_chunks).
// The name stamp + bind + step + (optional) BEGIN/COMMIT is timed, mirroring
// the Storm fixture's run_once() (setup outside the loop, cached prepares).
//
// `returning` selects the insert() vs insert_no_return() anchor, but RETURNING
// is only actually emitted at N=1. The Storm fixture dispatches N=1 through
// the single-row insert(obj).execute() path (RETURNING id, execute_single)
// and N>1 through the bulk insert(span).execute() VOID path — which has no
// RETURNING clause (queryset.cppm: the default bulk .execute() returns void).
// So at N>1 both anchors are plain bulk inserts; only N=1 of the insert
// anchor reads back an id.
auto run_insert_benchmark(benchmark::State& state, bool returning) -> void {
    int const  n             = static_cast<int>(state.range(0));
    bool const use_returning = returning && n == 1;
    sqlite3*   db            = open_memory_db();
    exec(db, kCreateBenchPerson);

    InsertPlan const       plan = make_insert_plan(db, n, use_returning);
    std::vector<InsertRow> rows = make_insert_rows(n);

    int counter = 0;
    // NOLINTNEXTLINE(clang-analyzer-deadcode.DeadStores) -- Google Benchmark loop idiom: `_` is the iteration token, never read
    for (auto _ : state) {
        stamp_names(rows, counter);
        run_insert_chunks(db, plan, rows);
    }
    state.SetItemsProcessed(static_cast<std::int64_t>(state.iterations()) * n);
    state.SetComplexityN(state.range(0));

    // sqlite3_finalize(nullptr) is a documented no-op — no null guard needed
    // for the chunk shapes that leave one of these unset.
    sqlite3_finalize(plan.full_stmt);
    sqlite3_finalize(plan.rem_stmt);
    sqlite3_close(db);
}

// BATCH_STANDARD from benchmarks/sizes.cppm — the exact sweep Storm's INSERT
// benchmarks register, so the dashboard's (test_name, dataset_size) matcher
// pairs every Storm INSERT row with this raw baseline.
constexpr std::array kBatchStandard = {1, 10, 100, 500, 1000, 5000, 10000, 50000, 100000};

// BATCH_INSERT_EDGE from sizes.cppm — the SQLite chunk boundary for BenchPerson
// (999/4 fields = 249): 248 stays under one chunk, 249 is exactly one chunk,
// 250 spills into a second. Storm/INSERT_EDGE/insert_edge sweeps these against
// the same "insert" operation as Storm/INSERT/insert (benchmark_tests.yaml),
// so it reuses BM_Raw_Insert_Returning under a second registered name.
constexpr std::array kBatchInsertEdge = {248, 249, 250};

// Registers `fn` under `name` swept over `sizes` — shared by every BATCH_*
// anchor sweep in this file and in anchors_raw_crud.hpp.
auto register_sized_anchor(char const* name, void (*fn)(benchmark::State&), std::span<const int> sizes) -> void {
    auto* bench = benchmark::RegisterBenchmark(name, fn);
    for (int n : sizes) {
        bench->Arg(n);
    }
    bench->Complexity(benchmark::oN)->ArgName("N");
}

// Registers `fn` under `name` swept over kBatchStandard — shared by the
// INSERT anchors here and the UPDATE_PK/DELETE_PK anchors in
// anchors_raw_crud.hpp (same sweep, same ->Complexity/->ArgName shape).
auto register_batch_standard_anchor(char const* name, void (*fn)(benchmark::State&)) -> void {
    register_sized_anchor(name, fn, kBatchStandard);
}

// Storm/INSERT/insert_no_return/N:<n> — plain bulk INSERT, no RETURNING
auto BM_Raw_Insert_No_Return(benchmark::State& state) -> void {
    run_insert_benchmark(state, /*returning=*/false);
}

// Storm/INSERT/insert/N:<n> — single-row INSERT … RETURNING id at N=1, plain bulk INSERT for N>1
auto BM_Raw_Insert_Returning(benchmark::State& state) -> void {
    run_insert_benchmark(state, /*returning=*/true);
}

// Raw/INSERT/insert_rowid/N:1 (#966) — Storm/INSERT/insert/N:1's raw anchor
// with one change, to isolate what RETURNING costs a single-row INSERT: no
// RETURNING clause, so the step runs to SQLITE_DONE and the id is read with
// sqlite3_last_insert_rowid() (what sqlite_orm's insert() does). Same table,
// row, name stamp and checked reset. Deliberately NOT under a Storm/ name:
// Storm has no such benchmark, so it must stay out of the Storm-name filters
// and ratio_gate's pairing; bench-sqlite-orm.yml runs it next to
// Storm/INSERT/insert/N:1 and benchmarks/scripts/returning_cost.py compares the two.
auto BM_Raw_Insert_Rowid(benchmark::State& state) -> void {
    sqlite3* db = open_memory_db();
    exec(db, kCreateBenchPerson);
    sqlite3_stmt*          ins     = prepare(db, build_bulk_insert_sql(1, /*returning=*/false).c_str());
    std::vector<InsertRow> rows    = make_insert_rows(1);
    int                    counter = 0;

    // NOLINTNEXTLINE(clang-analyzer-deadcode.DeadStores) -- Google Benchmark loop idiom: `_` is the iteration token, never read
    for (auto _ : state) {
        stamp_names(rows, counter);
        bind_bulk_rows(ins, rows);
        step_done_or_die(db, ins, "insert rowid step");
        benchmark::DoNotOptimize(sqlite3_last_insert_rowid(db));
        if (sqlite3_reset(ins) != SQLITE_OK) {
            die(db, "insert rowid reset");
        }
    }
    state.SetItemsProcessed(static_cast<std::int64_t>(state.iterations()));

    sqlite3_finalize(ins);
    sqlite3_close(db);
}
