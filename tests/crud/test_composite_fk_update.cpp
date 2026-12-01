#include <gtest/gtest.h>
#include <meta>

#include "test_db_helpers.h"

import storm;
import std;
import storm_orm_statements_update;         // detail::UpdateQueryBase — not re-exported by `storm`
import storm_orm_statements_update_grammar; // UpdateGrammar — not re-exported by `storm`
import storm_orm_statements_upsert_grammar; // UpsertGrammar — not re-exported by `storm`

#include "../../shared/models/message.h" // NOSONAR cpp:S954 — single-column FK control (Message::sender)
#include "../../shared/models/person.h"
#include "test_fixture.h"

// Must follow person.h: the composite-PK model header names storm:: annotations.
#include "test_composite_pk_models.h" // NOSONAR cpp:S954
using storm::QuerySet;
using storm::orm::statements::UpdateStatement;

// ── #899: UPDATE / upsert SET clause over an FK to a composite-PK target ────
// An FK whose target has an N-part primary key occupies N columns
// ("<member>_<part>", #504), and bind_fk_field_at_index binds N values for it. The
// SET writers must therefore name every part column — not "<member>_id", which no
// table has. Every test writes through the statement and reads the row back, and the
// two target-key parts always carry DIFFERENT values, so a swapped part order in the
// SET list (or in the bind sequence) stores a different row than the one asserted.

// Upsert needs a conflict target a composite-FK model can name: Shipment's key is
// DB-generated (not a valid target) and it has no unique column, so these two carry a
// unique `code`. The FK points at OrderLine's (order_id, product_id) key.
struct LineTicket {
    [[= storm::primary]] int        id{};
    [[= storm::fk<>]] OrderLine     line;
    [[= storm::unique]] std::string code;
    std::string                     carrier;
};

struct OptionalLineTicket {
    [[= storm::primary]] int                   id{};
    [[= storm::fk<>]] std::optional<OrderLine> line;
    [[= storm::unique]] std::string            code;
};

namespace fields {
    struct LineTicketT;
    consteval {
        std::meta::define_aggregate(^^LineTicketT, storm::field_specs_for(^^LineTicket));
    }
    inline constexpr LineTicketT LineTicket{};

    struct OptionalLineTicketT;
    consteval {
        std::meta::define_aggregate(^^OptionalLineTicketT, storm::field_specs_for(^^OptionalLineTicket));
    }
    inline constexpr OptionalLineTicketT OptionalLineTicket{};
} // namespace fields

// clang-tidy's readability-implicit-bool-conversion mis-fires on the GTest
// streamed-message idiom `EXPECT_*(...) << "literal"`. Band the whole file.
// NOLINTBEGIN(readability-implicit-bool-conversion)

namespace {

    // Two target rows whose key parts share no value with each other or across parts.
    const OrderLineWithShipments kLineA{.order_id = 7, .product_id = 300, .quantity = 1, .note = "a"};
    const OrderLineWithShipments kLineB{.order_id = 9, .product_id = 500, .quantity = 2, .note = "b"};
    const OrderLine              kOrderA{.order_id = 11, .product_id = 610, .quantity = 1, .note = "a"};
    const OrderLine              kOrderB{.order_id = 13, .product_id = 820, .quantity = 2, .note = "b"};

    template <typename Model, typename ConnType> auto insert_ok(const Model& row) -> bool {
        QuerySet<Model, ConnType> qs;
        return qs.insert(row).execute().has_value();
    }

    template <typename Model, typename ConnType> auto insert_id(const Model& row) -> int {
        QuerySet<Model, ConnType> qs;
        auto                      id = qs.insert(row).execute();
        EXPECT_TRUE(id.has_value()) << (id.has_value() ? std::string_view{} : id.error().message());
        return id.has_value() ? static_cast<int>(*id) : -1;
    }

    // The single row of Model whose id is `row_id` (asserts exactly one).
    template <typename Model, typename ConnType, auto IdSelector> auto fetch(int row_id) -> Model {
        const QuerySet<Model, ConnType> qs;
        auto                            rows = qs.where(IdSelector == row_id).select().execute();
        EXPECT_TRUE(rows.has_value());
        EXPECT_EQ(rows.value().size(), 1U);
        return rows.value().empty() ? Model{} : *rows.value().begin();
    }

    template <typename ConnType> class CompositeFkUpdateTest : public StormTestFixture<Shipment, ConnType> {
      public:
        auto on_after_setup(const std::shared_ptr<ConnType>& /*conn*/) -> void override {
            ASSERT_TRUE((insert_ok<OrderLineWithShipments, ConnType>(kLineA)));
            ASSERT_TRUE((insert_ok<OrderLineWithShipments, ConnType>(kLineB)));
        }
        static auto get(int row_id) -> Shipment {
            return fetch<Shipment, ConnType, fields::Shipment.id>(row_id);
        }
    };

