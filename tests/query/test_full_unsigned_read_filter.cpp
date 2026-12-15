#include <gtest/gtest.h>
#include "test_db_helpers.h"

// NOLINTBEGIN(misc-const-correctness)

// A [[= storm::full_unsigned]] column is stored order-preservingly — SQLite zero-padded 20-char
// TEXT, PostgreSQL NUMERIC(20,0) (#436) — and plain select() reads it back with
// extract_full_unsigned_into. Two other paths did not know the annotation:
//
//   #1009 — values(), distinct() and group_by() read the column with
//           ColumnExtractor::extract_column_value<std::uint64_t>, which goes through int64:
//           every value above INT64_MAX came back as INT64_MAX, with no error.
//   #924  — WHERE / HAVING folded a std::uint64_t operand to int64_t and bound an INTEGER
//           against the TEXT column. SQLite compares '5' with '00000000000000000005' (no match),
//           and the range operators compared the wrong text; on both backends an operand above
//           INT64_MAX wrapped negative.
//
// Seeds four rows, in this insert order:
//   r1: amount=0            opt_amount=0
//   r2: amount=2^63         opt_amount=2^63         (INT64_MAX + 1)
//   r3: amount=UINT64_MAX   opt_amount=UINT64_MAX
//   r4: amount=5            opt_amount=NULL
//
// The FK read paths named in #1009 (an FK whose TARGET key is full_unsigned) cannot be reached:
// a full_unsigned primary key, single or composite part, is rejected by PrimaryKeyType — pinned
// in tests/schema/test_primary_key_type.cpp (PkUint64FullUnsigned, PartsUint64FullUnsigned).

import storm;
import std;

using storm::QuerySet;

#include "test_fixture.h" // NOSONAR cpp:S954

struct FullUnsignedRec {
    [[= storm::primary]] int                                id{};
    [[= storm::full_unsigned]] std::uint64_t                amount{};
    [[= storm::full_unsigned]] std::optional<std::uint64_t> opt_amount;
    std::string                                             label;
};

// A signed_storage member is std::uint64_t too, but stays on the int64 path: only the
// full_unsigned ANNOTATION switches a filter to the stored-text bind and the unsigned-only rule.
struct SignedStorageRec {
    [[= storm::primary]] int                  id{};
    [[= storm::signed_storage]] std::uint64_t amount{};
};

namespace fields {
    inline constexpr auto FullUnsignedRec  = storm::fields_of<::FullUnsignedRec>;
    inline constexpr auto SignedStorageRec = storm::fields_of<::SignedStorageRec>;
} // namespace fields

namespace {
    constexpr std::uint64_t kAboveInt64 = std::uint64_t{1} << 63; // INT64_MAX + 1
    constexpr std::uint64_t kMax        = std::numeric_limits<std::uint64_t>::max();
    constexpr std::uint64_t kSmall      = 5;

    // A full_unsigned column takes only an UNSIGNED integer operand (#924): a signed one has no
    // lossless zero-padded form (a negative value would wrap), and a text or floating operand
    // would be compared as something other than the stored number.
    template <typename F, typename V>
    concept CanCompareEq = requires(const F& field, V value) { field == value; };
    template <typename F, typename V>
    concept CanCompareLess = requires(const F& field, V value) { field < value; };
    template <typename F, typename V>
    concept CanBetween = requires(const F& field, V value) { field.between(value, value); };
    template <typename F, typename V>
    concept CanIn = requires(const F& field, V value) { field.in(value, value); };

