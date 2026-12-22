#include <gtest/gtest.h>
#include "test_db_helpers.h"

// NOLINTBEGIN(misc-const-correctness)

// #1011: SUM over an integer column returns std::int64_t. A total outside that range must be an
// error on both backends, never a saturated or approximate number:
//
//   * SQLite raises "integer overflow" itself when every addend is an INTEGER. For SUM(a + b) it
//     does not: a + b overflowing in ONE row silently becomes a REAL, and so does the total.
//   * PostgreSQL widens sum(bigint) to numeric, so the server never fails; the reader must see
//     that the value does not fit.

import storm;
import std;

using storm::QuerySet;

#include "test_fixture.h" // NOSONAR cpp:S954

struct SumRec {
    [[= storm::primary]] int                  id{};
    std::string                               grp;
    std::int64_t                              big{};
    std::int64_t                              other{};
    [[= storm::signed_storage]] std::uint64_t unsigned_big{};
    std::optional<std::int64_t>               opt_big;
    std::optional<double>                     opt_real;
    std::optional<float>                      opt_float;
    int                                       small{};
};

struct SumChild {
    [[= storm::primary]] int id{};
    [[= storm::fk<>]] SumRec parent;
    std::int64_t             amount{};
};

namespace fields {
    inline constexpr auto SumRec   = storm::fields_of<::SumRec>;
    inline constexpr auto SumChild = storm::fields_of<::SumChild>;
} // namespace fields

namespace {
    constexpr std::int64_t  kInt64Max = std::numeric_limits<std::int64_t>::max();
    constexpr std::int64_t  kInt64Min = std::numeric_limits<std::int64_t>::min();
    constexpr std::uint64_t kUnsignedMax =
            std::numeric_limits<std::int64_t>::max(); // largest value signed_storage holds
    constexpr std::uint64_t kAboveMax = kUnsignedMax + 1;

    template <typename Result> auto expect_overflow(const Result& result) -> void {
        ASSERT_FALSE(result.has_value()) << "an overflowed SUM must be an error, not a number";
        EXPECT_TRUE(result.error().message().contains("integer overflow")) << result.error().message();
    }

    template <typename Result> auto expect_sum(const Result& result, std::int64_t expected) -> void {
        ASSERT_TRUE(result.has_value()) << result.error().message();
        EXPECT_EQ(result.value(), expected);
    }
} // namespace

template <typename ConnType> class SumOverflowTest : public StormTestFixture<SumRec, ConnType, SumChild> {
  public:
    using Qs = QuerySet<SumRec, ConnType>;

    static auto insert(const std::vector<SumRec>& rows) -> void {
        auto result = Qs{}.insert(rows).execute();
        ASSERT_TRUE(result.has_value()) << result.error().message();
    }
};

TYPED_TEST_SUITE(SumOverflowTest, DatabaseTypes);

// ── Scalar SUM ─────────────────────────────────────────────────────────────────────────────

TYPED_TEST(SumOverflowTest, ScalarAboveInt64MaxIsError) {
    this->insert({{.big = kInt64Max}, {.big = 1}});
    expect_overflow(typename TestFixture::Qs{}.template sum<fields::SumRec.big>().execute());
}

TYPED_TEST(SumOverflowTest, ScalarBelowInt64MinIsError) {
    this->insert({{.big = kInt64Min}, {.big = -1}});
    expect_overflow(typename TestFixture::Qs{}.template sum<fields::SumRec.big>().execute());
}

TYPED_TEST(SumOverflowTest, ScalarSignedStorageAboveInt64MaxIsError) {
    this->insert({{.unsigned_big = kUnsignedMax}, {.unsigned_big = kUnsignedMax}});
    expect_overflow(typename TestFixture::Qs{}.template sum<fields::SumRec.unsigned_big>().execute());
}

TYPED_TEST(SumOverflowTest, ScalarOptionalAboveInt64MaxIsError) {
    this->insert({{.opt_big = kInt64Max}, {.opt_big = std::nullopt}, {.opt_big = kInt64Max}});
    expect_overflow(typename TestFixture::Qs{}.template sum<fields::SumRec.opt_big>().execute());
}

