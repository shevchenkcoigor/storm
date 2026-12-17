#include <gtest/gtest.h>
#include <meta>

#include "test_db_helpers.h"

import storm;
import std;

#include "test_fixture.h"                 // NOSONAR cpp:S954
#include "test_wide_sql_buffers_models.h" // NOSONAR cpp:S954

using storm::QuerySet;

// NOLINTBEGIN(readability-implicit-bool-conversion, misc-use-anonymous-namespace)

// #727: SQL fragments written into a fixed-size compile-time buffer were cut off silently
// once a model outgrew it — the INSERT VALUES placeholders (512 B), the ON CONFLICT target
// (512 B), an aggregate operand (512 B), the aggregate ops list (1024 B), the GROUP BY list
// (512 B), the SELECT list (1024 B) and the whole aggregate statement (4096 B). The cut
// statement then failed to prepare (or, for the GROUP BY list, named fewer columns than the
// result tuple reads). Each test runs one such statement on both backends and checks the
// rows it wrote or read.

namespace {
    template <auto... S> struct Cols {};

    // All 22 operand columns of WideAggregateRow, in declaration order.
    using AllOperands =
            Cols<fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_00,
                 fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_01,
                 fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_02,
                 fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_03,
                 fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_04,
                 fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_05,
                 fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_06,
                 fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_07,
                 fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_08,
                 fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_09,
                 fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_10,
                 fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_11,
                 fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_12,
                 fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_13,
                 fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_14,
                 fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_15,
                 fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_16,
                 fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_17,
                 fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_18,
                 fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_19,
                 fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_20,
                 fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_21>;

    // The first nine of them: a GROUP BY list of ~600 bytes.
    using NineOperands =
            Cols<fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_00,
                 fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_01,
                 fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_02,
                 fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_03,
                 fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_04,
                 fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_05,
                 fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_06,
                 fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_07,
                 fields::WideAggregateRow.aggregate_operand_column_padded_to_the_postgresql_identifier_08>;

    // The UNIQUE index of LongConflictKey, as a conflict target.
    using ConflictKey =
            Cols<fields::LongConflictKey.conflict_target_column_padded_to_the_postgresql_identifier_ky00,
                 fields::LongConflictKey.conflict_target_column_padded_to_the_postgresql_identifier_ky01,
                 fields::LongConflictKey.conflict_target_column_padded_to_the_postgresql_identifier_ky02,
                 fields::LongConflictKey.conflict_target_column_padded_to_the_postgresql_identifier_ky03,
                 fields::LongConflictKey.conflict_target_column_padded_to_the_postgresql_identifier_ky04,
                 fields::LongConflictKey.conflict_target_column_padded_to_the_postgresql_identifier_ky05,
                 fields::LongConflictKey.conflict_target_column_padded_to_the_postgresql_identifier_ky06,
                 fields::LongConflictKey.conflict_target_column_padded_to_the_postgresql_identifier_ky07,
                 fields::LongConflictKey.conflict_target_column_padded_to_the_postgresql_identifier_ky08>;

    template <typename Model> constexpr auto members_of_model() {
        return std::define_static_array(
                std::meta::nonstatic_data_members_of(^^Model, std::meta::access_context::unchecked())
        );
    }

    // Every non-key int column gets base + its position.
    template <typename Model> auto filled(int key, int base) -> Model {
        Model record{};
        record.id    = key;
        int position = 0;
        template for (constexpr auto member : members_of_model<Model>()) {
            if constexpr (member != ^^Model::id) {
                record.[:member:] = base + position++;
            }
        }
        return record;
    }

    template <typename Model> void expect_filled(const Model& record, int base) {
        int position = 0;
        template for (constexpr auto member : members_of_model<Model>()) {
            if constexpr (member != ^^Model::id) {
                EXPECT_EQ(record.[:member:], base + position++) << std::meta::identifier_of(member);
            }
        }
    }

    template <typename Model, typename Conn> auto fetch_one(QuerySet<Model, Conn>& qs, int key) -> Model {
        auto rows = qs.where(storm::fields_of<Model>.id == key).select().execute();
        EXPECT_TRUE(rows.has_value());
        EXPECT_EQ(rows.value().size(), 1U);
        return *rows.value().begin();
    }

    template <typename Conn, auto... K>
    auto upsert_update_payload(QuerySet<LongConflictKey, Conn>& qs, const LongConflictKey& row, Cols<K...>) {
        return qs.insert(row).template on_conflict<K...>().template update<fields::LongConflictKey.payload>().execute();
    }