    using AmountField = decltype(fields::FullUnsignedRec.amount);
    static_assert(CanCompareEq<AmountField, std::uint64_t>);
    static_assert(CanCompareEq<AmountField, unsigned int>);
    static_assert(CanCompareLess<AmountField, std::uint64_t>);
    static_assert(CanBetween<AmountField, std::uint64_t>);
    static_assert(CanIn<AmountField, std::uint64_t>);
    static_assert(!CanCompareEq<AmountField, int>);
    static_assert(!CanCompareEq<AmountField, std::int64_t>);
    static_assert(!CanCompareEq<AmountField, double>);
    static_assert(!CanCompareEq<AmountField, const char*>);
    static_assert(!CanCompareEq<AmountField, bool>);
    static_assert(!CanCompareLess<AmountField, int>);
    static_assert(!CanBetween<AmountField, int>);
    static_assert(!CanIn<AmountField, int>);
    static_assert(!CanIn<AmountField, double>);
    // unsigned char is an unsigned integer; plain char is a character (and its signedness is
    // per platform), so it is rejected like the other character types.
    static_assert(CanCompareEq<AmountField, unsigned char>);
    static_assert(CanIn<AmountField, unsigned char>);
    static_assert(!CanCompareEq<AmountField, char>);
    static_assert(!CanIn<AmountField, char>);

    // signed_storage keeps accepting a signed operand — the restriction is full_unsigned's alone.
    using SignedStorageField = decltype(fields::SignedStorageRec.amount);
    static_assert(CanCompareEq<SignedStorageField, int>);
    static_assert(CanCompareLess<SignedStorageField, int>);
    static_assert(CanBetween<SignedStorageField, int>);
    static_assert(CanIn<SignedStorageField, int>);

    // SUM over a full_unsigned field is rejected at compile time: SUM's result is int64_t
    // (#420), and one stored value above INT64_MAX already does not fit it — both backends
    // then returned INT64_MAX with no error. AVG/MIN/MAX stay allowed: they return
    // std::optional<double>, which keeps the magnitude. signed_storage and plain integer
    // fields keep SUM. Checked on every sum() entry point: QuerySet::sum, the statement's own
    // Query::sum (SelectStatement<M>{}.all().sum<S>(), which QuerySet wraps), the chained
    // aggregate (count().sum<S>()), and group_by<G>().sum<S>().
    template <typename Model, auto... S>
    concept CanSum = requires(QuerySet<Model> qs) { qs.template sum<S...>(); };
    template <typename Model, auto S>
    concept CanQuerySum =
            requires(storm::orm::statements::SelectStatement<Model> stmt) { stmt.all().template sum<S>(); };
    template <typename Model, auto S>
    concept CanChainSum = requires(QuerySet<Model> qs) { qs.count().template sum<S>(); };
    template <typename Model, auto G, auto S>
    concept CanGroupSum = requires(QuerySet<Model> qs) { qs.template group_by<G>().template sum<S>(); };
    template <typename Model, auto S>
    concept CanAvgMinMax = requires(QuerySet<Model> qs) {
        qs.template avg<S>();
        qs.template min<S>();
        qs.template max<S>();
    };

    static_assert(!CanSum<FullUnsignedRec, fields::FullUnsignedRec.amount>);
    static_assert(!CanSum<FullUnsignedRec, fields::FullUnsignedRec.opt_amount>);
    // Multi-field SUM(a + b): one full_unsigned field in the pack, in either position, rejects it.
    static_assert(!CanSum<FullUnsignedRec, fields::FullUnsignedRec.id, fields::FullUnsignedRec.amount>);
    static_assert(!CanSum<FullUnsignedRec, fields::FullUnsignedRec.amount, fields::FullUnsignedRec.id>);
    static_assert(!CanQuerySum<FullUnsignedRec, fields::FullUnsignedRec.amount>);
    static_assert(!CanChainSum<FullUnsignedRec, fields::FullUnsignedRec.amount>);
    static_assert(!CanGroupSum<FullUnsignedRec, fields::FullUnsignedRec.label, fields::FullUnsignedRec.amount>);
    static_assert(CanAvgMinMax<FullUnsignedRec, fields::FullUnsignedRec.amount>);
    static_assert(CanSum<FullUnsignedRec, fields::FullUnsignedRec.id>);
    static_assert(CanQuerySum<FullUnsignedRec, fields::FullUnsignedRec.id>);
    static_assert(CanChainSum<FullUnsignedRec, fields::FullUnsignedRec.id>);
    static_assert(CanGroupSum<FullUnsignedRec, fields::FullUnsignedRec.label, fields::FullUnsignedRec.id>);
    static_assert(CanSum<SignedStorageRec, fields::SignedStorageRec.amount>);
    static_assert(CanChainSum<SignedStorageRec, fields::SignedStorageRec.amount>);
    static_assert(CanGroupSum<SignedStorageRec, fields::SignedStorageRec.id, fields::SignedStorageRec.amount>);
} // namespace