TYPED_TEST(SumOverflowTest, WhereAboveInt64MaxIsError) {
    this->insert({{.grp = "a", .big = kInt64Max}, {.grp = "a", .big = kInt64Max}, {.grp = "b", .big = 7}});
    typename TestFixture::Qs qs;
    expect_overflow(qs.where(fields::SumRec.grp == "a").template sum<fields::SumRec.big>().execute());
    expect_sum(qs.where(fields::SumRec.grp == "b").template sum<fields::SumRec.big>().execute(), 7);
}

TYPED_TEST(SumOverflowTest, SumChainedAfterCountIsError) {
    this->insert({{.big = kInt64Max}, {.big = 1}});
    expect_overflow(typename TestFixture::Qs{}.count().template sum<fields::SumRec.big>().execute());
}

// Two integer SUMs in one row: the check must look at each column, not only the first.
TYPED_TEST(SumOverflowTest, OnlySecondOfTwoSumsOverflowsIsError) {
    this->insert({{.big = kInt64Max, .other = 1}, {.big = 1, .other = 2}});
    typename TestFixture::Qs qs;
    expect_overflow(qs.template sum<fields::SumRec.other>().template sum<fields::SumRec.big>().execute());
}

TYPED_TEST(SumOverflowTest, JoinAboveInt64MaxIsError) {
    this->insert({{.id = 1, .grp = "p"}});
    auto parents = typename TestFixture::Qs{}.select().execute();
    ASSERT_TRUE(parents.has_value()) << parents.error().message();
    ASSERT_EQ(parents.value().size(), 1);
    const SumRec                  parent = *parents.value().begin();
    QuerySet<SumChild, TypeParam> children;
    std::vector<SumChild> const   rows{{.parent = parent, .amount = kInt64Max}, {.parent = parent, .amount = 1}};
    ASSERT_TRUE(children.insert(rows).execute().has_value());

    auto joined = children.template join<fields::SumChild.parent>();
    expect_overflow(joined.template sum<fields::SumChild.amount>().execute());
    expect_sum(joined.where(fields::SumChild.amount == 1).template sum<fields::SumChild.amount>().execute(), 1);
}

// The overflow here is in one row's a + b, not in the running total; PostgreSQL reports it from
// the server ("bigint out of range"), SQLite turns the addend into a REAL.
TYPED_TEST(SumOverflowTest, RowExpressionOverflowIsError) {
    this->insert({{.big = kInt64Max, .other = 1}});
    auto result = typename TestFixture::Qs{}.template sum<fields::SumRec.big, fields::SumRec.other>().execute();
    EXPECT_FALSE(result.has_value()) << "returned " << result.value();
}

// Same, but the REAL total comes back inside the int64_t range: still inexact, still an error.
TYPED_TEST(SumOverflowTest, RowExpressionOverflowWithTotalInRangeIsError) {
    this->insert({{.big = kInt64Max, .other = 1}, {.big = -1001, .other = 0}});
    auto result = typename TestFixture::Qs{}.template sum<fields::SumRec.big, fields::SumRec.other>().execute();
    EXPECT_FALSE(result.has_value()) << "returned " << result.value() << ", exact total is " << kInt64Max - 1000;
}

// ── Values that fit stay values ────────────────────────────────────────────────────────────

TYPED_TEST(SumOverflowTest, ExactInt64LimitsAreReturned) {
    this->insert({{.grp = "max", .big = kInt64Max - 1}, {.grp = "max", .big = 1}, {.grp = "min", .big = kInt64Min}});
    typename TestFixture::Qs qs;
    expect_sum(qs.where(fields::SumRec.grp == "max").template sum<fields::SumRec.big>().execute(), kInt64Max);
    expect_sum(qs.where(fields::SumRec.grp == "min").template sum<fields::SumRec.big>().execute(), kInt64Min);
}

