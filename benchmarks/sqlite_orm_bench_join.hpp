#pragma once

// Storm/SELECT_JOIN/select_join through sqlite_orm (#966). NOT a standalone
// compilation unit: textually included inside sqlite_orm_bench.cpp's unnamed
// namespace, after its helpers — do not #include it from anywhere else.
//
// Mirrors QueryBenchmark's select_join (benchmark_tests.yaml: FKMessage INNER
// JOIN User on the `sender` FK) and BM_Raw_Select_Join (anchors_raw_join.hpp):
// N users, N messages, message i sent by user (i % N) + 1 to user
// ((i + 1) % N) + 1. Storm's join SELECT reads the message's own columns
// (id, text) and the joined sender's columns; the receiver FK is not joined
// and stays default-constructed in every result row.

// sqlite_orm maps a table to a flat struct, so the FK columns are plain ints.
struct OrmUser {
    int         id = 0;
    std::string name;
    int         age = 0;
};

struct OrmMessage {
    int         id          = 0;
    int         sender_id   = 0;
    int         receiver_id = 0;
    std::string text;
};

// The result row: the same nested shape as Storm's FKMessage (id, sender,
// receiver, text). sqlite_orm builds it with struct_<JoinedMessage>(columns...),
// i.e. direct-list-initialization from the five selected columns — hence the
// constructor. Unlike get_all, select() has no container parameter: the rows
// come back in a std::vector, not the plf::hive Storm and the raw anchor fill.
struct JoinedMessage {
    int         id = 0;
    OrmUser     sender;
    OrmUser     receiver;
    std::string text;

    JoinedMessage(int id_, std::string text_, int sender_id, std::string sender_name, int sender_age)
        : id(id_), sender{.id = sender_id, .name = std::move(sender_name), .age = sender_age}, text(std::move(text_)) {}
};

// Same tables, constraints and FK-column indexes as Storm's DDL for
// User/FKMessage (kCreateFkMessage and its two indexes in anchors_raw_join.hpp;
// sqlite_orm wants index definitions before the tables). sqlite_orm
// writes the two FKs as table-level FOREIGN KEY clauses where Storm writes
// column-level REFERENCES — the same constraint. sqlite_orm switches on
// PRAGMA foreign_keys for a schema with FKs, as Storm's connection does.
auto make_join_storage() {
    return orm::make_storage(
            ":memory:",
            orm::make_index("idx_fkmessage_sender_id", &OrmMessage::sender_id),
            orm::make_index("idx_fkmessage_receiver_id", &OrmMessage::receiver_id),
            orm::make_table(
                    "user",
                    orm::make_column("id", &OrmUser::id, orm::primary_key()),
                    orm::make_column("name", &OrmUser::name),
                    orm::make_column("age", &OrmUser::age)
            ),
            orm::make_table(
                    "fkmessage",
                    orm::make_column("id", &OrmMessage::id, orm::primary_key()),
                    orm::make_column("sender_id", &OrmMessage::sender_id),
                    orm::make_column("receiver_id", &OrmMessage::receiver_id),
                    orm::make_column("text", &OrmMessage::text),
                    orm::foreign_key(&OrmMessage::sender_id).references(&OrmUser::id),
                    orm::foreign_key(&OrmMessage::receiver_id).references(&OrmUser::id)
            )
    );
}

auto BM_Orm_Select_Join(benchmark::State& state) -> void {
    int const n       = static_cast<int>(state.range(0));
    auto      storage = make_join_storage();
    storage.sync_schema();

    std::vector<OrmUser> users;
    users.reserve(static_cast<std::size_t>(n));
    std::vector<OrmMessage> messages;
    messages.reserve(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
        users.push_back(OrmUser{.name = std::format("User{}", i + 1), .age = 20 + (i % 50)});
        messages.push_back(
                OrmMessage{
                        .sender_id   = (i % n) + 1,
                        .receiver_id = ((i + 1) % n) + 1,
                        .text        = std::format("Message{}", i + 1)
                }
        );
    }
    seed_rows(storage, users);
    seed_rows(storage, messages);

    auto stmt = storage.prepare(
            orm::select(
                    orm::struct_<JoinedMessage>(
                            &OrmMessage::id, &OrmMessage::text, &OrmUser::id, &OrmUser::name, &OrmUser::age
                    ),
                    orm::inner_join<OrmUser>(orm::on(orm::c(&OrmUser::id) == &OrmMessage::sender_id))
            )
    );

    // NOLINTNEXTLINE(clang-analyzer-deadcode.DeadStores) -- Google Benchmark loop idiom: `_` is the iteration token, never read
    for (auto _ : state) {
        auto rows = storage.execute(stmt);
        benchmark::DoNotOptimize(rows);
        if (rows.size() != static_cast<std::size_t>(n)) {
            die("select_join row count mismatch");
        }
    }
    report_items(state, n);
}
BENCHMARK(BM_Orm_Select_Join)
        ->Name("Storm/SELECT_JOIN/select_join")
        ->RangeMultiplier(10)
        ->Range(100, 100'000)
        ->Complexity(benchmark::oN)
        ->ArgName("N");