template <typename ConnType> class FullUnsignedReadFilterTest : public StormTestFixture<FullUnsignedRec, ConnType> {
  public:
    auto on_after_setup(const std::shared_ptr<ConnType>& /*conn*/) -> void override {
        std::vector<FullUnsignedRec> batch = {
                {.amount = 0, .opt_amount = 0, .label = "r1"},
                {.amount = kAboveInt64, .opt_amount = kAboveInt64, .label = "r2"},
                {.amount = kMax, .opt_amount = kMax, .label = "r3"},
                {.amount = kSmall, .opt_amount = std::nullopt, .label = "r4"},
        };
        ASSERT_TRUE((QuerySet<FullUnsignedRec, ConnType>{}.insert(batch).execute().has_value()));
    }

    static auto labels_where(auto expr) -> std::vector<std::string> {
        auto result = QuerySet<FullUnsignedRec, ConnType>{}.where(expr).select().execute();
        EXPECT_TRUE(result.has_value()) << "WHERE failed: " << result.error().message();
        std::vector<std::string> labels;
        if (result.has_value()) {
            for (const auto& row : result.value()) {
                labels.push_back(row.label);
            }
        }
        std::ranges::sort(labels);
        return labels;
    }
};

TYPED_TEST_SUITE(FullUnsignedReadFilterTest, DatabaseTypes);

using Labels   = std::vector<std::string>;
using Amounts  = std::vector<std::uint64_t>;
using OptAmnts = std::vector<std::optional<std::uint64_t>>;

namespace {
    template <typename Range> auto sorted(const Range& range) {
        std::vector<std::ranges::range_value_t<Range>> out(range.begin(), range.end());
        std::ranges::sort(out);
        return out;
    }
} // namespace

// ── #1009: projections and GROUP BY read the stored value ──────────────────────────────────

TYPED_TEST(FullUnsignedReadFilterTest, ValuesReturnsStoredValue) {
    auto result = QuerySet<FullUnsignedRec, TypeParam>{}.template values<fields::FullUnsignedRec.amount>().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    EXPECT_EQ(sorted(result.value()), (Amounts{0, kSmall, kAboveInt64, kMax}));
}

TYPED_TEST(FullUnsignedReadFilterTest, ValuesOptionalReturnsStoredValue) {
    auto result =
            QuerySet<FullUnsignedRec, TypeParam>{}.template values<fields::FullUnsignedRec.opt_amount>().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    EXPECT_EQ(sorted(result.value()), (OptAmnts{std::nullopt, 0, kAboveInt64, kMax}));
}

TYPED_TEST(FullUnsignedReadFilterTest, ValuesTupleReturnsStoredValue) {
    auto result = QuerySet<FullUnsignedRec, TypeParam>{}
                          .template values<fields::FullUnsignedRec.label, fields::FullUnsignedRec.amount>()
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    using Row = std::tuple<std::string, std::uint64_t>;
    EXPECT_EQ(sorted(result.value()), (std::vector<Row>{{"r1", 0}, {"r2", kAboveInt64}, {"r3", kMax}, {"r4", kSmall}}));
}

TYPED_TEST(FullUnsignedReadFilterTest, DistinctReturnsStoredValue) {
    auto result = QuerySet<FullUnsignedRec, TypeParam>{}.template distinct<fields::FullUnsignedRec.amount>().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    EXPECT_EQ(sorted(result.value()), (Amounts{0, kSmall, kAboveInt64, kMax}));
}

TYPED_TEST(FullUnsignedReadFilterTest, DistinctOptionalReturnsStoredValue) {
    auto result =
            QuerySet<FullUnsignedRec, TypeParam>{}.template distinct<fields::FullUnsignedRec.opt_amount>().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    EXPECT_EQ(sorted(result.value()), (OptAmnts{std::nullopt, 0, kAboveInt64, kMax}));
}