TYPED_TEST(SumOverflowTest, EmptyAndAllNullSetsStillSumToZero) {
    expect_sum(typename TestFixture::Qs{}.template sum<fields::SumRec.big>().execute(), 0);
    this->insert({{.opt_big = std::nullopt}, {.opt_big = std::nullopt}});
    expect_sum(typename TestFixture::Qs{}.template sum<fields::SumRec.opt_big>().execute(), 0);
}

// SUM is int64_t whatever the column width: an int column's total may exceed INT32_MAX.
TYPED_TEST(SumOverflowTest, IntColumnTotalAboveInt32MaxIsReturned) {
    constexpr int kInt32Max = std::numeric_limits<int>::max();
    this->insert({{.small = kInt32Max}, {.small = kInt32Max}});
    expect_sum(typename TestFixture::Qs{}.template sum<fields::SumRec.small>().execute(), std::int64_t{kInt32Max} * 2);
}

// The total fits but a partial sum does not. SQLite adds in 64 bits, so it reports the overflow;
// PostgreSQL adds in numeric and returns the exact total. Loud or exact, never wrong.
TYPED_TEST(SumOverflowTest, PartialSumOverflowIsErrorOrExact) {
    this->insert({{.big = kInt64Max}, {.big = 1}, {.big = -1}});
    auto result = typename TestFixture::Qs{}.template sum<fields::SumRec.big>().execute();
    if constexpr (storm::test::is_postgresql<TypeParam>()) {
        expect_sum(result, kInt64Max);
    } else {
        expect_overflow(result);
    }
}

// A nullable floating column sums to double like a plain one (#420). It used to be typed as an
// integer SUM and returned 3 for 1.5 + 2.25; that also decides whether the range check applies.
TYPED_TEST(SumOverflowTest, OptionalFloatingSumIsDouble) {
    this->insert(
            {{.opt_real = 1.5, .opt_float = 0.5F}, {.opt_real = std::nullopt}, {.opt_real = 2.25, .opt_float = 2.0F}}
    );
    typename TestFixture::Qs qs;
    auto                     real = qs.template sum<fields::SumRec.opt_real>().execute();
    ASSERT_TRUE(real.has_value()) << real.error().message();
    static_assert(std::is_same_v<std::remove_cvref_t<decltype(real.value())>, double>);
    EXPECT_EQ(real.value(), 3.75);
    auto narrow = qs.template sum<fields::SumRec.opt_float>().execute();
    ASSERT_TRUE(narrow.has_value()) << narrow.error().message();
    static_assert(std::is_same_v<std::remove_cvref_t<decltype(narrow.value())>, double>);
    EXPECT_EQ(narrow.value(), 2.5);
}

// ── GROUP BY ───────────────────────────────────────────────────────────────────────────────

TYPED_TEST(SumOverflowTest, GroupByOneOverflowedGroupIsError) {
    this->insert({{.grp = "ok", .big = 1}, {.grp = "over", .big = kInt64Max}, {.grp = "over", .big = 1}});
    expect_overflow(
            typename TestFixture::Qs{}
                    .template group_by<fields::SumRec.grp>()
                    .template sum<fields::SumRec.big>()
                    .execute()
    );
}

TYPED_TEST(SumOverflowTest, GroupBySignedStorageOverflowIsError) {
    this->insert({{.grp = "over", .unsigned_big = kUnsignedMax}, {.grp = "over", .unsigned_big = 1}});
    expect_overflow(
            typename TestFixture::Qs{}
                    .template group_by<fields::SumRec.grp>()
                    .count()
                    .template sum<fields::SumRec.unsigned_big>()
                    .execute()
    );
}

TYPED_TEST(SumOverflowTest, GroupByBelowInt64MinIsError) {
    this->insert({{.grp = "under", .big = kInt64Min}, {.grp = "under", .big = -1}});
    expect_overflow(
            typename TestFixture::Qs{}
                    .template group_by<fields::SumRec.grp>()
                    .template sum<fields::SumRec.big>()
                    .execute()
    );
}

