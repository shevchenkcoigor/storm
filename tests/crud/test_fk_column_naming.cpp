#include <gtest/gtest.h>
#include <meta>

#include "test_db_helpers.h"

import storm;
import storm_orm_statements_upsert_grammar; // UpsertGrammar — not re-exported by `storm`
import storm_orm_statements_join;           // JoinStatement / JoinType — not re-exported by `storm`
import std;

#include "../../shared/models/person.h" // NOSONAR cpp:S954 — Person, the FK target of StockEntry
#include "test_fixture.h"

// Must follow person.h: StockEntry's FK part names Person.
#include "test_composite_pk_models.h" // NOSONAR cpp:S954

// ── FK column naming: #898, #934, #831 ──────────────────────────────────────────────
// An FK member's SQL column is "<member>_id" for a single-column target, and
// "<member>_<part>" per key part for a composite one. Three writers spelled the bare
// member (or "<member>_id" for a composite target) instead:
//   #898 — the field-level unique index of a `unique` FK, and the missing UNIQUE;
//   #934 — the ON CONFLICT target and Index<>/UniqueIndex<> for a composite FK;
//   #831 — the target side of an FK JOIN onto a composite key with an FK key part.
// Each case below runs the real DDL and DML on both backends: the SQL-text checks alone
// are what let these ship.

using storm::QuerySet;
using storm::orm::statements::UpsertGrammar;

namespace stmt = storm::orm::statements;

namespace {

    // Creates Person (the root FK target) and seeds two people, ids 1 and 2. The model
    // under test is created by each test itself, so a broken DDL shows up as the
    // database's own error message rather than a fixture failure.
    template <typename ConnType> class FkColumnNamingTest : public StormTestFixture<Person, ConnType> {
      public:
        auto on_after_setup(const std::shared_ptr<ConnType>& /*conn*/) -> void override {
            QuerySet<Person, ConnType> people;
            for (int i = 1; i <= 2; ++i) {
                const Person person{.name = storm::test::numbered("P", i), .age = 30};
                ASSERT_TRUE(people.insert(person).execute().has_value());
            }
        }

        template <typename Model> static auto create() -> std::expected<void, typename ConnType::Error> {
            return SchemaStatement<Model>::create_table_if_not_exists(storm::db::DefaultConnection<ConnType>::get());
        }

        static auto seed_order_lines() -> void {
            QuerySet<OrderLine, ConnType> lines;
            ASSERT_TRUE(lines.insert(OrderLine{.order_id = 5, .product_id = 12, .quantity = 1, .note = "a"}).execute());
            ASSERT_TRUE(lines.insert(OrderLine{.order_id = 5, .product_id = 99, .quantity = 2, .note = "b"}).execute());
        }

        // Checks an upsert that collided with `first` updated that row in place, and
        // returns the table's rows (the tests seed two).
        template <typename Model>
        static auto rows_after_upsert(
                QuerySet<Model, ConnType>& qs, const auto& upserted, const auto& first, std::vector<Model>& out
        ) -> void {
            ASSERT_TRUE(upserted.has_value()) << upserted.error().message();
            EXPECT_EQ(upserted.value(), first.value());
            auto rows = qs.select().execute();
            ASSERT_TRUE(rows.has_value()) << rows.error().message();
            out.assign(rows->begin(), rows->end());
            ASSERT_EQ(out.size(), 2U);
        }

        static auto seed_stock_entries() -> void {
            QuerySet<StockEntry, ConnType> entries;
            ASSERT_TRUE(entries.insert(StockEntry{.warehouse = Person{.id = 1}, .sku = 10, .qty = 5}).execute());
            ASSERT_TRUE(entries.insert(StockEntry{.warehouse = Person{.id = 2}, .sku = 10, .qty = 9}).execute());
        }
    };

} // namespace

TYPED_TEST_SUITE(FkColumnNamingTest, DatabaseTypes);

// ── #898: a `unique` FK to a COMPOSITE-PK target ────────────────────────────────────