TYPED_TEST(FullUnsignedReadFilterTest, DistinctTupleReturnsStoredValue) {
    auto result = QuerySet<FullUnsignedRec, TypeParam>{}
                          .template distinct<fields::FullUnsignedRec.amount, fields::FullUnsignedRec.opt_amount>()
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    using Row = std::tuple<std::uint64_t, std::optional<std::uint64_t>>;
    EXPECT_EQ(
            sorted(result.value()),
            (std::vector<Row>{{0, 0}, {kSmall, std::nullopt}, {kAboveInt64, kAboveInt64}, {kMax, kMax}})
    );
}

TYPED_TEST(FullUnsignedReadFilterTest, GroupByReturnsStoredKey) {
    auto result = QuerySet<FullUnsignedRec, TypeParam>{}
                          .template group_by<fields::FullUnsignedRec.amount>()
                          .count()
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    using Row = std::tuple<std::uint64_t, std::int64_t>;
    EXPECT_EQ(sorted(result.value()), (std::vector<Row>{{0, 1}, {kSmall, 1}, {kAboveInt64, 1}, {kMax, 1}}));
}

TYPED_TEST(FullUnsignedReadFilterTest, GroupByOptionalReturnsStoredKey) {
    auto result = QuerySet<FullUnsignedRec, TypeParam>{}
                          .template group_by<fields::FullUnsignedRec.opt_amount>()
                          .count()
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    using Row = std::tuple<std::optional<std::uint64_t>, std::int64_t>;
    EXPECT_EQ(sorted(result.value()), (std::vector<Row>{{std::nullopt, 1}, {0, 1}, {kAboveInt64, 1}, {kMax, 1}}));
}

// Aggregate RESULTS are not read as the column type: AVG/MIN/MAX are std::optional<double>
// (#416), so a full_unsigned operand reaches them as a number the database computed. MIN/MAX
// keep the order (lexicographic TEXT == numeric on SQLite). SUM is rejected (see above).
TYPED_TEST(FullUnsignedReadFilterTest, MinMaxOverFullRange) {
    auto qs  = QuerySet<FullUnsignedRec, TypeParam>{};
    auto min = qs.template min<fields::FullUnsignedRec.amount>().execute();
    auto max = qs.template max<fields::FullUnsignedRec.amount>().execute();
    ASSERT_TRUE(min.has_value()) << min.error().message();
    ASSERT_TRUE(max.has_value()) << max.error().message();
    ASSERT_TRUE(min.value().has_value());
    ASSERT_TRUE(max.value().has_value());
    EXPECT_EQ(*min.value(), 0.0);
    EXPECT_EQ(*max.value(), static_cast<double>(kMax));
}

TYPED_TEST(FullUnsignedReadFilterTest, AvgWithinInt64Range) {
    auto avg = QuerySet<FullUnsignedRec, TypeParam>{}
                       .where(fields::FullUnsignedRec.amount < kAboveInt64)
                       .template avg<fields::FullUnsignedRec.amount>()
                       .execute();
    ASSERT_TRUE(avg.has_value()) << avg.error().message();
    ASSERT_TRUE(avg.value().has_value());
    EXPECT_EQ(*avg.value(), 2.5);
}

// ── #924: WHERE binds the same zero-padded text the column stores ───────────────────────────

