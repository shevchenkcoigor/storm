#pragma once

// Storm/SELECT_JOIN/select_join raw anchor (#966) — the first JOIN anchor
// (#780 tracks the rest of the JOIN family). NOT a standalone compilation
// unit: textually included inside anchors_raw.cpp's unnamed namespace, after
// open_memory_db()/exec()/prepare()/step_done_or_die()/column_string() — do
// not #include it from anywhere else.
//
// Mirrors QueryBenchmark's select_join (benchmark_tests.yaml: FKMessage INNER
// JOIN User on the `sender` FK, dataset_standard): N users named "User{i+1}"
// aged 20 + i % 50, and N messages where message i (text "Message{i+1}") is
// sent by user (i % N) + 1 to user ((i + 1) % N) + 1 — QueryBenchmark::
// prepare_join_data, whose users get ids 1..N from a fresh table.

// Storm's DDL for User and FKMessage (models.hpp): a bare fk<> member becomes
// "<name>_id INTEGER NOT NULL REFERENCES <table>(id)", and every FK column also
// gets an index (BaseStatement::needs_index, base.cppm), named
// idx_<table>_<column> by SchemaStatement::create_indexes_if_not_exist.
constexpr auto kCreateUser          = R"(CREATE TABLE "user" ("id" INTEGER PRIMARY KEY, "name" TEXT NOT NULL, )"
                                      R"("age" INTEGER NOT NULL))";
constexpr auto kCreateFkMessage     = R"(CREATE TABLE "fkmessage" ("id" INTEGER PRIMARY KEY, )"
                                      R"("sender_id" INTEGER NOT NULL REFERENCES "user"("id"), )"
                                      R"("receiver_id" INTEGER NOT NULL REFERENCES "user"("id"), "text" TEXT NOT NULL))";
constexpr auto kCreateSenderIndex   = R"(CREATE INDEX "idx_fkmessage_sender_id" ON "fkmessage"("sender_id"))";
constexpr auto kCreateReceiverIndex = R"(CREATE INDEX "idx_fkmessage_receiver_id" ON "fkmessage"("receiver_id"))";

// The SELECT Storm emits for join<sender>().select(): the message's own
// columns, then the joined sender's. The receiver FK is neither joined nor
// selected, so it stays default-constructed in each result row.
constexpr auto kSelectJoin = R"(SELECT t1."id", t1."text", t2."id", t2."name", t2."age" FROM "fkmessage" t1 )"
                             R"(INNER JOIN "user" t2 ON t2."id" = t1."sender_id")";

// Storm's FKMessage result row: the FK members are whole User structs.
struct UserRow {
    int         id = 0;
    std::string name;
    int         age = 0;
};

struct MessageRow {
    int         id = 0;
    UserRow     sender;
    UserRow     receiver;
    std::string text;
};

// Seed N users and N messages in one transaction (setup, untimed).
auto seed_join(sqlite3* db, int n) -> void {
    exec(db, "BEGIN");
    sqlite3_stmt* user = prepare(db, R"(INSERT INTO "user"("name", "age") VALUES(?,?))");
    sqlite3_stmt* msg  = prepare(db, R"(INSERT INTO "fkmessage"("sender_id", "receiver_id", "text") VALUES(?,?,?))");
    for (int i = 0; i < n; ++i) {
        const std::string name = std::format("User{}", i + 1);
        sqlite3_bind_text(user, 1, name.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(user, 2, 20 + (i % 50));
        step_done_or_die(db, user, "seed user step");
        sqlite3_reset(user);
    }
    for (int i = 0; i < n; ++i) {
        const std::string text = std::format("Message{}", i + 1);
        sqlite3_bind_int(msg, 1, (i % n) + 1);
        sqlite3_bind_int(msg, 2, ((i + 1) % n) + 1);
        sqlite3_bind_text(msg, 3, text.c_str(), -1, SQLITE_TRANSIENT);
        step_done_or_die(db, msg, "seed message step");
        sqlite3_reset(msg);
    }
    sqlite3_finalize(user);
    sqlite3_finalize(msg);
    exec(db, "COMMIT");
}

// Storm/SELECT_JOIN/select_join/N:<n> — the join query stepped to exhaustion,
// each row materialized into a plf::hive<MessageRow> as Storm's select()
// fills a plf::hive<FKMessage>.
auto BM_Raw_Select_Join(benchmark::State& state) -> void {
    int const n  = static_cast<int>(state.range(0));
    sqlite3*  db = open_memory_db();
    // Storm turns referential integrity on for every connection (#412).
    exec(db, "PRAGMA foreign_keys = ON");
    exec(db, kCreateUser);
    exec(db, kCreateFkMessage);
    exec(db, kCreateSenderIndex);
    exec(db, kCreateReceiverIndex);
    seed_join(db, n);
    sqlite3_stmt* sel = prepare(db, kSelectJoin);

    // NOLINTNEXTLINE(clang-analyzer-deadcode.DeadStores) -- Google Benchmark loop idiom: `_` is the iteration token, never read
    for (auto _ : state) {
        plf::hive<MessageRow> results;
        while (sqlite3_step(sel) == SQLITE_ROW) {
            MessageRow row{
                    .id = sqlite3_column_int(sel, 0),
                    .sender =
                            UserRow{
                                    .id   = sqlite3_column_int(sel, 2),
                                    .name = column_string(sel, 3),
                                    .age  = sqlite3_column_int(sel, 4),
                            },
                    .receiver = UserRow{},
                    .text     = column_string(sel, 1),
            };
            results.insert(std::move(row));
        }
        benchmark::DoNotOptimize(results);
        sqlite3_reset(sel);
        if (static_cast<int>(results.size()) != n) {
            die(db, "select_join row count mismatch");
        }
    }
    state.SetItemsProcessed(static_cast<std::int64_t>(state.iterations()) * n);
    state.SetComplexityN(state.range(0));

    sqlite3_finalize(sel);
    sqlite3_close(db);
}
BENCHMARK(BM_Raw_Select_Join)
        ->Name("Storm/SELECT_JOIN/select_join")
        ->RangeMultiplier(10)
        ->Range(100, 100'000)
        ->Complexity(benchmark::oN)
        ->ArgName("N");