    template <typename Conn, auto... K>
    auto upsert_nothing(QuerySet<LongConflictKey, Conn>& qs, const LongConflictKey& row, Cols<K...>) {
        return qs.insert(row).template on_conflict<K...>().nothing().execute();
    }

    template <typename Conn, auto... S> auto sum_of(QuerySet<WideAggregateRow, Conn>& qs, Cols<S...>) {
        return qs.template sum<S...>().execute();
    }

    template <typename Conn, auto... S> auto four_ops(QuerySet<WideAggregateRow, Conn>& qs, Cols<S...>) {
        return qs.count().template sum<S...>().template avg<S...>().template max<S...>().execute();
    }

    template <typename Conn, auto... G> auto grouped_count(QuerySet<WideAggregateRow, Conn>& qs, Cols<G...>) {
        return qs.template group_by<G...>().count().execute();
    }

    template <typename Conn, auto... G, auto... S>
    auto grouped_sum(QuerySet<WideAggregateRow, Conn>& qs, Cols<G...>, Cols<S...>) {
        return qs.template group_by<G...>().template sum<S...>().execute();
    }

    // Three rows: row r (1..3) holds r * 100 + position in each of its 22 operand columns.
    // A row's operand sum is 2200 * r + 231 (0 + 1 + ... + 21 = 231).
    constexpr int kRowBase       = 100;
    constexpr int kOperandSumOf1 = 2431;
    constexpr int kOperandSumOf2 = 4631;
    constexpr int kOperandSumOf3 = 6831;
    constexpr int kOperandTotal  = kOperandSumOf1 + kOperandSumOf2 + kOperandSumOf3;
} // namespace

// ── INSERT / upsert: VALUES placeholders ─────────────────────────────────────

template <typename ConnType> class WideInsertTest : public StormTestFixture<WideInsertRow, ConnType> {};
TYPED_TEST_SUITE(WideInsertTest, DatabaseTypes);

TYPED_TEST(WideInsertTest, SingleInsertWritesEveryColumn) {
    QuerySet<WideInsertRow, TypeParam> qs;
    auto                               inserted = qs.insert(filled<WideInsertRow>(1, 1000)).execute();
    ASSERT_TRUE(inserted.has_value()) << inserted.error().message();

    expect_filled(fetch_one(qs, 1), 1000);
}

TYPED_TEST(WideInsertTest, BatchInsertWritesEveryColumn) {
    QuerySet<WideInsertRow, TypeParam> qs;
    const std::vector<WideInsertRow>   rows{filled<WideInsertRow>(1, 1000), filled<WideInsertRow>(2, 2000)};
    auto                               inserted = qs.insert(std::span<const WideInsertRow>(rows)).execute();
    ASSERT_TRUE(inserted.has_value()) << inserted.error().message();

    expect_filled(fetch_one(qs, 1), 1000);
    expect_filled(fetch_one(qs, 2), 2000);
}

TYPED_TEST(WideInsertTest, UpsertDoUpdateWritesTheListedColumn) {
    QuerySet<WideInsertRow, TypeParam> qs;
    ASSERT_TRUE(qs.insert(filled<WideInsertRow>(1, 1000)).execute().has_value());

    auto upserted = qs.insert(filled<WideInsertRow>(1, 5000))
                            .template on_conflict<fields::WideInsertRow.id>()
                            .template update<fields::WideInsertRow.c000>()
                            .execute();
    ASSERT_TRUE(upserted.has_value()) << upserted.error().message();

    const auto row = fetch_one(qs, 1);
    EXPECT_EQ(row.c000, 5000);
    EXPECT_EQ(row.c199, 1199) << "an unlisted column keeps its value";
}

// ── upsert: ON CONFLICT target ───────────────────────────────────────────────

template <typename ConnType> class LongConflictTargetTest : public StormTestFixture<LongConflictKey, ConnType> {};
TYPED_TEST_SUITE(LongConflictTargetTest, DatabaseTypes);

TYPED_TEST(LongConflictTargetTest, DoUpdateRewritesTheConflictingRow) {
    QuerySet<LongConflictKey, TypeParam> qs;
    auto                                 row = filled<LongConflictKey>(0, 10);
    ASSERT_TRUE(qs.insert(row).execute().has_value());

    row.payload   = 777;
    auto upserted = upsert_update_payload(qs, row, ConflictKey{});
    ASSERT_TRUE(upserted.has_value()) << upserted.error().message();

    auto rows = qs.select().execute();
    ASSERT_TRUE(rows.has_value());
    ASSERT_EQ(rows.value().size(), 1U) << "the conflicting insert must update, not add a row";
    EXPECT_EQ(rows.value().begin()->payload, 777);
}

