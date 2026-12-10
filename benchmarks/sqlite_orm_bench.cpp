/**
 * The raw-anchored Storm benchmarks, run through sqlite_orm (#966).
 *
 * Third side of the raw / Storm / sqlite_orm comparison. Every benchmark here
 * registers under the EXACT name of the Storm benchmark it mirrors, the same
 * names storm_anchors (anchors_raw.cpp) registers for raw SQLite, so the
 * bench-sqlite-orm workflow pairs the three binaries per benchmark:
 *   - Storm/SELECT/select/N:{100,1000,10000,100000}
 *   - Storm/WHERE/{where_int_comparison_gt,where_bool_equality,
 *     where_double_comparison,where_int_less_than}/N:10000
 *   - Storm/SELECT_JOIN/select_join/N:{100,1000,10000,100000}
 *   - Storm/INSERT/insert/N:<BATCH_STANDARD>
 *   - Storm/UPDATE_PK/update_pk/N:<BATCH_STANDARD>
 *   - Storm/DELETE_PK/delete_pk/N:<BATCH_STANDARD>
 * Not mirrored: insert_no_return and the *_EDGE sweeps. sqlite_orm has one
 * insert path whatever the caller does with the id, and the edge sweeps only
 * move the chunk boundary this file chooses itself (see kInsertChunkRows), so
 * they would time the same sqlite_orm code twice.
 *
 * Every side does the same work where the library allows it: the schema,
 * the data, the chunk sizes and transaction boundaries are those of
 * anchors_raw*.{cpp,hpp}, whose comments explain why Storm does them. The
 * places where sqlite_orm cannot do the same work are listed in
 * benchmarks/README.md ("Storm vs sqlite_orm"), and each is marked here.
 *
 * Both libraries are driven through their NORMAL API, since that is how Storm
 * is measured and Storm offers no user-held prepared statement: here the
 * ordinary storage calls (get_all, select, insert, insert_range, update,
 * remove, remove_all), each of which prepares its statement afresh, where
 * Storm reuses one from its Connection-level cache. One storage per benchmark
 * invocation, kept open (open_forever(); a ":memory:" storage stays open for
 * its lifetime anyway), and SELECT results collected into the same plf::hive
 * container Storm returns (get_all's container parameter; HiveSink below
 * supplies the push_back it calls).
 *
 * A plain .cpp with textual includes only and no `import storm`, like
 * storm_anchors, so it is built and measured independently of Storm's code.
 */

