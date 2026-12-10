#pragma once

// Storm/INSERT, Storm/UPDATE_PK and Storm/DELETE_PK through sqlite_orm (#966).
// NOT a standalone compilation unit: textually included inside
// sqlite_orm_bench.cpp's unnamed namespace, after its helpers — do not
// #include it from anywhere else.
//
// Each mirrors the raw anchor of the same name (anchors_raw_insert.hpp,
// anchors_raw_crud.hpp): same model, data, chunk sizes and transaction
// boundaries. sqlite_orm's API has no chunking of its own, so the chunks are
// cut here and each one is a normal storage call (insert_range, remove_all
// with an in() list), which prepares its statement on every call; Storm
// reuses one per chunk size from its Connection cache.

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

// Call `run(offset, count)` for each chunk of `total` rows, inside one
// transaction when there is more than one chunk: Storm's execute_bulk (no
// transaction) vs execute_chunked_bulk_*.
template <typename Storage, typename Run>
auto run_chunked(Storage& storage, std::size_t total, std::size_t chunk_rows, Run run) -> void {
    bool const chunked = total > chunk_rows;
    if (chunked) {
        storage.begin_transaction();
    }
    for_each_chunk(total, chunk_rows, run);
    if (chunked) {
        storage.commit();
    }
}

// Multi-row INSERT of `rows` in `chunk_rows`-row insert_range calls.
template <typename Storage, typename Row>
auto insert_chunked(Storage& storage, std::vector<Row> const& rows, std::size_t chunk_rows) -> void {
    run_chunked(storage, rows.size(), chunk_rows, [&storage, &rows](std::size_t offset, std::size_t count) {
        storage.insert_range(at(rows, offset), at(rows, offset + count));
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
    open_and_sync(storage);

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
        // NOLINTNEXTLINE(clang-analyzer-deadcode.DeadStores) -- Google Benchmark loop idiom: `_` is the iteration token, never read
        for (auto _ : state) {
            stamp();
            benchmark::DoNotOptimize(storage.insert(rows.front()));
        }
    } else {
        // NOLINTNEXTLINE(clang-analyzer-deadcode.DeadStores) -- Google Benchmark loop idiom: `_` is the iteration token, never read
        for (auto _ : state) {
            stamp();
            insert_chunked(storage, rows, kInsertChunkRows);
        }
    }
    // Untimed: every iteration inserted all n rows.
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
// per row, one storage.update(row) call each, inside one transaction when
// n > 1.
auto BM_Orm_Update_Pk(benchmark::State& state) -> void {
    int const n       = static_cast<int>(state.range(0));
    auto      storage = make_write_storage();
    open_and_sync(storage);
    seed_rows(storage, make_crud_rows(n));

    std::vector<PersonRow> const targets = make_update_targets(n);

    // NOLINTNEXTLINE(clang-analyzer-deadcode.DeadStores) -- Google Benchmark loop idiom: `_` is the iteration token, never read
    for (auto _ : state) {
        if (n > 1) {
            storage.begin_transaction();
        }
        for (auto const& row : targets) {
            storage.update(row);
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
    open_and_sync(storage);

    std::vector<PersonRow> const rows = make_crud_rows(n);
    std::vector<int>             ids(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        ids[static_cast<std::size_t>(i)] = i + 1;
    }

    insert_chunked(storage, rows, kCrudInsertChunkRows); // pre-loop seed, as Trampoline::setup() does

    // NOLINTNEXTLINE(clang-analyzer-deadcode.DeadStores) -- Google Benchmark loop idiom: `_` is the iteration token, never read
    for (auto _ : state) {
        storage.remove_all<PersonRow>();
        insert_chunked(storage, rows, kCrudInsertChunkRows);
        auto selected = storage.get_all<PersonRow, PersonHive>();
        if (selected.size() != static_cast<std::size_t>(n)) {
            die("delete_pk reinsert row count mismatch");
        }
        if (n == 1) {
            storage.remove<PersonRow>(ids.front());
        } else {
            // in() takes its list by value: each chunk's ids are copied into a
            // new vector, which the normal API cannot avoid.
            run_chunked(storage, ids.size(), kDeleteChunkRows, [&storage, &ids](std::size_t offset, std::size_t count) {
                storage.remove_all<PersonRow>(
                        orm::where(orm::in(&PersonRow::id, std::vector<int>(at(ids, offset), at(ids, offset + count))))
                );
            });
        }
    }
    // Untimed: the last iteration's deletes hit every row.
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