TEST(FkColumnNamingSqlTest, UniqueCompositeFkIndexListsEveryKeyPart) {
    const auto& indexes = SchemaStatement<UniqueLineTicket>::create_index_sql();
    ASSERT_EQ(indexes.size(), 1U);
    EXPECT_EQ(
            indexes[0],
            R"(CREATE UNIQUE INDEX IF NOT EXISTS "idx_uniquelineticket_line" ON "uniquelineticket"("line_order_id", "line_product_id"))"
    );
}

TEST(FkColumnNamingSqlTest, UniqueCompositeFkTableCarriesUniqueConstraint) {
    const std::string& ddl = storm::create_table_sql<UniqueLineTicket>();
    EXPECT_TRUE(ddl.contains(R"(UNIQUE ("line_order_id", "line_product_id"))")) << ddl;
    const std::string& pg_ddl = storm::create_table_sql<UniqueLineTicket, storm::orm::schema::Dialect::PostgreSQL>();
    EXPECT_TRUE(pg_ddl.contains(R"(UNIQUE ("line_order_id", "line_product_id"))")) << pg_ddl;
}

TYPED_TEST(FkColumnNamingTest, UniqueCompositeFkRejectsDuplicateAndUpserts) {
    auto created = TestFixture::template create<UniqueLineTicket>(); // creates OrderLine first
    ASSERT_TRUE(created.has_value()) << created.error().message();
    ASSERT_NO_FATAL_FAILURE(this->seed_order_lines());

    const OrderLine                       line{.order_id = 5, .product_id = 12};
    QuerySet<UniqueLineTicket, TypeParam> qs;
    auto                                  first = qs.insert(UniqueLineTicket{.line = line, .label = "a"}).execute();
    ASSERT_TRUE(first.has_value()) << first.error().message();
    // A ticket for the OTHER line sharing order_id 5 is not a duplicate.
    const OrderLine other{.order_id = 5, .product_id = 99};
    ASSERT_TRUE(qs.insert(UniqueLineTicket{.line = other, .label = "o"}).execute().has_value());

    EXPECT_FALSE(qs.insert(UniqueLineTicket{.line = line, .label = "dup"}).execute().has_value())
            << "the database accepted a duplicate value of a unique FK";

    auto upserted = qs.insert(UniqueLineTicket{.line = line, .label = "b"})
                            .template on_conflict<fields::UniqueLineTicket.line>()
                            .template update<fields::UniqueLineTicket.label>()
                            .execute();
    std::vector<UniqueLineTicket> rows;
    ASSERT_NO_FATAL_FAILURE(this->rows_after_upsert(qs, upserted, first, rows));
    for (const auto& row : rows) {
        EXPECT_EQ(row.label, row.line.product_id == 12 ? "b" : "o");
    }
}

// ── #934: ON CONFLICT target and Index<>/UniqueIndex<> over a composite FK ──────────

TEST(FkColumnNamingSqlTest, ConflictTargetExpandsCompositeFk) {
    EXPECT_EQ(
            std::string(UpsertGrammar<UniqueLineTicket>::build_conflict_target<^^UniqueLineTicket::line>()),
            R"(("line_order_id", "line_product_id"))"
    );
    EXPECT_EQ(
            std::string(
                    UpsertGrammar<IndexedLineTicket>::
                            build_conflict_target<^^IndexedLineTicket::line, ^^IndexedLineTicket::label>()
            ),
            R"(("line_order_id", "line_product_id", "label"))"
    );
}

TEST(FkColumnNamingSqlTest, CompositeIndexesExpandCompositeFk) {
    const auto& indexes = SchemaStatement<IndexedLineTicket>::create_index_sql();
    ASSERT_EQ(indexes.size(), 3U);
    // The member's own FK index (unchanged by #934), then the two declared indexes.
    EXPECT_EQ(
            indexes[0],
            R"(CREATE INDEX IF NOT EXISTS "idx_indexedlineticket_line" ON "indexedlineticket"("line_order_id", "line_product_id"))"
    );
    EXPECT_EQ(
            indexes[1],
            R"(CREATE UNIQUE INDEX IF NOT EXISTS "idx_indexedlineticket_line_label" ON "indexedlineticket"("line_order_id", "line_product_id", "label"))"
    );
    EXPECT_EQ(
            indexes[2],
            R"(CREATE INDEX IF NOT EXISTS "idx_indexedlineticket_batch_line" ON "indexedlineticket"("batch", "line_order_id", "line_product_id"))"
    );
}