TYPED_TEST(LongConflictTargetTest, DoNothingKeepsTheExistingRow) {
    QuerySet<LongConflictKey, TypeParam> qs;
    auto                                 row = filled<LongConflictKey>(0, 10);
    ASSERT_TRUE(qs.insert(row).execute().has_value());

    row.payload  = 777;
    auto skipped = upsert_nothing(qs, row, ConflictKey{});
    ASSERT_TRUE(skipped.has_value()) << skipped.error().message();
    EXPECT_FALSE(skipped.value().has_value()) << "DO NOTHING on a conflict returns no id";

    auto rows = qs.select().execute();
    ASSERT_TRUE(rows.has_value());
    ASSERT_EQ(rows.value().size(), 1U);
    EXPECT_EQ(rows.value().begin()->payload, 19) << "the existing row is untouched";
}

// ── aggregates: operand, ops list, GROUP BY list, whole statement ────────────

template <typename ConnType> class WideAggregateTest : public StormTestFixture<WideAggregateRow, ConnType> {
  public:
    void insert_rows(int extra_copies_of_row_1 = 0) {
        QuerySet<WideAggregateRow, ConnType> qs;
        for (int r = 1; r <= 3; ++r) {
            ASSERT_TRUE(qs.insert(filled<WideAggregateRow>(0, r * kRowBase)).execute().has_value());
        }
        for (int i = 0; i < extra_copies_of_row_1; ++i) {
            ASSERT_TRUE(qs.insert(filled<WideAggregateRow>(0, kRowBase)).execute().has_value());
        }
    }
};
TYPED_TEST_SUITE(WideAggregateTest, DatabaseTypes);

TYPED_TEST(WideAggregateTest, SumOverManyOperands) {
    this->insert_rows();
    QuerySet<WideAggregateRow, TypeParam> qs;

    auto total = sum_of(qs, AllOperands{});
    ASSERT_TRUE(total.has_value()) << total.error().message();
    EXPECT_EQ(total.value(), kOperandTotal);
}

TYPED_TEST(WideAggregateTest, SeveralWideOpsInOneStatement) {
    this->insert_rows();
    QuerySet<WideAggregateRow, TypeParam> qs;

    auto result = four_ops(qs, AllOperands{});
    ASSERT_TRUE(result.has_value()) << result.error().message();
    const auto& [count, sum, avg, max] = result.value();
    EXPECT_EQ(count, 3);
    EXPECT_EQ(sum, kOperandTotal);
    ASSERT_TRUE(avg.has_value());
    EXPECT_DOUBLE_EQ(*avg, kOperandTotal / 3.0);
    ASSERT_TRUE(max.has_value());
    EXPECT_DOUBLE_EQ(*max, kOperandSumOf3);
}

TYPED_TEST(WideAggregateTest, GroupByManyColumns) {
    this->insert_rows(1); // row 1 twice: its group counts 2
    QuerySet<WideAggregateRow, TypeParam> qs;

    auto groups = grouped_count(qs, NineOperands{});
    ASSERT_TRUE(groups.has_value()) << groups.error().message();

    std::map<int, std::int64_t> count_by_first_key;
    for (const auto& group : groups.value()) {
        EXPECT_EQ(std::get<8>(group), std::get<0>(group) + 8) << "the ninth key is read from its own column";
        count_by_first_key.emplace(std::get<0>(group), std::get<9>(group));
    }
    EXPECT_EQ(count_by_first_key, (std::map<int, std::int64_t>{{100, 2}, {200, 1}, {300, 1}}));
}

TYPED_TEST(WideAggregateTest, GroupByManyColumnsWithWideSum) {
    this->insert_rows();
    QuerySet<WideAggregateRow, TypeParam> qs;

    auto groups = grouped_sum(qs, NineOperands{}, AllOperands{});
    ASSERT_TRUE(groups.has_value()) << groups.error().message();

    std::map<int, std::int64_t> sum_by_first_key;
    for (const auto& group : groups.value()) {
        sum_by_first_key.emplace(std::get<0>(group), std::get<9>(group));
    }
    EXPECT_EQ(
            sum_by_first_key,
            (std::map<int, std::int64_t>{{100, kOperandSumOf1}, {200, kOperandSumOf2}, {300, kOperandSumOf3}})
    );
}

// NOLINTEND(readability-implicit-bool-conversion, misc-use-anonymous-namespace)