    template <typename ConnType>
    class OptionalCompositeFkUpdateTest : public StormTestFixture<OptionalShipment, ConnType, OrderLineWithShipments> {
      public:
        auto on_after_setup(const std::shared_ptr<ConnType>& /*conn*/) -> void override {
            ASSERT_TRUE((insert_ok<OrderLineWithShipments, ConnType>(kLineA)));
            ASSERT_TRUE((insert_ok<OrderLineWithShipments, ConnType>(kLineB)));
        }
        static auto get(int row_id) -> OptionalShipment {
            return fetch<OptionalShipment, ConnType, fields::OptionalShipment.id>(row_id);
        }
    };

    template <typename ConnType>
    class CompositeFkUpsertTest : public StormTestFixture<LineTicket, ConnType, OptionalLineTicket> {
      public:
        auto on_after_setup(const std::shared_ptr<ConnType>& /*conn*/) -> void override {
            ASSERT_TRUE((insert_ok<OrderLine, ConnType>(kOrderA)));
            ASSERT_TRUE((insert_ok<OrderLine, ConnType>(kOrderB)));
        }
        static auto ticket(std::string_view code) -> LineTicket {
            const QuerySet<LineTicket, ConnType> qs;
            auto rows = qs.where(fields::LineTicket.code == std::string(code)).select().execute();
            EXPECT_TRUE(rows.has_value());
            EXPECT_EQ(rows.value().size(), 1U);
            return rows.value().empty() ? LineTicket{} : *rows.value().begin();
        }
        static auto optional_ticket(std::string_view code) -> OptionalLineTicket {
            const QuerySet<OptionalLineTicket, ConnType> qs;
            auto rows = qs.where(fields::OptionalLineTicket.code == std::string(code)).select().execute();
            EXPECT_TRUE(rows.has_value());
            EXPECT_EQ(rows.value().size(), 1U);
            return rows.value().empty() ? OptionalLineTicket{} : *rows.value().begin();
        }
    };

} // namespace

TYPED_TEST_SUITE(CompositeFkUpdateTest, DatabaseTypes);
TYPED_TEST_SUITE(OptionalCompositeFkUpdateTest, DatabaseTypes);
TYPED_TEST_SUITE(CompositeFkUpsertTest, DatabaseTypes);

// ── SQL text ────────────────────────────────────────────────────────────────

TYPED_TEST(CompositeFkUpdateTest, WholeRowUpdateSqlNamesEveryPartColumn) {
    EXPECT_EQ(
            (storm::orm::statements::detail::UpdateQueryBase<Shipment>::sql()),
            R"(UPDATE "shipment" SET "line_order_id"=?, "line_product_id"=?, "carrier"=? WHERE "id" = ?)"
    );
}

TYPED_TEST(CompositeFkUpdateTest, ConditionalUpdateSqlNamesEveryPartColumn) {
    const Shipment proto{.line = kLineB};
    auto           sql = QuerySet<Shipment, TypeParam>{}
                       .where(fields::Shipment.carrier == "DHL")
                       .template update<fields::Shipment.line>(proto)
                       .to_sql();
    ASSERT_TRUE(sql.has_value()) << sql.error().message();
    // expanded_sql() quotes the inlined values on PostgreSQL ('9') but not on SQLite (9),
    // so strip quotes before comparing: the assertion is about column names and order.
    std::string unquoted = *sql;
    std::erase(unquoted, '\'');
    EXPECT_TRUE(unquoted.starts_with(R"(UPDATE "shipment" SET "line_order_id"=9, "line_product_id"=500 WHERE )"))
            << *sql;
}

TYPED_TEST(CompositeFkUpsertTest, UpsertSqlNamesEveryPartColumn) {
    const LineTicket  row{.line = kOrderA, .code = "T1", .carrier = "DHL"};
    const std::string sql = QuerySet<LineTicket, TypeParam>{}
                                    .insert(row)
                                    .template on_conflict<fields::LineTicket.code>()
                                    .template update<fields::LineTicket.line, fields::LineTicket.carrier>()
                                    .sql();
    EXPECT_TRUE(sql.ends_with(
            R"( ON CONFLICT ("code") DO UPDATE SET "line_order_id"=excluded."line_order_id", )"
            R"("line_product_id"=excluded."line_product_id", "carrier"=excluded."carrier" RETURNING "id")"
    )) << sql;
}