TYPED_TEST(FkColumnNamingTest, UniqueIndexOverCompositeFkRejectsDuplicateAndUpserts) {
    auto created = TestFixture::template create<IndexedLineTicket>(); // creates OrderLine first
    ASSERT_TRUE(created.has_value()) << created.error().message();
    ASSERT_NO_FATAL_FAILURE(this->seed_order_lines());

    const OrderLine                        line{.order_id = 5, .product_id = 12};
    QuerySet<IndexedLineTicket, TypeParam> qs;
    auto first = qs.insert(IndexedLineTicket{.line = line, .label = "x", .batch = 1}).execute();
    ASSERT_TRUE(first.has_value()) << first.error().message();
    // Same line, different label: not a duplicate of the (line, label) index.
    ASSERT_TRUE(qs.insert(IndexedLineTicket{.line = line, .label = "y", .batch = 1}).execute().has_value());

    EXPECT_FALSE(qs.insert(IndexedLineTicket{.line = line, .label = "x", .batch = 2}).execute().has_value())
            << "the database accepted a duplicate of UniqueIndex<line, label>";

    auto upserted = qs.insert(IndexedLineTicket{.line = line, .label = "x", .batch = 7})
                            .template on_conflict<fields::IndexedLineTicket.line, fields::IndexedLineTicket.label>()
                            .template update<fields::IndexedLineTicket.batch>()
                            .execute();
    std::vector<IndexedLineTicket> rows;
    ASSERT_NO_FATAL_FAILURE(this->rows_after_upsert(qs, upserted, first, rows));
    for (const auto& row : rows) {
        EXPECT_EQ(row.batch, row.label == "x" ? 7 : 1);
    }
}

// ── #831: FK JOIN onto a composite key whose part is itself an FK ───────────────────

TEST(FkColumnNamingSqlTest, JoinOnClauseNamesTargetFkPartColumn) {
    using JS = stmt::
            JoinStatement<StockMovement, storm::db::sqlite::Connection, stmt::JoinType::Inner, ^^StockMovement::entry>;
    EXPECT_TRUE(
            JS::get_complete_sql().contains(
                    R"( INNER JOIN "stockentry" t2 ON t2."warehouse_id" = t1."entry_warehouse" AND t2."sku" = t1."entry_sku")"
            )
    ) << JS::get_complete_sql();
}

// The local columns the ON clause names ("entry_warehouse", "entry_sku") are the ones
// the DDL creates.
TEST(FkColumnNamingSqlTest, StockMovementDdlLocalColumns) {
    const std::string& ddl = storm::create_table_sql<StockMovement>();
    EXPECT_TRUE(ddl.contains(R"("entry_warehouse" INTEGER NOT NULL, "entry_sku" INTEGER NOT NULL)")) << ddl;
    EXPECT_TRUE(ddl.contains(
            R"(FOREIGN KEY ("entry_warehouse", "entry_sku") REFERENCES "stockentry"("warehouse_id", "sku"))"
    )) << ddl;
}

TYPED_TEST(FkColumnNamingTest, JoinOntoCompositeKeyWithFkPart) {
    auto created = TestFixture::template create<StockMovement>();
    ASSERT_TRUE(created.has_value()) << created.error().message();
    ASSERT_NO_FATAL_FAILURE(this->seed_stock_entries());

    QuerySet<StockMovement, TypeParam> qs;
    ASSERT_TRUE(qs.insert(StockMovement{.entry = StockEntry{.warehouse = Person{.id = 1}, .sku = 10}, .delta = 3})
                        .execute()
                        .has_value());
    ASSERT_TRUE(qs.insert(StockMovement{.entry = StockEntry{.warehouse = Person{.id = 2}, .sku = 10}, .delta = -4})
                        .execute()
                        .has_value());

    auto results = qs.template join<fields::StockMovement.entry>().select().execute();
    ASSERT_TRUE(results.has_value()) << results.error().message();
    ASSERT_EQ(results->size(), 2U);
    for (const auto& movement : *results) {
        // Both entries share sku 10: each movement must reach its OWN warehouse's row.
        EXPECT_EQ(movement.entry.sku, 10);
        EXPECT_EQ(movement.entry.qty, movement.delta == 3 ? 5 : 9);
        EXPECT_EQ(movement.entry.warehouse.id, movement.delta == 3 ? 1 : 2);
    }
}

