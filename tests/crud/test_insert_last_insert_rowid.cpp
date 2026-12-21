// #968: on SQLite a plain single-row insert() of a model whose key the database
// generates reads the new id with sqlite3_last_insert_rowid() instead of
// `RETURNING <pk>`. PostgreSQL keeps RETURNING, the on_conflict() terminals keep
// RETURNING on both backends, and a key that is caller data (composite, UUID,
// primary_assigned) still returns nothing. The behaviour below must be the same on
// both backends; only the SQL text differs.

#include <gtest/gtest.h>
#include "test_db_helpers.h"
#include <meta>
#include <sqlite3.h>
#include <string>

import storm_defaults;
import storm_db_concept;
import storm_db_default_connection;
import storm_db_postgresql;
import storm_db_sqlite;
import storm_model;
import storm_orm_schema;
import storm_orm_statements_erase;
import storm_orm_statements_insert;
import storm_orm_statements_select;
import storm_orm_transaction;
import storm_orm_utilities;
import std;

#include "test_fixture.h"    // NOSONAR cpp:S954
#include "test_key_models.h" // NOSONAR cpp:S954

using storm::orm::statements::InsertStatement;
using storm::orm::statements::ReturnId;
using storm::orm::statements::SelectStatement;
using storm::test::key_models::KStock;
using storm::test::key_models::KTicket;

// A DB-generated key plus a unique column, so a duplicate makes the INSERT fail.
struct RowidItem {
    [[= storm::primary]] int        id{};
    [[= storm::unique]] std::string code;
    int                             qty{};
};

// The never-reuse opt-in (#379): SQLite AUTOINCREMENT, PostgreSQL identity.
struct RowidAutoIncItem {
    [[= storm::primary_autoincrement]] int id{};
    int                                    qty{};
};

namespace fields {
    inline constexpr auto RowidItem        = storm::fields_of<::RowidItem>;
    inline constexpr auto RowidAutoIncItem = storm::fields_of<::RowidAutoIncItem>;
} // namespace fields

template <typename ConnType>
class InsertLastInsertRowidTest
    : public StormTestFixture<RowidItem, ConnType, RowidAutoIncItem, KTicket, KStock, UuidPkModel> {
  public:
    using Error = typename ConnType::Error;

    static auto insert_item(std::string_view code, int qty) -> std::expected<std::int64_t, Error> {
        return (InsertStatement<RowidItem, ConnType>{})
                .query(RowidItem{.code = std::string{code}, .qty = qty})
                .execute();
    }

    // The row stored under `id`, or nullopt.
    static auto item_at(std::int64_t id) -> std::optional<RowidItem> {
        auto rows = (SelectStatement<RowidItem, ConnType>{}).where(fields::RowidItem.id == id).execute();
        if (!rows || rows->size() != 1) {
            return std::nullopt;
        }
        return *rows->begin();
    }

    static auto item_count() -> std::int64_t {
        auto count = (SelectStatement<RowidItem, ConnType>{}).all().count().execute();
        return count ? *count : -1;
    }
};

TYPED_TEST_SUITE(InsertLastInsertRowidTest, DatabaseTypes);

// The returned id names the row just written.
TYPED_TEST(InsertLastInsertRowidTest, ReturnedIdNamesTheInsertedRow) {
    auto id = this->insert_item("a", 7);
    static_assert(std::is_same_v<decltype(id), std::expected<std::int64_t, typename TypeParam::Error>>);
    ASSERT_TRUE(id.has_value()) << id.error().message();
    EXPECT_GT(*id, 0);

    const auto stored = this->item_at(*id);
    ASSERT_TRUE(stored.has_value());
    EXPECT_EQ(stored->code, "a");
    EXPECT_EQ(stored->qty, 7);
}

TYPED_TEST(InsertLastInsertRowidTest, ConsecutiveInsertsReturnIncreasingIds) {
    std::vector<std::int64_t> ids;
    for (const char* code : {"a", "b", "c"}) {
        auto id = this->insert_item(code, 1);
        ASSERT_TRUE(id.has_value()) << id.error().message();
        ids.push_back(*id);
    }
    EXPECT_LT(ids[0], ids[1]);
    EXPECT_LT(ids[1], ids[2]);
    const auto last = this->item_at(ids[2]);
    ASSERT_TRUE(last.has_value());
    EXPECT_EQ(last->code, "c");
}