TYPED_TEST(FullUnsignedReadFilterTest, EqualZero) {
    EXPECT_EQ(this->labels_where(fields::FullUnsignedRec.amount == std::uint64_t{0}), (Labels{"r1"}));
}
TYPED_TEST(FullUnsignedReadFilterTest, EqualSmall) {
    EXPECT_EQ(this->labels_where(fields::FullUnsignedRec.amount == kSmall), (Labels{"r4"}));
}
TYPED_TEST(FullUnsignedReadFilterTest, EqualNarrowUnsignedOperand) {
    EXPECT_EQ(this->labels_where(fields::FullUnsignedRec.amount == 5U), (Labels{"r4"}));
}
TYPED_TEST(FullUnsignedReadFilterTest, EqualAboveInt64Max) {
    EXPECT_EQ(this->labels_where(fields::FullUnsignedRec.amount == kAboveInt64), (Labels{"r2"}));
}
TYPED_TEST(FullUnsignedReadFilterTest, EqualUint64Max) {
    EXPECT_EQ(this->labels_where(fields::FullUnsignedRec.amount == kMax), (Labels{"r3"}));
}
TYPED_TEST(FullUnsignedReadFilterTest, NotEqualAboveInt64Max) {
    EXPECT_EQ(this->labels_where(fields::FullUnsignedRec.amount != kAboveInt64), (Labels{"r1", "r3", "r4"}));
}
TYPED_TEST(FullUnsignedReadFilterTest, GreaterThanSmall) {
    EXPECT_EQ(this->labels_where(fields::FullUnsignedRec.amount > kSmall), (Labels{"r2", "r3"}));
}
TYPED_TEST(FullUnsignedReadFilterTest, GreaterEqualAboveInt64Max) {
    EXPECT_EQ(this->labels_where(fields::FullUnsignedRec.amount >= kAboveInt64), (Labels{"r2", "r3"}));
}
TYPED_TEST(FullUnsignedReadFilterTest, LessThanAboveInt64Max) {
    EXPECT_EQ(this->labels_where(fields::FullUnsignedRec.amount < kAboveInt64), (Labels{"r1", "r4"}));
}
TYPED_TEST(FullUnsignedReadFilterTest, LessEqualSmall) {
    EXPECT_EQ(this->labels_where(fields::FullUnsignedRec.amount <= kSmall), (Labels{"r1", "r4"}));
}
TYPED_TEST(FullUnsignedReadFilterTest, BetweenSmallAndAboveInt64Max) {
    EXPECT_EQ(this->labels_where(fields::FullUnsignedRec.amount.between(kSmall, kAboveInt64)), (Labels{"r2", "r4"}));
}
TYPED_TEST(FullUnsignedReadFilterTest, BetweenFullRange) {
    EXPECT_EQ(
            this->labels_where(fields::FullUnsignedRec.amount.between(std::uint64_t{0}, std::uint64_t{kMax})),
            (Labels{"r1", "r2", "r3", "r4"})
    );
}
TYPED_TEST(FullUnsignedReadFilterTest, InAboveInt64Max) {
    EXPECT_EQ(this->labels_where(fields::FullUnsignedRec.amount.in(kSmall, kMax)), (Labels{"r3", "r4"}));
}
TYPED_TEST(FullUnsignedReadFilterTest, InNarrowUnsignedAndUint64Max) {
    EXPECT_EQ(this->labels_where(fields::FullUnsignedRec.amount.in(5U, kMax)), (Labels{"r3", "r4"}));
}
TYPED_TEST(FullUnsignedReadFilterTest, InZeroAndAboveInt64Max) {
    EXPECT_EQ(
            this->labels_where(fields::FullUnsignedRec.amount.in(std::uint64_t{0}, kAboveInt64)), (Labels{"r1", "r2"})
    );
}

// The nullable column binds the same text; IS NULL is unaffected.
TYPED_TEST(FullUnsignedReadFilterTest, OptionalEqualUint64Max) {
    EXPECT_EQ(this->labels_where(fields::FullUnsignedRec.opt_amount == kMax), (Labels{"r3"}));
}
TYPED_TEST(FullUnsignedReadFilterTest, OptionalGreaterThanZero) {
    EXPECT_EQ(this->labels_where(fields::FullUnsignedRec.opt_amount > std::uint64_t{0}), (Labels{"r2", "r3"}));
}
TYPED_TEST(FullUnsignedReadFilterTest, OptionalIn) {
    EXPECT_EQ(this->labels_where(fields::FullUnsignedRec.opt_amount.in(std::uint64_t{0}, kMax)), (Labels{"r1", "r3"}));
}
TYPED_TEST(FullUnsignedReadFilterTest, OptionalIsNull) {
    EXPECT_EQ(this->labels_where(fields::FullUnsignedRec.opt_amount.is_null()), (Labels{"r4"}));
}