TYPED_TEST(FkColumnNamingTest, LeftJoinOntoCompositeKeyWithFkPart) {
    auto created = TestFixture::template create<OptionalStockMovement>();
    ASSERT_TRUE(created.has_value()) << created.error().message();
    ASSERT_NO_FATAL_FAILURE(this->seed_stock_entries());

    QuerySet<OptionalStockMovement, TypeParam> qs;
    ASSERT_TRUE(
            qs.insert(OptionalStockMovement{.entry = StockEntry{.warehouse = Person{.id = 2}, .sku = 10}, .delta = 1})
                    .execute()
                    .has_value()
    );
    ASSERT_TRUE(qs.insert(OptionalStockMovement{.entry = std::nullopt, .delta = 2}).execute().has_value());

    auto results = qs.template left_join<fields::OptionalStockMovement.entry>().select().execute();
    ASSERT_TRUE(results.has_value()) << results.error().message();
    ASSERT_EQ(results->size(), 2U);
    for (const auto& movement : *results) {
        if (movement.delta == 1) {
            ASSERT_TRUE(movement.entry.has_value());
            EXPECT_EQ(movement.entry->warehouse.id, 2);
            EXPECT_EQ(movement.entry->qty, 9);
        } else {
            EXPECT_FALSE(movement.entry.has_value());
        }
    }
}

// A plain select reads the composite FK back through BaseStatement's extractor
// (extract_fk_parts -> extract_one_fk_part), whose FK-part branch rebuilds
// entry.warehouse from the "entry_warehouse" column. The join tests above read the
// base row through the join extractor instead, so they never reach it.
TYPED_TEST(FkColumnNamingTest, SelectRoundTripsCompositeFkWithFkPart) {
    auto created = TestFixture::template create<StockMovement>();
    ASSERT_TRUE(created.has_value()) << created.error().message();
    ASSERT_NO_FATAL_FAILURE(this->seed_stock_entries());

    QuerySet<StockMovement, TypeParam> qs;
    ASSERT_TRUE(qs.insert(StockMovement{.entry = StockEntry{.warehouse = Person{.id = 2}, .sku = 10}, .delta = 6})
                        .execute()
                        .has_value());

    auto results = qs.select().execute();
    ASSERT_TRUE(results.has_value()) << results.error().message();
    ASSERT_EQ(results->size(), 1U);
    const auto& movement = *results->begin();
    EXPECT_EQ(movement.entry.warehouse.id, 2);
    EXPECT_EQ(movement.entry.sku, 10);
    EXPECT_EQ(movement.delta, 6);
}

TYPED_TEST(FkColumnNamingTest, SelectRoundTripsOptionalCompositeFkWithFkPart) {
    auto created = TestFixture::template create<OptionalStockMovement>();
    ASSERT_TRUE(created.has_value()) << created.error().message();
    ASSERT_NO_FATAL_FAILURE(this->seed_stock_entries());

    QuerySet<OptionalStockMovement, TypeParam> qs;
    ASSERT_TRUE(
            qs.insert(OptionalStockMovement{.entry = StockEntry{.warehouse = Person{.id = 1}, .sku = 10}, .delta = 1})
                    .execute()
                    .has_value()
    );
    ASSERT_TRUE(qs.insert(OptionalStockMovement{.entry = std::nullopt, .delta = 2}).execute().has_value());

    auto results = qs.select().execute();
    ASSERT_TRUE(results.has_value()) << results.error().message();
    ASSERT_EQ(results->size(), 2U);
    for (const auto& movement : *results) {
        if (movement.delta == 1) {
            ASSERT_TRUE(movement.entry.has_value());
            EXPECT_EQ(movement.entry->warehouse.id, 1);
            EXPECT_EQ(movement.entry->sku, 10);
        } else {
            EXPECT_FALSE(movement.entry.has_value());
        }
    }
}
