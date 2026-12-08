#pragma once

// Storm/INSERT, Storm/UPDATE_PK and Storm/DELETE_PK through sqlite_orm (#966).
// NOT a standalone compilation unit: textually included inside
// sqlite_orm_bench.cpp's unnamed namespace, after its helpers — do not
// #include it from anywhere else.
//
// Each mirrors the raw anchor of the same name (anchors_raw_insert.hpp,
// anchors_raw_crud.hpp): same model, data, chunk sizes and transaction
// boundaries. sqlite_orm's own API has no chunking and no statement cache, so
// both are done here, with every statement prepared outside the timed loop:
//   - a chunked multi-row INSERT / IN-list DELETE keeps one prepared statement
//     per chunk SIZE (two at most), as Storm and the raw anchor do, and points
//     it at the next chunk before each execute. sqlite_orm binds at execute
//     time, so that is: for insert_range, its get<0>/get<1>(statement)
//     accessors for the range's iterators; for in(), a list of
//     std::reference_wrapper<int> into a window the chunk's ids are copied into.
//   - a single-row statement is prepared once over std::ref(slot), and each
//     row is copy-assigned into `slot` before execute (UPDATE_PK). The copy
//     reuses the slot's string buffers; Storm and the raw anchor bind straight
//     from the row instead.

// --- INSERT ----------------------------------------------------------------

// The 4-field BenchPerson model of the INSERT benchmarks (kCreateBenchPerson).
struct InsertPerson {
    int         id = 0;
    std::string name;
    int         age    = 0;
    double      salary = 0.0;
};

auto make_insert_storage() {
    return orm::make_storage(
            ":memory:",
            orm::make_table(
                    "person",
                    orm::make_column("id", &InsertPerson::id, orm::primary_key()),
                    orm::make_column("name", &InsertPerson::name),
                    orm::make_column("age", &InsertPerson::age),
                    orm::make_column("salary", &InsertPerson::salary)
            )
    );
}

// Storm chunks a bulk INSERT at 999 / field_count_ rows: 999 / 4 = 249 for
// BenchPerson (kInsertChunkRows in anchors_raw_insert.hpp).
constexpr std::size_t kInsertChunkRows = 999 / 4;

// The Storm fixture's dataset (make_insert_rows in anchors_raw_insert.hpp).
auto make_insert_rows(int n) -> std::vector<InsertPerson> {
    std::vector<InsertPerson> rows;
    rows.reserve(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        rows.push_back(
                InsertPerson{.name = std::format("P{}", i), .age = 20 + (i % 50), .salary = 30000.0 + (i * 1000.0)}
        );
    }
    return rows;
}

auto at(auto const& rows, std::size_t offset) {
    return rows.begin() + static_cast<std::ptrdiff_t>(offset);
}

// A chunked batch prepared the way Storm and the raw anchor prepare it: `full`
// serves every full chunk, `rem` the shorter tail, each re-pointed at its
// chunk before it runs.
template <typename Stmt> struct ChunkPlan {
    std::optional<Stmt> full;
    std::optional<Stmt> rem;
    std::size_t         full_chunks = 0;
    std::size_t         chunk_rows  = 0;
    std::size_t         rem_rows    = 0;
};

// `prepare_shape(offset, count)` prepares the statement for `count` rows
// starting at `offset`; called at most twice, outside the timed loop.
template <typename PrepareShape>
auto make_chunk_plan(std::size_t total, std::size_t chunk_rows, PrepareShape prepare_shape) {
    ChunkPlan<decltype(prepare_shape(std::size_t{}, std::size_t{}))> plan;
    plan.full_chunks = total / chunk_rows;
    plan.chunk_rows  = chunk_rows;
    plan.rem_rows    = total % chunk_rows;
    if (plan.full_chunks > 0) {
        plan.full.emplace(prepare_shape(0, chunk_rows));
    }
    if (plan.rem_rows > 0) {
        plan.rem.emplace(prepare_shape(plan.full_chunks * chunk_rows, plan.rem_rows));
    }
    return plan;
}

// Run every chunk — `point(stmt, offset, count)` re-points the statement,
// then it executes — inside one transaction when more than one statement
// runs: Storm's execute_bulk (no transaction) vs execute_chunked_bulk_*.
template <typename Storage, typename Stmt, typename Point>
auto run_chunk_plan(Storage& storage, ChunkPlan<Stmt>& plan, Point point) -> void {
    bool const chunked = plan.full_chunks + (plan.rem ? 1U : 0U) > 1;
    if (chunked) {
        storage.begin_transaction();
    }
    for (std::size_t c = 0; c < plan.full_chunks; ++c) {
        point(*plan.full, c * plan.chunk_rows, plan.chunk_rows);
        storage.execute(*plan.full);
    }
    if (plan.rem) {
        point(*plan.rem, plan.full_chunks * plan.chunk_rows, plan.rem_rows);
        storage.execute(*plan.rem);
    }
    if (chunked) {
        storage.commit();
    }
}