// Single-column FK control: the per-part SET writer must collapse to exactly the
// pre-#899 "<member>_id" spelling when the target has a one-column key.
TEST(SingleColumnFkSetClause, ConditionalAndExcludedSetTextUnchanged) {
    using storm::orm::statements::UpdateGrammar;
    using storm::orm::statements::UpsertGrammar;
    constexpr auto update_set = UpdateGrammar<Message>::build_conditional_set_clause<^^Message::sender>();
    EXPECT_EQ(std::string(update_set), R"("sender_id"=?)");
    constexpr auto upsert_set = UpsertGrammar<Message>::build_excluded_set_clause<^^Message::sender>();
    EXPECT_EQ(std::string(upsert_set), R"("sender_id"=excluded."sender_id")");
}

// ── Whole-row UPDATE (single object and batch span) ─────────────────────────

TYPED_TEST(CompositeFkUpdateTest, WholeRowUpdateRewritesBothPartColumns) {
    const int id = insert_id<Shipment, TypeParam>(Shipment{.line = kLineA, .carrier = "DHL"});

    const Shipment changed{.id = id, .line = kLineB, .carrier = "FedEx"};
    auto           result = QuerySet<Shipment, TypeParam>{}.update(changed).execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();

    const Shipment row = TestFixture::get(id);
    EXPECT_EQ(row.line.order_id, 9);
    EXPECT_EQ(row.line.product_id, 500);
    EXPECT_EQ(row.carrier, "FedEx");
}

TYPED_TEST(CompositeFkUpdateTest, BatchUpdateRewritesBothPartColumnsPerRow) {
    const int first  = insert_id<Shipment, TypeParam>(Shipment{.line = kLineA, .carrier = "DHL"});
    const int second = insert_id<Shipment, TypeParam>(Shipment{.line = kLineB, .carrier = "UPS"});

    const std::vector<Shipment> changed{
            {.id = first, .line = kLineB, .carrier = "DHL-2"},
            {.id = second, .line = kLineA, .carrier = "UPS-2"},
    };
    auto result = QuerySet<Shipment, TypeParam>{}.update(std::span<const Shipment>(changed)).execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();

    const Shipment a = TestFixture::get(first);
    EXPECT_EQ(a.line.order_id, 9);
    EXPECT_EQ(a.line.product_id, 500);
    EXPECT_EQ(a.carrier, "DHL-2");
    const Shipment b = TestFixture::get(second);
    EXPECT_EQ(b.line.order_id, 7);
    EXPECT_EQ(b.line.product_id, 300);
    EXPECT_EQ(b.carrier, "UPS-2");
}

// ── Conditional bulk UPDATE / update_all with the FK as an explicit SET target ─

TYPED_TEST(CompositeFkUpdateTest, ConditionalUpdateSetsCompositeFk) {
    const int moved = insert_id<Shipment, TypeParam>(Shipment{.line = kLineA, .carrier = "DHL"});
    const int kept  = insert_id<Shipment, TypeParam>(Shipment{.line = kLineA, .carrier = "UPS"});

    auto result = QuerySet<Shipment, TypeParam>{}
                          .where(fields::Shipment.carrier == "DHL")
                          .template update<fields::Shipment.line>(Shipment{.line = kLineB})
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();

    const Shipment a = TestFixture::get(moved);
    EXPECT_EQ(a.line.order_id, 9);
    EXPECT_EQ(a.line.product_id, 500);
    EXPECT_EQ(a.carrier, "DHL");
    const Shipment b = TestFixture::get(kept);
    EXPECT_EQ(b.line.order_id, 7);
    EXPECT_EQ(b.line.product_id, 300);
}

// The FK listed BEFORE another SET target: the second target's placeholder must come
// after BOTH part placeholders, or carrier would receive a key part.
TYPED_TEST(CompositeFkUpdateTest, UpdateAllSetsCompositeFkThenNextColumn) {
    const int id = insert_id<Shipment, TypeParam>(Shipment{.line = kLineA, .carrier = "DHL"});

    auto result = QuerySet<Shipment, TypeParam>{}
                          .template update_all<fields::Shipment.line, fields::Shipment.carrier>(
                                  Shipment{.line = kLineB, .carrier = "Post"}
                          )
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();

    const Shipment row = TestFixture::get(id);
    EXPECT_EQ(row.line.order_id, 9);
    EXPECT_EQ(row.line.product_id, 500);
    EXPECT_EQ(row.carrier, "Post");
}