// A failed INSERT reports the error; it never hands back the id of an earlier row,
// and the next insert's id is its own.
TYPED_TEST(InsertLastInsertRowidTest, FailedInsertReturnsErrorNotStaleId) {
    auto first = this->insert_item("dup", 1);
    ASSERT_TRUE(first.has_value()) << first.error().message();

    auto duplicate = this->insert_item("dup", 2);
    ASSERT_FALSE(duplicate.has_value()) << "a UNIQUE violation returned id " << *duplicate;
    EXPECT_EQ(this->item_count(), 1);

    auto next = this->insert_item("next", 3);
    ASSERT_TRUE(next.has_value()) << next.error().message();
    EXPECT_GT(*next, *first);
    const auto stored = this->item_at(*next);
    ASSERT_TRUE(stored.has_value());
    EXPECT_EQ(stored->code, "next");
}

// Ids returned inside an explicit transaction name the rows, and the rows stand after commit.
TYPED_TEST(InsertLastInsertRowidTest, InsideTransactionIdsNameTheRows) {
    auto txn = storm::begin(storm::db::DefaultConnection<TypeParam>::get());
    ASSERT_TRUE(txn.has_value()) << txn.error().message();

    auto first  = this->insert_item("t1", 10);
    auto second = this->insert_item("t2", 20);
    ASSERT_TRUE(first.has_value()) << first.error().message();
    ASSERT_TRUE(second.has_value()) << second.error().message();
    EXPECT_LT(*first, *second);
    ASSERT_TRUE(txn->commit().has_value());

    const auto stored_first  = this->item_at(*first);
    const auto stored_second = this->item_at(*second);
    ASSERT_TRUE(stored_first.has_value());
    ASSERT_TRUE(stored_second.has_value());
    EXPECT_EQ(stored_first->qty, 10);
    EXPECT_EQ(stored_second->qty, 20);
}

// A failed insert inside a transaction is an error there too; the transaction can still commit
// the rows that did go in, and their ids are the ones returned.
TYPED_TEST(InsertLastInsertRowidTest, InsideTransactionFailedInsertIsAnError) {
    if constexpr (storm::test::is_postgresql<TypeParam>()) {
        GTEST_SKIP() << "PostgreSQL aborts the whole transaction on a constraint error";
    } else {
        auto txn = storm::begin(storm::db::DefaultConnection<TypeParam>::get());
        ASSERT_TRUE(txn.has_value()) << txn.error().message();

        auto kept = this->insert_item("k", 1);
        ASSERT_TRUE(kept.has_value()) << kept.error().message();
        auto duplicate = this->insert_item("k", 2);
        ASSERT_FALSE(duplicate.has_value()) << "a UNIQUE violation returned id " << *duplicate;
        ASSERT_TRUE(txn->commit().has_value());

        EXPECT_EQ(this->item_count(), 1);
        const auto stored = this->item_at(*kept);
        ASSERT_TRUE(stored.has_value());
        EXPECT_EQ(stored->qty, 1);
    }
}