// Multi-row INSERT of `rows` in `chunk_rows`-row statements.
template <typename Storage, typename Row>
auto make_insert_plan(Storage& storage, std::vector<Row> const& rows, std::size_t chunk_rows) {
    return make_chunk_plan(rows.size(), chunk_rows, [&storage, &rows](std::size_t offset, std::size_t count) {
        return storage.prepare(orm::insert_range(at(rows, offset), at(rows, offset + count)));
    });
}

template <typename Storage, typename Row, typename Stmt>
auto run_insert_plan(Storage& storage, std::vector<Row> const& rows, ChunkPlan<Stmt>& plan) -> void {
    run_chunk_plan(storage, plan, [&rows](Stmt& stmt, std::size_t offset, std::size_t count) {
        orm::get<0>(stmt) = at(rows, offset);
        orm::get<1>(stmt) = at(rows, offset + count);
    });
}

// Storm/INSERT/insert/N:<n>. A fresh database per invocation, as the raw
// anchor and storm_bench (#958) do. N=1 is Storm's single-row insert(obj):
// it reads the new id back with RETURNING, sqlite_orm with
// sqlite3_last_insert_rowid() (its insert() never emits RETURNING). N>1 is
// Storm's bulk insert(span): multi-row VALUES in 249-row chunks, no id read.
auto BM_Orm_Insert(benchmark::State& state) -> void {
    int const n       = static_cast<int>(state.range(0));
    auto      storage = make_insert_storage();
    storage.sync_schema();

    std::vector<InsertPerson> rows    = make_insert_rows(n);
    int                       counter = 0;
    // Rename every row in its own pass before the insert, as the Storm
    // fixture's stamp_unique_names does.
    auto const stamp = [&rows, &counter] {
        for (auto& row : rows) {
            row.name = std::format("P{}", counter++);
        }
    };

    if (n == 1) {
        auto stmt = storage.prepare(orm::insert(std::ref(rows.front())));
        // NOLINTNEXTLINE(clang-analyzer-deadcode.DeadStores) -- Google Benchmark loop idiom: `_` is the iteration token, never read
        for (auto _ : state) {
            stamp();
            benchmark::DoNotOptimize(storage.execute(stmt));
        }
    } else {
        auto plan = make_insert_plan(storage, rows, kInsertChunkRows);
        // NOLINTNEXTLINE(clang-analyzer-deadcode.DeadStores) -- Google Benchmark loop idiom: `_` is the iteration token, never read
        for (auto _ : state) {
            stamp();
            run_insert_plan(storage, rows, plan);
        }
    }
    // Untimed: every iteration inserted all n rows, through every re-pointed chunk.
    if (std::cmp_not_equal(storage.count<InsertPerson>(), state.iterations() * static_cast<std::uint64_t>(n))) {
        die("insert row count mismatch");
    }
    report_items(state, n);
}

// --- UPDATE_PK / DELETE_PK ---------------------------------------------------

// CrudBenchmark::create_model rows (bind_person_crud_row in
// anchors_raw_crud.hpp): only name/age/salary/is_active set, the rest at
// their defaults (score/nickname/avatar NULL). Ids are 1..n in a fresh table.
auto make_crud_rows(int n) -> std::vector<PersonRow> {
    std::vector<PersonRow> rows;
    rows.reserve(static_cast<std::size_t>(n));
    for (int i = 1; i <= n; ++i) {
        rows.push_back(
                PersonRow{
                        .name      = std::format("Person{}", i),
                        .age       = 20 + (i % 50),
                        .salary    = 30'000.0 + (static_cast<double>(i) * 1000.0),
                        .is_active = (i % 2 == 0),
                }
        );
    }
    return rows;
}

// The mutated rows CrudBenchmark::prepare writes before timing (see
// build_update_targets in anchors_raw_crud.hpp), as full objects.
auto make_update_targets(int n) -> std::vector<PersonRow> {
    std::vector<PersonRow> targets = make_crud_rows(n);
    for (int idx = 0; idx < n; ++idx) {
        PersonRow& row = targets[static_cast<std::size_t>(idx)];
        row.id         = idx + 1;
        row.name       = std::format("Updated{}", idx);
        row.age += 5;
        row.salary *= 1.1;
        row.is_active = !row.is_active;
    }
    return targets;
}