// The composite FK LAST in the pack, under a WHERE: its two part placeholders follow
// carrier's, and the WHERE parameter must come after all three. The unmatched row
// proves the WHERE still binds to the right placeholder.
TYPED_TEST(CompositeFkUpdateTest, ConditionalUpdateCompositeFkLastInPack) {
    const int moved = insert_id<Shipment, TypeParam>(Shipment{.line = kLineA, .carrier = "DHL"});
    const int kept  = insert_id<Shipment, TypeParam>(Shipment{.line = kLineA, .carrier = "UPS"});

    auto result = QuerySet<Shipment, TypeParam>{}
                          .where(fields::Shipment.carrier == "DHL")
                          .template update<fields::Shipment.carrier, fields::Shipment.line>(
                                  Shipment{.line = kLineB, .carrier = "Post"}
                          )
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();

    const Shipment a = TestFixture::get(moved);
    EXPECT_EQ(a.carrier, "Post");
    EXPECT_EQ(a.line.order_id, 9);
    EXPECT_EQ(a.line.product_id, 500);
    const Shipment b = TestFixture::get(kept);
    EXPECT_EQ(b.carrier, "UPS");
    EXPECT_EQ(b.line.order_id, 7);
    EXPECT_EQ(b.line.product_id, 300);
}

// ── Nullable composite FK: NULL ↔ value through every UPDATE path ─────────────

TYPED_TEST(OptionalCompositeFkUpdateTest, WholeRowUpdateNullsThenRestoresCompositeFk) {
    const int id = insert_id<OptionalShipment, TypeParam>(OptionalShipment{.line = kLineA, .carrier = "DHL"});

    auto to_null = QuerySet<OptionalShipment, TypeParam>{}
                           .update(OptionalShipment{.id = id, .line = std::nullopt, .carrier = "none"})
                           .execute();
    ASSERT_TRUE(to_null.has_value()) << to_null.error().message();
    const OptionalShipment nulled = TestFixture::get(id);
    EXPECT_FALSE(nulled.line.has_value());
    EXPECT_EQ(nulled.carrier, "none");

    auto to_value = QuerySet<OptionalShipment, TypeParam>{}
                            .update(OptionalShipment{.id = id, .line = kLineB, .carrier = "FedEx"})
                            .execute();
    ASSERT_TRUE(to_value.has_value()) << to_value.error().message();
    const OptionalShipment restored = TestFixture::get(id);
    ASSERT_TRUE(restored.line.has_value());
    EXPECT_EQ(restored.line->order_id, 9);
    EXPECT_EQ(restored.line->product_id, 500);
    EXPECT_EQ(restored.carrier, "FedEx");
}

TYPED_TEST(OptionalCompositeFkUpdateTest, ConditionalUpdateSetsCompositeFkToNull) {
    const int id = insert_id<OptionalShipment, TypeParam>(OptionalShipment{.line = kLineA, .carrier = "DHL"});

    auto result = QuerySet<OptionalShipment, TypeParam>{}
                          .where(fields::OptionalShipment.carrier == "DHL")
                          .template update<fields::OptionalShipment.line, fields::OptionalShipment.carrier>(
                                  OptionalShipment{.line = std::nullopt, .carrier = "parked"}
                          )
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();

    const OptionalShipment row = TestFixture::get(id);
    EXPECT_FALSE(row.line.has_value());
    EXPECT_EQ(row.carrier, "parked");
}

// ── Upsert DO UPDATE with the composite FK in the SET list ───────────────────

TYPED_TEST(CompositeFkUpsertTest, DoUpdateRewritesCompositeFkFromExcluded) {
    // Identity values are not reset by the per-test PG rollback, so compare against the
    // id the first INSERT actually returned rather than a literal.
    const int existing_id =
            insert_id<LineTicket, TypeParam>(LineTicket{.line = kOrderA, .code = "T1", .carrier = "DHL"});

    const LineTicket incoming{.line = kOrderB, .code = "T1", .carrier = "FedEx"};
    auto             result = QuerySet<LineTicket, TypeParam>{}
                          .insert(incoming)
                          .template on_conflict<fields::LineTicket.code>()
                          .template update<fields::LineTicket.line>()
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    EXPECT_EQ(*result, existing_id); // the existing row was updated, not a new one inserted

    const LineTicket row = TestFixture::ticket("T1");
    EXPECT_EQ(row.id, existing_id);
    EXPECT_EQ(row.line.order_id, 13);
    EXPECT_EQ(row.line.product_id, 820);
    EXPECT_EQ(row.carrier, "DHL"); // not in the SET list
}

TYPED_TEST(CompositeFkUpsertTest, DoUpdateSetsNullableCompositeFkToNull) {
    const int existing_id = insert_id<OptionalLineTicket, TypeParam>(OptionalLineTicket{.line = kOrderA, .code = "T2"});

    const OptionalLineTicket incoming{.line = std::nullopt, .code = "T2"};
    auto                     result = QuerySet<OptionalLineTicket, TypeParam>{}
                          .insert(incoming)
                          .template on_conflict<fields::OptionalLineTicket.code>()
                          .template update<fields::OptionalLineTicket.line>()
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();

    const OptionalLineTicket row = TestFixture::optional_ticket("T2");
    EXPECT_EQ(row.id, existing_id);
    EXPECT_FALSE(row.line.has_value());
}

// NOLINTEND(readability-implicit-bool-conversion)