// An AFTER INSERT trigger that writes to another rowid table must not leak its rowid:
// SQLite restores last_insert_rowid when the trigger ends, so the id names the base row.
// The audit table is seeded past the base table's ids so a leaked id cannot match by chance.
TYPED_TEST(InsertLastInsertRowidTest, TriggerInsertIntoAnotherTableDoesNotLeakItsRowid) {
    if constexpr (storm::db::SupportsPgDialect<TypeParam>) {
        GTEST_SKIP() << "PostgreSQL reads the id through RETURNING";
    } else {
        auto conn = storm::db::DefaultConnection<TypeParam>::get();
        ASSERT_TRUE(conn->execute(R"(CREATE TABLE "rowid_audit" ("n" INTEGER PRIMARY KEY, "code" TEXT))"));
        ASSERT_TRUE(conn->execute(R"(INSERT INTO "rowid_audit" ("n", "code") VALUES (1000, 'seed'))"));
        ASSERT_TRUE(conn->execute(
                R"(CREATE TRIGGER "rowid_audit_trg" AFTER INSERT ON "rowiditem" )"
                R"(BEGIN INSERT INTO "rowid_audit" ("code") VALUES (NEW."code"); END)"
        ));

        auto id = this->insert_item("trig", 5);
        ASSERT_TRUE(id.has_value()) << id.error().message();
        EXPECT_LT(*id, 1000) << "got the audit table's rowid";

        const auto stored = this->item_at(*id);
        ASSERT_TRUE(stored.has_value());
        EXPECT_EQ(stored->code, "trig");
        EXPECT_EQ(stored->qty, 5);

        // The trigger did run: its row took the audit table's next rowid.
        sqlite3_stmt* raw = nullptr;
        ASSERT_EQ(
                sqlite3_prepare_v2(
                        conn->get(), R"(SELECT "code" FROM "rowid_audit" WHERE "n" = 1001)", -1, &raw, nullptr
                ),
                SQLITE_OK
        );
        const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> audit{raw, &sqlite3_finalize};
        ASSERT_EQ(sqlite3_step(audit.get()), SQLITE_ROW);
        EXPECT_EQ(std::string_view{reinterpret_cast<const char*>(sqlite3_column_text(audit.get(), 0))}, "trig");
    }
}

// AUTOINCREMENT: an id freed by a delete is not handed out again, and the returned id
// is the one the database actually stored.
TYPED_TEST(InsertLastInsertRowidTest, AutoincrementIdsAreNotReused) {
    using Stmt = InsertStatement<RowidAutoIncItem, TypeParam>;
    auto first = (Stmt{}).query(RowidAutoIncItem{.qty = 1}).execute();
    auto last  = (Stmt{}).query(RowidAutoIncItem{.qty = 2}).execute();
    ASSERT_TRUE(first.has_value()) << first.error().message();
    ASSERT_TRUE(last.has_value()) << last.error().message();
    EXPECT_LT(*first, *last);

    auto erased = (storm::orm::statements::EraseStatement<RowidAutoIncItem, TypeParam>{})
                          .query(RowidAutoIncItem{.id = static_cast<int>(*last)})
                          .execute();
    ASSERT_TRUE(erased.has_value()) << erased.error().message();

    auto again = (Stmt{}).query(RowidAutoIncItem{.qty = 3}).execute();
    ASSERT_TRUE(again.has_value()) << again.error().message();
    EXPECT_GT(*again, *last) << "AUTOINCREMENT must not reuse a deleted id";

    auto rows = (SelectStatement<RowidAutoIncItem, TypeParam>{}).where(fields::RowidAutoIncItem.id == *again).execute();
    ASSERT_TRUE(rows.has_value()) << rows.error().message();
    ASSERT_EQ(rows->size(), 1U);
    EXPECT_EQ(rows->begin()->qty, 3);
}

// The SQL text: SQLite's single-row insert has no RETURNING (the id comes from
// sqlite3_last_insert_rowid), PostgreSQL's is unchanged.
TYPED_TEST(InsertLastInsertRowidTest, SingleRowSqlReturnsOnlyOnPostgres) {
    const std::string sql = InsertStatement<RowidItem, TypeParam>::template SingleInsertQuery<ReturnId::Yes>::sql();
    const auto        to_sql_result = (InsertStatement<RowidItem, TypeParam>{}).query(RowidItem{.code = "x"}).to_sql();
    ASSERT_TRUE(to_sql_result.has_value()) << to_sql_result.error().message();
    const std::string to_sql  = *to_sql_result;
    const std::string no_id   = InsertStatement<RowidItem, TypeParam>::template SingleInsertQuery<ReturnId::No>::sql();
    constexpr auto    plain   = R"(INSERT INTO "rowiditem" ("code", "qty") VALUES (?, ?))";
    constexpr auto    with_id = R"(INSERT INTO "rowiditem" ("code", "qty") VALUES (?, ?) RETURNING "id")";

    EXPECT_EQ(no_id, plain);
    if constexpr (storm::db::SupportsPgDialect<TypeParam>) {
        EXPECT_EQ(sql, with_id);
        EXPECT_TRUE(to_sql.contains("RETURNING")) << to_sql;
    } else {
        EXPECT_EQ(sql, plain);
        EXPECT_FALSE(to_sql.contains("RETURNING")) << to_sql;
    }
}