// Storm/UPDATE_PK/update_pk/N:<n> — UPDATE person SET <9 columns> WHERE id=?
// per row, one prepared statement, inside one transaction when n > 1.
auto BM_Orm_Update_Pk(benchmark::State& state) -> void {
    int const n       = static_cast<int>(state.range(0));
    auto      storage = make_write_storage();
    storage.sync_schema();
    seed_rows(storage, make_crud_rows(n));

    std::vector<PersonRow> const targets = make_update_targets(n);
    PersonRow                    slot    = targets.front();
    auto                         stmt    = storage.prepare(orm::update(std::ref(slot)));

    // NOLINTNEXTLINE(clang-analyzer-deadcode.DeadStores) -- Google Benchmark loop idiom: `_` is the iteration token, never read
    for (auto _ : state) {
        if (n > 1) {
            storage.begin_transaction();
        }
        for (auto const& row : targets) {
            slot = row;
            storage.execute(stmt);
        }
        if (n > 1) {
            storage.commit();
        }
    }
    report_items(state, n);
}

// Reinsert chunk: 999 / 10 = 99 rows, Storm's divisor for the 10-field Person
// (kCrudInsertChunkRows in anchors_raw_crud.hpp).
constexpr std::size_t kCrudInsertChunkRows = 999 / 10;

// IN-list chunk of Storm's single-PK bulk DELETE: 999 * 4 / 5 = 799 ids.
constexpr std::size_t kDeleteChunkRows = (999 * 4 / 5) / 1;

// Storm/DELETE_PK/delete_pk/N:<n> — like Storm and the raw anchor, every
// iteration clears the table, reinserts n rows, reads them back into a hive
// and only then deletes them by id: that whole sequence is what the Storm
// benchmark times (see the DELETE_PK comment in anchors_raw_crud.hpp).
// Delete shape as erase.cppm: n == 1 one "id = ?" statement, 2..799 one
// IN-list statement, 800+ 799-id IN-list chunks inside one transaction.
auto BM_Orm_Delete_Pk(benchmark::State& state) -> void {
    int const n       = static_cast<int>(state.range(0));
    auto      storage = make_write_storage();
    storage.sync_schema();

    std::vector<PersonRow> const rows = make_crud_rows(n);
    std::vector<int>             ids(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        ids[static_cast<std::size_t>(i)] = i + 1;
    }

    // The IN list binds through std::reference_wrapper<int> elements, so each
    // chunk size reads its ids from a window the chunk's ids are copied into.
    // The windows never resize, so the references stay valid.
    std::vector<int> full_window(kDeleteChunkRows);
    std::vector<int> rem_window(static_cast<std::size_t>(n) % kDeleteChunkRows);
    auto             window_for = [&](std::size_t count) -> std::vector<int>& {
        return count == kDeleteChunkRows ? full_window : rem_window;
    };

    auto       clear        = storage.prepare(orm::remove_all<PersonRow>());
    auto       reinserts    = make_insert_plan(storage, rows, kCrudInsertChunkRows);
    auto       reselect     = storage.prepare(orm::get_all<PersonRow, PersonHive>());
    auto       single       = storage.prepare(orm::remove<PersonRow>(1));
    auto       deletes      = make_chunk_plan(ids.size(), kDeleteChunkRows, [&](std::size_t, std::size_t count) {
        std::vector<int>& window = window_for(count);
        return storage.prepare(
                orm::remove_all<PersonRow>(orm::where(
                        orm::in(&PersonRow::id, std::vector<std::reference_wrapper<int>>(window.begin(), window.end()))
                ))
        );
    });
    auto const point_delete = [&](auto&, std::size_t offset, std::size_t count) {
        std::copy_n(at(ids, offset), count, window_for(count).begin());
    };

    run_insert_plan(storage, rows, reinserts); // pre-loop seed, as Trampoline::setup() does

    // NOLINTNEXTLINE(clang-analyzer-deadcode.DeadStores) -- Google Benchmark loop idiom: `_` is the iteration token, never read
    for (auto _ : state) {
        storage.execute(clear);
        run_insert_plan(storage, rows, reinserts);
        auto selected = storage.execute(reselect);
        if (selected.size() != static_cast<std::size_t>(n)) {
            die("delete_pk reinsert row count mismatch");
        }
        if (n == 1) {
            storage.execute(single);
        } else {
            run_chunk_plan(storage, deletes, point_delete);
        }
    }
    // Untimed: the last iteration's deletes hit every row, so no id window went stale.
    if (storage.count<PersonRow>() != 0) {
        die("delete_pk left rows behind");
    }
    report_items(state, n);
}

// BATCH_STANDARD from benchmarks/sizes.cppm (kBatchStandard in
// anchors_raw_insert.hpp).
constexpr std::array kBatchStandard = {1, 10, 100, 500, 1000, 5000, 10000, 50000, 100000};

auto register_batch_standard(char const* name, void (*fn)(benchmark::State&)) -> void {
    auto* bench = benchmark::RegisterBenchmark(name, fn);
    for (int n : kBatchStandard) {
        bench->Arg(n);
    }
    bench->Complexity(benchmark::oN)->ArgName("N");
}