#include <benchmark/benchmark.h>
#include <plf_hive/plf_hive.h>
#include <sqlite_orm/sqlite_orm.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

    namespace orm = sqlite_orm;

    [[noreturn]] auto die(char const* what) -> void {
        std::fputs("storm_sqlite_orm_bench: ", stderr);
        std::fputs(what, stderr);
        std::fputs("\n", stderr);
        std::exit(1); // NOLINT(concurrency-mt-unsafe)
    }

    // get_all<T, R>() builds its result through R::push_back(T&&); plf::hive
    // spells that insert(). This forwarder is the whole adapter, so the rows
    // land in the same container type Storm's select().execute() returns.
    template <typename T> struct HiveSink : plf::hive<T> {
        auto push_back(T&& value) -> void {
            this->insert(std::move(value));
        }
    };

    // The full 10-field Person row (shared/models/person.h) Storm materializes
    // for SELECT/WHERE/UPDATE_PK/DELETE_PK. One difference, forced by
    // sqlite_orm: its built-in BLOB type is std::vector<char>, not Storm's
    // std::vector<uint8_t>, and an empty vector<char> binds as a zero-length
    // BLOB where Storm and the raw anchor bind NULL. std::optional keeps the
    // stored value NULL like the other two sides; every row's avatar is NULL,
    // so no side ever copies BLOB bytes.
    struct PersonRow {
        int                              id = 0;
        std::string                      name;
        int                              age              = 0;
        double                           salary           = 0.0;
        bool                             is_active        = false;
        int                              years_experience = 0;
        std::string                      department;
        std::optional<int>               score;
        std::optional<std::string>       nickname;
        std::optional<std::vector<char>> avatar;
    };

    // Same columns and constraints as Storm's DDL for Person (kCreatePerson in
    // anchors_raw.cpp). sqlite_orm also writes NOT NULL on the INTEGER PRIMARY
    // KEY, which SQLite ignores for a rowid alias.
    auto person_table() {
        return orm::make_table(
                "person",
                orm::make_column("id", &PersonRow::id, orm::primary_key()),
                orm::make_column("name", &PersonRow::name, orm::unique()),
                orm::make_column("age", &PersonRow::age),
                orm::make_column("salary", &PersonRow::salary),
                orm::make_column("is_active", &PersonRow::is_active, orm::default_value(false)),
                orm::make_column("years_experience", &PersonRow::years_experience),
                orm::make_column("department", &PersonRow::department),
                orm::make_column("score", &PersonRow::score),
                orm::make_column("nickname", &PersonRow::nickname),
                orm::make_column("avatar", &PersonRow::avatar)
        );
    }

    // SELECT/WHERE storage: the table only, as the raw SELECT/WHERE anchors
    // create it (none of their predicates leads one of Storm's indexes).
    //
    // Storage factories return the make_storage() prvalue and the caller runs
    // open_and_sync(): copying a ":memory:" storage opens a NEW, empty
    // database, so a storage must never be returned by name (no guaranteed
    // elision).
    auto make_select_storage() {
        return orm::make_storage(":memory:", person_table());
    }

    // UPDATE_PK/DELETE_PK storage: the table plus the four indexes Storm's
    // schema generator adds for Person (create_person_write_indexes in
    // anchors_raw_crud.hpp) — these benchmarks pay index maintenance on every
    // write, so leaving them out would make this side do less work.
    auto make_write_storage() {
        return orm::make_storage(
                ":memory:",
                orm::make_unique_index("idx_person_name", &PersonRow::name),
                orm::make_index("idx_person_department", &PersonRow::department),
                orm::make_index("idx_person_department_age", &PersonRow::department, &PersonRow::age),
                orm::make_unique_index("idx_person_name_department", &PersonRow::name, &PersonRow::department),
                person_table()
        );
    }

    // Keep the connection open for the storage's lifetime, then create the
    // schema.
    template <typename Storage> auto open_and_sync(Storage& storage) -> void {
        storage.open_forever();
        storage.sync_schema();
    }

    auto at(auto const& rows, std::size_t offset) {
        return rows.begin() + static_cast<std::ptrdiff_t>(offset);
    }

    // Call `run(offset, count)` for each consecutive `chunk_rows` slice of
    // `total` rows, the last one shorter when the size does not divide evenly.
    template <typename Run> auto for_each_chunk(std::size_t total, std::size_t chunk_rows, Run run) -> void {
        for (std::size_t offset = 0; offset < total; offset += chunk_rows) {
            run(offset, std::min(chunk_rows, total - offset));
        }
    }

    // Rows per multi-row INSERT when seeding outside the timed loop: 99 rows of
    // 9 bound columns stays under SQLite's historic 999-variable limit on any
    // build. Seeding is untimed, so only correctness matters here.
    constexpr std::size_t kSeedChunkRows = 999 / 10;

    // Insert `rows` in kSeedChunkRows-row statements inside one transaction.
    // Setup only.
    template <typename Storage, typename Row> auto seed_rows(Storage& storage, std::vector<Row> const& rows) -> void {
        storage.begin_transaction();
        for_each_chunk(rows.size(), kSeedChunkRows, [&](std::size_t offset, std::size_t count) {
            storage.insert_range(at(rows, offset), at(rows, offset + count));
        });
        storage.commit();
    }

    // The SELECT/WHERE dataset, the same as seed_person in anchors_raw.cpp
    // (QueryBenchmark::create_model, i = index + 1).
    auto make_query_rows(int rows) -> std::vector<PersonRow> {
        std::vector<PersonRow> out;
        out.reserve(static_cast<std::size_t>(rows));
        for (int i = 1; i <= rows; ++i) {
            out.push_back(
                    PersonRow{
                            .name      = std::format("Person{}", i),
                            .age       = 20 + (i % 50),
                            .salary    = 30'000.0 + (static_cast<double>(i) * 1000.0),
                            .is_active = (i % 2 == 0),
                            .score     = (i % 3 == 0) ? std::optional<int>(60 + (i % 40)) : std::nullopt,
                    }
            );
        }
        return out;
    }

    using PersonHive = HiveSink<PersonRow>;

    // Items/s and the O(N) fit, as every raw anchor reports them.
    auto report_items(benchmark::State& state, std::int64_t items_per_iteration) -> void {
        state.SetItemsProcessed(static_cast<std::int64_t>(state.iterations()) * items_per_iteration);
        state.SetComplexityN(state.range(0));
    }

    // Shared SELECT driver, the counterpart of run_select_benchmark in
    // anchors_raw.cpp: seed state.range(0) rows and time the query. `query`
    // runs it through the storage's normal API (so it is prepared on every
    // call); `matches` is the same predicate in C++, used once, untimed, to
    // check the query returns exactly the rows it should.
    template <typename Query, typename Matches>
    auto run_select_benchmark(
            benchmark::State& state, Query query, Matches matches, bool assert_full_count, std::int64_t items_per_row
    ) -> void {
        auto const seed_rows_count = static_cast<std::size_t>(state.range(0));
        auto       storage         = make_select_storage();
        open_and_sync(storage);
        std::vector<PersonRow> const seed = make_query_rows(static_cast<int>(seed_rows_count));
        seed_rows(storage, seed);
        if (query(storage).size() != static_cast<std::size_t>(std::ranges::count_if(seed, matches))) {
            die("select returned an unexpected row count");
        }

        // NOLINTNEXTLINE(clang-analyzer-deadcode.DeadStores) -- Google Benchmark loop idiom: `_` is the iteration token, never read
        for (auto _ : state) {
            auto rows = query(storage);
            benchmark::DoNotOptimize(rows);
            if (assert_full_count && rows.size() != seed_rows_count) {
                die("select row count mismatch");
            }
        }
        report_items(state, items_per_row);
    }

    constexpr int kWhereSeedRows = 10'000;

    // The WHERE values are bound parameters here, as in Storm; the raw anchor
    // writes them as SQL literals.
    auto BM_Orm_Where_IntGt(benchmark::State& state) -> void {
        run_select_benchmark(
                state,
                [](auto& storage) {
                    return storage.template get_all<PersonRow, PersonHive>(orm::where(orm::c(&PersonRow::age) > 30));
                },
                [](PersonRow const& row) { return row.age > 30; },
                /*assert_full_count=*/false,
                1
        );
    }
    BENCHMARK(BM_Orm_Where_IntGt)->Name("Storm/WHERE/where_int_comparison_gt")->Arg(kWhereSeedRows)->ArgName("N");

    auto BM_Orm_Where_BoolEq(benchmark::State& state) -> void {
        run_select_benchmark(
                state,
                [](auto& storage) {
                    return storage.template get_all<PersonRow, PersonHive>(
                            orm::where(orm::c(&PersonRow::is_active) == true)
                    );
                },
                [](PersonRow const& row) { return row.is_active; },
                /*assert_full_count=*/false,
                1
        );
    }
    BENCHMARK(BM_Orm_Where_BoolEq)->Name("Storm/WHERE/where_bool_equality")->Arg(kWhereSeedRows)->ArgName("N");

    auto BM_Orm_Where_DoubleGe(benchmark::State& state) -> void {
        run_select_benchmark(
                state,
                [](auto& storage) {
                    return storage.template get_all<PersonRow, PersonHive>(
                            orm::where(orm::c(&PersonRow::salary) >= 50'000.0)
                    );
                },
                [](PersonRow const& row) { return row.salary >= 50'000.0; },
                /*assert_full_count=*/false,
                1
        );
    }
    BENCHMARK(BM_Orm_Where_DoubleGe)->Name("Storm/WHERE/where_double_comparison")->Arg(kWhereSeedRows)->ArgName("N");

    auto BM_Orm_Where_IntLt(benchmark::State& state) -> void {
        run_select_benchmark(
                state,
                [](auto& storage) {
                    return storage.template get_all<PersonRow, PersonHive>(orm::where(orm::c(&PersonRow::age) < 25));
                },
                [](PersonRow const& row) { return row.age < 25; },
                /*assert_full_count=*/false,
                1
        );
    }
    BENCHMARK(BM_Orm_Where_IntLt)->Name("Storm/WHERE/where_int_less_than")->Arg(kWhereSeedRows)->ArgName("N");

    auto BM_Orm_Select_All(benchmark::State& state) -> void {
        run_select_benchmark(
                state,
                [](auto& storage) { return storage.template get_all<PersonRow, PersonHive>(); },
                [](PersonRow const&) { return true; },
                /*assert_full_count=*/true,
                state.range(0)
        );
    }
    BENCHMARK(BM_Orm_Select_All)
            ->Name("Storm/SELECT/select")
            ->RangeMultiplier(10)
            ->Range(100, 100'000)
            ->Complexity(benchmark::oN)
            ->ArgName("N");

    // SELECT_JOIN — split out like anchors_raw_join.hpp.
#include "sqlite_orm_bench_join.hpp"

    // INSERT / UPDATE_PK / DELETE_PK — split out to keep this file short;
    // depends on everything above.
#include "sqlite_orm_bench_crud.hpp"

} // namespace

auto main(int argc, char** argv) -> int { // NOLINT(bugprone-exception-escape)
    // Runtime registration for the BATCH_STANDARD sweeps, as in anchors_raw.cpp.
    register_batch_standard("Storm/INSERT/insert", &BM_Orm_Insert);
    register_batch_standard("Storm/UPDATE_PK/update_pk", &BM_Orm_Update_Pk);
    register_batch_standard("Storm/DELETE_PK/delete_pk", &BM_Orm_Delete_Pk);

    benchmark::Initialize(&argc, argv);
    if (benchmark::ReportUnrecognizedArguments(argc, argv)) {
        return 1;
    }
    benchmark::RunSpecifiedBenchmarks();
    benchmark::Shutdown();
    return 0;
}