TYPED_TEST(SumOverflowTest, GroupByWithinRangeReturnsEveryGroup) {
    this->insert(
            {{.grp = "a", .big = kInt64Max},
             {.grp = "b", .big = kInt64Min},
             {.grp = "c", .big = 2},
             {.grp = "c", .big = 3}}
    );
    auto result = typename TestFixture::Qs{}
                          .template group_by<fields::SumRec.grp>()
                          .template sum<fields::SumRec.big>()
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    std::map<std::string, std::int64_t> sums;
    for (const auto& [grp, total] : result.value()) {
        sums[grp] = total;
    }
    EXPECT_EQ(sums, (std::map<std::string, std::int64_t>{{"a", kInt64Max}, {"b", kInt64Min}, {"c", 5}}));
}

TYPED_TEST(SumOverflowTest, HavingKeepsOverflowedGroupIsError) {
    this->insert({{.grp = "ok", .big = 1}, {.grp = "over", .big = kInt64Max}, {.grp = "over", .big = 1}});
    expect_overflow(
            typename TestFixture::Qs{}
                    .template group_by<fields::SumRec.grp>()
                    .having(fields::SumRec.grp == "over")
                    .template sum<fields::SumRec.big>()
                    .execute()
    );
}

// An overflowed group the query then leaves out: SQLite fails as soon as it computes the group's
// SUM, PostgreSQL never sends that row. A HAVING on the group key is applied before the SUM.
TYPED_TEST(SumOverflowTest, OverflowedGroupLeftOutOfTheResult) {
    this->insert({{.grp = "ok", .big = 1}, {.grp = "over", .big = kInt64Max}, {.grp = "over", .big = 1}});
    typename TestFixture::Qs qs;

    auto filtered = qs.template group_by<fields::SumRec.grp>()
                            .having(fields::SumRec.grp == "ok")
                            .template sum<fields::SumRec.big>()
                            .execute();
    ASSERT_TRUE(filtered.has_value()) << filtered.error().message();
    EXPECT_EQ(filtered.value().size(), 1);

    auto skipped = qs.template order_by<fields::SumRec.grp, false>()
                           .offset(1)
                           .template group_by<fields::SumRec.grp>()
                           .template sum<fields::SumRec.big>()
                           .execute();
    if constexpr (storm::test::is_postgresql<TypeParam>()) {
        ASSERT_TRUE(skipped.has_value()) << skipped.error().message();
        ASSERT_EQ(skipped.value().size(), 1);
        EXPECT_EQ(std::get<1>(*skipped.value().begin()), 1);
    } else {
        expect_overflow(skipped);
    }
}

// The error must leave the cached statement reusable: the same SQL runs again and, once the
// offending row is gone, returns the value.
TYPED_TEST(SumOverflowTest, SameQueryWorksAfterOverflowError) {
    this->insert({{.grp = "keep", .big = kInt64Max}, {.grp = "drop", .big = 1}});
    typename TestFixture::Qs qs;
    expect_overflow(qs.template sum<fields::SumRec.big>().execute());
    expect_overflow(qs.template sum<fields::SumRec.big>().execute());
    ASSERT_TRUE(qs.where(fields::SumRec.grp == "drop").erase().execute().has_value());
    expect_sum(qs.template sum<fields::SumRec.big>().execute(), kInt64Max);
}

// ── signed_storage above INT64_MAX: characterisation, not a promise ────────────────────────
// The value is outside the documented 0..INT64_MAX range. It is bound as its two's-complement
// negative, so select() round-trips it (Uint64SignedStorageTest in schema/test_types.cpp also
// pins the ORDER BY side) but the database compares and sums a negative number — with no error,
// identically on both backends.

TYPED_TEST(SumOverflowTest, SignedStorageAboveInt64MaxIsComparedAndSummedAsNegative) {
    this->insert({{.unsigned_big = kAboveMax}, {.unsigned_big = 5}});
    typename TestFixture::Qs qs;

    auto positive = qs.where(fields::SumRec.unsigned_big > 0).count().execute();
    ASSERT_TRUE(positive.has_value()) << positive.error().message();
    EXPECT_EQ(positive.value(), 1);

    expect_sum(qs.template sum<fields::SumRec.unsigned_big>().execute(), kInt64Min + 5);
}

// NOLINTEND(misc-const-correctness)