// Batch insert with ids keeps RETURNING on both backends: last_insert_rowid only knows the last row.
TYPED_TEST(InsertLastInsertRowidTest, BatchWithIdsKeepsReturning) {
    const std::vector<RowidItem> items{{.code = "b1"}, {.code = "b2"}};
    const std::string            sql = (InsertStatement<RowidItem, TypeParam>{})
                                    .template query<ReturnId::Yes>(std::span<const RowidItem>(items))
                                    .sql();
    EXPECT_TRUE(sql.ends_with(R"( RETURNING "id")")) << sql;
}

// on_conflict() keeps RETURNING on both backends: after DO UPDATE / DO NOTHING
// sqlite3_last_insert_rowid does not report the affected row.
TYPED_TEST(InsertLastInsertRowidTest, UpsertKeepsReturningAndReportsTheAffectedRow) {
    using Stmt = InsertStatement<RowidItem, TypeParam>;
    const RowidItem probe{.code = "u"};
    EXPECT_TRUE((Stmt{}).query(probe)
                        .template on_conflict<fields::RowidItem.code>()
                        .template update<fields::RowidItem.qty>()
                        .sql()
                        .ends_with(R"( RETURNING "id")"));
    EXPECT_TRUE((Stmt{}).query(probe).template on_conflict<fields::RowidItem.code>().nothing().sql().ends_with(
            R"( RETURNING "id")"
    ));

    auto first = this->insert_item("u", 1);
    auto other = this->insert_item("v", 2);
    ASSERT_TRUE(first.has_value()) << first.error().message();
    ASSERT_TRUE(other.has_value()) << other.error().message();

    const RowidItem changed{.code = "u", .qty = 9};
    auto            updated = (Stmt{}).query(changed)
                           .template on_conflict<fields::RowidItem.code>()
                           .template update<fields::RowidItem.qty>()
                           .execute();
    ASSERT_TRUE(updated.has_value()) << updated.error().message();
    EXPECT_EQ(*updated, *first) << "DO UPDATE must report the updated row, not the last inserted one";
    const auto stored = this->item_at(*first);
    ASSERT_TRUE(stored.has_value());
    EXPECT_EQ(stored->qty, 9);
}

// Keys that are caller data are untouched: nothing to read back, no RETURNING, void result.
TYPED_TEST(InsertLastInsertRowidTest, CallerDataKeysReturnNothing) {
    using Error = typename TypeParam::Error;
    const KTicket     ticket{.id = 41, .title = "t"};
    const KStock      stock{.warehouse = 1, .sku = "s", .quantity = 2};
    const UuidPkModel doc{.name = "d"};

    auto ticket_result = (InsertStatement<KTicket, TypeParam>{}).query(ticket).execute();
    auto stock_result  = (InsertStatement<KStock, TypeParam>{}).query(stock).execute();
    auto doc_result    = (InsertStatement<UuidPkModel, TypeParam>{}).query(doc).execute();
    static_assert(std::is_same_v<decltype(ticket_result), std::expected<void, Error>>);
    static_assert(std::is_same_v<decltype(stock_result), std::expected<void, Error>>);
    static_assert(std::is_same_v<decltype(doc_result), std::expected<void, Error>>);
    ASSERT_TRUE(ticket_result.has_value()) << ticket_result.error().message();
    ASSERT_TRUE(stock_result.has_value()) << stock_result.error().message();
    ASSERT_TRUE(doc_result.has_value()) << doc_result.error().message();

    EXPECT_EQ(
            (InsertStatement<KTicket, TypeParam>::template SingleInsertQuery<ReturnId::No>::sql()),
            R"(INSERT INTO "kticket" ("id", "title") VALUES (?, ?))"
    );
    EXPECT_EQ(
            (InsertStatement<KStock, TypeParam>::template SingleInsertQuery<ReturnId::No>::sql()),
            R"(INSERT INTO "kstock" ("warehouse", "sku", "quantity") VALUES (?, ?, ?))"
    );
    EXPECT_EQ(
            (InsertStatement<UuidPkModel, TypeParam>::template SingleInsertQuery<ReturnId::No>::sql()),
            R"(INSERT INTO "uuidpkmodel" ("id", "name") VALUES (?, ?))"
    );
}