// A conditional DELETE and UPDATE share the WHERE binder.
TYPED_TEST(FullUnsignedReadFilterTest, ConditionalEraseAboveInt64Max) {
    auto erased = QuerySet<FullUnsignedRec, TypeParam>{}
                          .where(fields::FullUnsignedRec.amount >= kAboveInt64)
                          .erase()
                          .execute();
    ASSERT_TRUE(erased.has_value()) << erased.error().message();
    EXPECT_EQ(this->labels_where(fields::FullUnsignedRec.id > 0), (Labels{"r1", "r4"}));
}

TYPED_TEST(FullUnsignedReadFilterTest, ConditionalUpdateAboveInt64Max) {
    auto updated = QuerySet<FullUnsignedRec, TypeParam>{}
                           .where(fields::FullUnsignedRec.amount >= kAboveInt64)
                           .template update<fields::FullUnsignedRec.label>(FullUnsignedRec{.label = "big"})
                           .execute();
    ASSERT_TRUE(updated.has_value()) << updated.error().message();
    EXPECT_EQ(this->labels_where(fields::FullUnsignedRec.label == "big"), (Labels{"big", "big"}));
    EXPECT_EQ(this->labels_where(fields::FullUnsignedRec.amount < kAboveInt64), (Labels{"r1", "r4"}));
}

// HAVING runs through the same Field operators.
TYPED_TEST(FullUnsignedReadFilterTest, HavingAboveInt64Max) {
    auto result = QuerySet<FullUnsignedRec, TypeParam>{}
                          .template group_by<fields::FullUnsignedRec.amount>()
                          .having(fields::FullUnsignedRec.amount > kAboveInt64)
                          .count()
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    using Row = std::tuple<std::uint64_t, std::int64_t>;
    EXPECT_EQ(sorted(result.value()), (std::vector<Row>{{kMax, 1}}));
}

// HAVING after the aggregate — the other chaining position.
TYPED_TEST(FullUnsignedReadFilterTest, HavingAfterCountAboveInt64Max) {
    auto result = QuerySet<FullUnsignedRec, TypeParam>{}
                          .template group_by<fields::FullUnsignedRec.amount>()
                          .count()
                          .having(fields::FullUnsignedRec.amount >= kAboveInt64)
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    using Row = std::tuple<std::uint64_t, std::int64_t>;
    EXPECT_EQ(sorted(result.value()), (std::vector<Row>{{kAboveInt64, 1}, {kMax, 1}}));
}

TYPED_TEST(FullUnsignedReadFilterTest, HavingIn) {
    auto result = QuerySet<FullUnsignedRec, TypeParam>{}
                          .template group_by<fields::FullUnsignedRec.amount>()
                          .having(fields::FullUnsignedRec.amount.in(5U, kMax))
                          .count()
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    using Row = std::tuple<std::uint64_t, std::int64_t>;
    EXPECT_EQ(sorted(result.value()), (std::vector<Row>{{kSmall, 1}, {kMax, 1}}));
}

TYPED_TEST(FullUnsignedReadFilterTest, HavingBetween) {
    auto result = QuerySet<FullUnsignedRec, TypeParam>{}
                          .template group_by<fields::FullUnsignedRec.amount>()
                          .count()
                          .having(fields::FullUnsignedRec.amount.between(std::uint64_t{0}, std::uint64_t{kSmall}))
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    using Row = std::tuple<std::uint64_t, std::int64_t>;
    EXPECT_EQ(sorted(result.value()), (std::vector<Row>{{0, 1}, {kSmall, 1}}));
}

// The bound value is the stored text: '00000000000000000005', not the integer 5.
TYPED_TEST(FullUnsignedReadFilterTest, BindsZeroPaddedText) {
    auto sql = QuerySet<FullUnsignedRec, TypeParam>{}.where(fields::FullUnsignedRec.amount == kSmall).select().to_sql();
    ASSERT_TRUE(sql.has_value()) << sql.error().message();
    EXPECT_TRUE(sql.value().contains("'00000000000000000005'")) << sql.value();
}

// NOLINTEND(misc-const-correctness)
