#include <gtest/gtest.h>
#include "test_db_helpers.h"

// NOLINTBEGIN(misc-const-correctness)

// #1051: neither database has an unsigned 64-bit integer. A [[= storm::signed_storage]] member is
// stored in a signed column, so a value above INT64_MAX does not fit it. It used to be bound as a
// negative number with no error: select() read the original value back, but ORDER BY, comparisons
// and SUM saw the negative one. Now every write of, and every comparison with, such a value is an
// error. [[= storm::raw_bits]] is the opt-in to the old storage, for values that are only bits
// (hashes, masks).
// #1103: the same rule for an enum whose underlying type is an unsigned 64-bit one. It takes no
// annotation, so it has no opt-out.

import storm;
import std;

using storm::QuerySet;

#include "test_fixture.h" // NOSONAR cpp:S954

struct RangeRec {
    [[= storm::primary]] int                                 id{};
    [[= storm::unique]] std::string                          name;
    [[= storm::signed_storage]] std::uint64_t                amount{};
    [[= storm::signed_storage]] std::optional<std::uint64_t> opt_amount;
    [[= storm::signed_storage]] unsigned long                ulong_amount{};
    [[= storm::signed_storage]] unsigned long long           ullong_amount{};
    std::int64_t                                             signed_num{};
    int                                                      int_num{};
    short                                                    short_num{};
    std::optional<int>                                       opt_int;
    double                                                   real{};
};

struct BitsRec {
    [[= storm::primary]] int                           id{};
    [[= storm::unique]] std::string                    name;
    [[= storm::raw_bits]] std::uint64_t                hash{};
    [[= storm::raw_bits]] std::optional<std::uint64_t> opt_hash;
    [[= storm::raw_bits]] unsigned long long           ullong_hash{};
};

// signed_storage in a key: single, composite part, and the FK columns that hold a copy of it.
struct RangeKey {
    [[ = storm::primary_assigned, = storm::signed_storage ]] std::uint64_t id{};
    std::string                                                            label;
};

struct RangeParts {
    [[= storm::primary_part]] int                                      shard{};
    [[ = storm::primary_part, = storm::signed_storage ]] std::uint64_t serial{};
    int                                                                qty{};
};

struct RangeChild {
    [[= storm::primary]] int                    id{};
    [[= storm::fk<>]] RangeKey                  key;
    [[= storm::fk<>]] std::optional<RangeKey>   opt_key;
    [[= storm::fk<>]] std::optional<RangeParts> opt_parts;
};

// The junction shape: an FK that is itself a part of the key.
struct RangeLink {
    [[= storm::primary_part]][[= storm::fk<>]] RangeKey key;
    [[= storm::primary_part]] int                       slot{};
    int                                                 note{};
};

// The same shapes over a raw_bits key.
struct BitsKey {
    [[ = storm::primary_assigned, = storm::raw_bits ]] std::uint64_t hash{};
    std::string                                                      label;
};

struct BitsParts {
    [[= storm::primary_part]] int                                shard{};
    [[ = storm::primary_part, = storm::raw_bits ]] std::uint64_t hash{};
    int                                                          qty{};
};

struct BitsLink {
    [[= storm::primary_part]][[= storm::fk<>]] BitsKey key;
    [[= storm::primary_part]] int                      slot{};
    int                                                note{};
};

struct BitsChild {
    [[= storm::primary]] int                   id{};
    [[= storm::fk<>]] BitsKey                  key;
    [[= storm::fk<>]] std::optional<BitsKey>   opt_key;
    [[= storm::fk<>]] std::optional<BitsParts> opt_parts;
    [[= storm::fk<>]] std::optional<BitsLink>  opt_link;
};

// An FK whose column is a copy of an int key.
struct IntChild {
    [[= storm::primary]] int   id{};
    [[= storm::fk<>]] RangeRec rec;
};

struct RangeTag {
    [[= storm::primary]] int id{};
    std::string              label;
};

struct RangeOwner {
    [[= storm::primary]] int                          id{};
    [[= storm::signed_storage]] std::uint64_t         amount{};
    [[= storm::many_to_many<>]] std::vector<RangeTag> tags;
};

enum class RangeFlag : std::uint64_t {
    None    = 0,
    Five    = 5,
    Largest = 0x7FFF'FFFF'FFFF'FFFF, // INT64_MAX
    Above   = 0x8000'0000'0000'0000, // wrapped to INT64_MIN
    Top     = 0xFFFF'FFFF'FFFF'FFFF, // wrapped to -1
};
enum class RangeULongFlag : unsigned long { None = 0, Largest = 0x7FFF'FFFF'FFFF'FFFF, Above = 0x8000'0000'0000'0000 };
enum class RangeULLongFlag : unsigned long long {
    None    = 0,
    Largest = 0x7FFF'FFFF'FFFF'FFFF,
    Above   = 0x8000'0000'0000'0000
};
// Signed: every value fits, and -1 is not an overflow.
enum class RangeSignedFlag : std::int64_t { None = 0, Minus = -1 };

struct RangeEnumRec {
    [[= storm::primary]] int        id{};
    [[= storm::unique]] std::string name;
    RangeFlag                       flag{};
    std::optional<RangeFlag>        opt_flag;
    RangeULongFlag                  ulong_flag{};
    RangeULLongFlag                 ullong_flag{};
    RangeSignedFlag                 signed_flag{};
};

namespace fields {
    inline constexpr auto RangeEnumRec = storm::fields_of<::RangeEnumRec>;
    inline constexpr auto IntChild     = storm::fields_of<::IntChild>;
    inline constexpr auto RangeOwner   = storm::fields_of<::RangeOwner>;
    inline constexpr auto RangeRec     = storm::fields_of<::RangeRec>;
    inline constexpr auto BitsRec      = storm::fields_of<::BitsRec>;
    inline constexpr auto RangeKey     = storm::fields_of<::RangeKey>;
    inline constexpr auto RangeParts   = storm::fields_of<::RangeParts>;
    inline constexpr auto RangeChild   = storm::fields_of<::RangeChild>;
    inline constexpr auto BitsKey      = storm::fields_of<::BitsKey>;
    inline constexpr auto BitsChild    = storm::fields_of<::BitsChild>;
} // namespace fields

namespace {
    constexpr std::uint64_t kZero    = 0;
    constexpr std::uint64_t kLargest = std::numeric_limits<std::int64_t>::max();  // the last value that fits
    constexpr std::uint64_t kAbove   = kLargest + 1;                              // wrapped to INT64_MIN
    constexpr std::uint64_t kMax     = std::numeric_limits<std::uint64_t>::max(); // wrapped to -1

    template <typename Result> auto expect_ok(const Result& result) -> void {
        ASSERT_TRUE(result.has_value()) << result.error().message();
    }

    template <typename Result> auto expect_out_of_range(const Result& result) -> void {
        ASSERT_FALSE(result.has_value()) << "a value above INT64_MAX must be an error";
        EXPECT_TRUE(result.error().message().contains("INT64_MAX")) << result.error().message();
    }

    template <typename Qs> auto expect_count(Qs qs, std::int64_t expected) -> void {
        auto count = qs.count().execute();
        ASSERT_TRUE(count.has_value()) << count.error().message();
        EXPECT_EQ(count.value(), expected);
    }
} // namespace

// ── signed_storage: writes ─────────────────────────────────────────────────────────────────

template <typename ConnType> class SignedStorageRangeTest : public StormTestFixture<RangeRec, ConnType, IntChild> {
  public:
    using Qs = QuerySet<RangeRec, ConnType>;
};
TYPED_TEST_SUITE(SignedStorageRangeTest, DatabaseTypes);

TYPED_TEST(SignedStorageRangeTest, InsertAboveInt64MaxIsErrorForEveryMemberType) {
    typename TestFixture::Qs qs;
    expect_out_of_range(qs.insert(RangeRec{.name = "a", .amount = kAbove}).execute());
    expect_out_of_range(qs.insert(RangeRec{.name = "b", .amount = kMax}).execute());
    expect_out_of_range(qs.insert(RangeRec{.name = "c", .opt_amount = kAbove}).execute());
    expect_out_of_range(qs.insert(RangeRec{.name = "d", .ulong_amount = kAbove}).execute());
    expect_out_of_range(qs.insert(RangeRec{.name = "e", .ullong_amount = kAbove}).execute());
    expect_count(qs, 0);
}

// The boundary itself fits, and the cached statement is still usable after a refused bind.
TYPED_TEST(SignedStorageRangeTest, Int64MaxRoundTripsAfterARefusedInsert) {
    typename TestFixture::Qs qs;
    expect_out_of_range(qs.insert(RangeRec{.name = "a", .amount = kAbove}).execute());
    expect_ok(qs.insert(RangeRec{
                                .name          = "a",
                                .amount        = kLargest,
                                .opt_amount    = kLargest,
                                .ulong_amount  = kLargest,
                                .ullong_amount = kLargest
                        })
                      .execute());

    auto rows = qs.where(fields::RangeRec.amount == kLargest).select().execute();
    ASSERT_TRUE(rows.has_value()) << rows.error().message();
    ASSERT_EQ(rows->size(), 1);
    EXPECT_EQ(rows->begin()->amount, kLargest);
    EXPECT_EQ(rows->begin()->opt_amount, kLargest);
    EXPECT_EQ(rows->begin()->ulong_amount, kLargest);
    EXPECT_EQ(rows->begin()->ullong_amount, kLargest);
}

TYPED_TEST(SignedStorageRangeTest, BulkInsertAboveInt64MaxStoresNothing) {
    typename TestFixture::Qs qs;
    expect_out_of_range(
            qs.insert(std::vector<RangeRec>{{.name = "a", .amount = 1}, {.name = "b", .amount = kAbove}}).execute()
    );
    expect_count(qs, 0);
}

// Several chunks in one transaction: the chunks before the refused row are rolled back.
TYPED_TEST(SignedStorageRangeTest, ChunkedInsertAboveInt64MaxRollsBackEveryChunk) {
    constexpr int            kRows = 400; // more than one chunk (999 parameters each)
    std::vector<RangeRec>    rows;
    typename TestFixture::Qs qs;
    for (int i = 0; i < kRows; ++i) {
        rows.push_back({.name = std::format("row{}", i), .amount = static_cast<std::uint64_t>(i)});
    }
    rows.back().amount = kAbove;
    expect_out_of_range(qs.insert(rows).execute());
    expect_count(qs, 0);

    // Inside a caller's transaction the finished chunks stay until the caller rolls back.
    auto conn = storm::db::DefaultConnection<TypeParam>::get();
    {
        auto txn = storm::begin(conn);
        ASSERT_TRUE(txn.has_value()) << txn.error().message();
        expect_out_of_range(qs.insert(rows).execute());
        auto count = qs.count().execute();
        ASSERT_TRUE(count.has_value()) << count.error().message();
        EXPECT_GT(count.value(), 0);
    } // no commit: ROLLBACK
    expect_count(qs, 0);
}

TYPED_TEST(SignedStorageRangeTest, UpdateAboveInt64MaxLeavesTheRow) {
    typename TestFixture::Qs qs;
    auto                     id = qs.insert(RangeRec{.name = "a", .amount = 5}).execute();
    ASSERT_TRUE(id.has_value()) << id.error().message();
    const int key = static_cast<int>(id.value());

    expect_out_of_range(qs.update(RangeRec{.id = key, .name = "a", .amount = kAbove}).execute());
    expect_out_of_range(qs.update(RangeRec{.id = key, .name = "a", .opt_amount = kAbove}).execute());
    expect_out_of_range(qs.update(std::vector<RangeRec>{
                                          {.id = key, .name = "a", .amount = 6},
                                          {.id = key, .name = "a", .amount = kAbove},
                                  })
                                .execute());
    expect_count(qs.where(fields::RangeRec.amount == 5), 1);
}

TYPED_TEST(SignedStorageRangeTest, ConditionalUpdateAboveInt64MaxLeavesTheRow) {
    typename TestFixture::Qs qs;
    expect_ok(qs.insert(RangeRec{.name = "a", .amount = 5}).execute());

    expect_out_of_range(qs.where(fields::RangeRec.name == "a")
                                .template update<fields::RangeRec.amount>(RangeRec{.amount = kAbove})
                                .execute());
    expect_out_of_range(qs.template update_all<fields::RangeRec.amount>(RangeRec{.amount = kAbove}).execute());
    // The out-of-range value in the filter: it used to select the rows holding -1.
    expect_out_of_range(qs.where(fields::RangeRec.amount != kMax)
                                .template update<fields::RangeRec.amount>(RangeRec{.amount = 9})
                                .execute());
    expect_count(qs.where(fields::RangeRec.amount == 5), 1);
}

TYPED_TEST(SignedStorageRangeTest, UpsertAboveInt64MaxLeavesTheRow) {
    typename TestFixture::Qs qs;
    expect_ok(qs.insert(RangeRec{.name = "a", .amount = 5}).execute());

    const RangeRec above{.name = "a", .amount = kAbove};
    expect_out_of_range(qs.insert(above)
                                .template on_conflict<fields::RangeRec.name>()
                                .template update<fields::RangeRec.amount>()
                                .execute());
    expect_out_of_range(qs.insert(above).template on_conflict<fields::RangeRec.name>().nothing().execute());
    expect_count(qs.where(fields::RangeRec.amount == 5), 1);
}

// ── signed_storage: filters ────────────────────────────────────────────────────────────────

TYPED_TEST(SignedStorageRangeTest, EveryComparisonAboveInt64MaxIsError) {
    typename TestFixture::Qs qs;
    expect_ok(qs.insert(RangeRec{.name = "a", .amount = 5}).execute());
    constexpr auto amount = fields::RangeRec.amount;

    expect_out_of_range(qs.where(amount == kAbove).select().execute());
    expect_out_of_range(qs.where(amount != kAbove).select().execute());
    expect_out_of_range(qs.where(amount > kAbove).select().execute());
    expect_out_of_range(qs.where(amount >= kAbove).select().execute());
    expect_out_of_range(qs.where(amount < kAbove).select().execute());
    expect_out_of_range(qs.where(amount <= kMax).select().execute());
    expect_out_of_range(qs.where(amount.in(std::uint64_t{5}, kAbove)).select().execute());
    expect_out_of_range(qs.where(amount.between(kZero, kAbove)).select().execute());
    expect_out_of_range(qs.where(amount.between(kAbove, kMax)).select().execute());
    expect_out_of_range(qs.where(fields::RangeRec.opt_amount == kAbove).select().execute());
    expect_out_of_range(qs.where(fields::RangeRec.ulong_amount == kAbove).select().execute());
    expect_out_of_range(qs.where(fields::RangeRec.ullong_amount == kAbove).select().execute());

    // The largest value that fits still works in each form.
    expect_count(qs.where(amount < kLargest), 1);
    expect_count(qs.where(amount.in(std::uint64_t{5}, kLargest)), 1);
    expect_count(qs.where(amount.between(kZero, kLargest)), 1);
}

// The same unsigned operand wraps against any other number column too.
TYPED_TEST(SignedStorageRangeTest, UnsignedOperandAboveInt64MaxIsErrorOnSignedAndFloatingColumns) {
    typename TestFixture::Qs qs;
    expect_ok(qs.insert(RangeRec{.name = "a", .signed_num = -1, .real = -1.0}).execute());
    expect_out_of_range(qs.where(fields::RangeRec.signed_num == kMax).select().execute());
    expect_out_of_range(qs.where(fields::RangeRec.signed_num.in(kMax)).select().execute());
    expect_out_of_range(qs.where(fields::RangeRec.signed_num.between(kZero, kMax)).select().execute());
    expect_out_of_range(qs.where(fields::RangeRec.id == kMax).select().execute());
    expect_out_of_range(qs.where(fields::RangeRec.real == kMax).select().execute());
    expect_count(qs.where(fields::RangeRec.real.in(kMax)), 0); // converted to the column's double, exact enough
}

// in() converts to the column's type first: UINT64_MAX became the int -1 and selected that row.
TYPED_TEST(SignedStorageRangeTest, InAboveInt64MaxIsErrorOnNarrowColumns) {
    typename TestFixture::Qs qs;
    auto                     conn = storm::db::DefaultConnection<TypeParam>::get();
    expect_ok(conn->execute(
            R"(INSERT INTO "rangerec" ("id", "name", "amount", "ulong_amount", "ullong_amount", "signed_num",)"
            R"( "int_num", "short_num", "opt_int", "real") VALUES (-1, 'a', 0, 0, 0, 0, -1, -1, -1, 0))"
    ));
    expect_ok(conn->execute(R"(INSERT INTO "intchild" ("rec_id") VALUES (-1))"));
    QuerySet<IntChild, TypeParam> children;

    expect_out_of_range(children.where(fields::IntChild.rec.in(kMax)).erase().execute());
    expect_count(children, 1);
    expect_out_of_range(qs.where(fields::RangeRec.id.in(kMax)).erase().execute());
    expect_out_of_range(qs.where(fields::RangeRec.id.in(1, kMax)).select().execute());
    expect_out_of_range(qs.where(fields::RangeRec.int_num.in(kMax)).select().execute());
    expect_out_of_range(qs.where(fields::RangeRec.short_num.in(kMax)).select().execute());
    expect_out_of_range(qs.where(fields::RangeRec.opt_int.in(kMax)).select().execute());
    expect_count(qs.where(fields::RangeRec.id.in(-1)), 1);
}

// rows() reports the bind error as its only element.
TYPED_TEST(SignedStorageRangeTest, RowsYieldsTheErrorOnce) {
    typename TestFixture::Qs qs;
    expect_ok(qs.insert(RangeRec{.name = "a", .amount = 5}).execute());
    auto filtered = qs.where(fields::RangeRec.amount < kAbove);
    int  yielded  = 0;
    for (auto&& row : filtered.rows()) {
        expect_out_of_range(row);
        ++yielded;
    }
    EXPECT_EQ(yielded, 1);
    expect_count(qs.where(fields::RangeRec.amount < kLargest), 1);
}

TYPED_TEST(SignedStorageRangeTest, FilterErrorReachesEveryQueryForm) {
    typename TestFixture::Qs qs;
    expect_ok(qs.insert(RangeRec{.name = "a", .amount = 5}).execute());
    const auto above = fields::RangeRec.amount < kAbove;
    const auto fits  = fields::RangeRec.amount == 5;

    expect_out_of_range(qs.where(fits && above).select().execute());
    expect_out_of_range(qs.where(above || fits).select().execute());
    expect_out_of_range(qs.where(!above).select().execute());
    expect_out_of_range(qs.where(above).count().execute());
    expect_out_of_range(qs.where(above).first().execute());
    expect_out_of_range(qs.where(above).get().execute());
    expect_out_of_range(qs.where(above).template values<fields::RangeRec.name>().execute());
    expect_out_of_range(qs.where(above).template distinct<fields::RangeRec.name>().execute());
    expect_out_of_range(qs.where(fits).union_(qs.where(above)).execute());
    expect_out_of_range(qs.where(above).erase().execute());
    expect_out_of_range(
            qs.template group_by<fields::RangeRec.amount>().having(fields::RangeRec.amount < kAbove).count().execute()
    );
    expect_count(qs, 1);
}

// The two-query m2m load runs in its own transaction, which the refused filter must close.
template <typename ConnType> class SignedStorageM2MTest : public StormTestFixture<RangeTag, ConnType, RangeOwner> {};
TYPED_TEST_SUITE(SignedStorageM2MTest, DatabaseTypes);

TYPED_TEST(SignedStorageM2MTest, FilterErrorLeavesTheConnectionUsable) {
    auto conn = storm::db::DefaultConnection<TypeParam>::get();
    expect_ok(QuerySet<RangeTag, TypeParam>{}.insert(RangeTag{.label = "t"}).execute());
    expect_ok(QuerySet<RangeOwner, TypeParam>{}.insert(RangeOwner{.amount = 5}).execute());
    expect_ok(conn->execute(R"(INSERT INTO "rangeowner_tags" ("rangeowner_id", "rangetag_id") VALUES (1, 1))"));

    QuerySet<RangeOwner, TypeParam> qs;
    auto                            joined = qs.template join<fields::RangeOwner.tags>();
    expect_out_of_range(joined.where(fields::RangeOwner.amount < kAbove).select().execute());
    EXPECT_FALSE(conn->in_transaction());

    auto rows = joined.where(fields::RangeOwner.amount < kLargest).select().execute();
    ASSERT_TRUE(rows.has_value()) << rows.error().message();
    ASSERT_EQ(rows->size(), 1);
    EXPECT_EQ(rows->begin()->tags.size(), 1);
}

// ── enums with an unsigned 64-bit underlying type (#1103) ──────────────────────────────────

template <typename ConnType> class EnumStorageRangeTest : public StormTestFixture<RangeEnumRec, ConnType> {
  public:
    using Qs = QuerySet<RangeEnumRec, ConnType>;
};
TYPED_TEST_SUITE(EnumStorageRangeTest, DatabaseTypes);

TYPED_TEST(EnumStorageRangeTest, InsertAboveInt64MaxIsErrorForEveryUnderlyingType) {
    typename TestFixture::Qs qs;
    expect_out_of_range(qs.insert(RangeEnumRec{.name = "a", .flag = RangeFlag::Above}).execute());
    expect_out_of_range(qs.insert(RangeEnumRec{.name = "b", .flag = RangeFlag::Top}).execute());
    expect_out_of_range(qs.insert(RangeEnumRec{.name = "c", .opt_flag = RangeFlag::Above}).execute());
    expect_out_of_range(qs.insert(RangeEnumRec{.name = "d", .ulong_flag = RangeULongFlag::Above}).execute());
    expect_out_of_range(qs.insert(RangeEnumRec{.name = "e", .ullong_flag = RangeULLongFlag::Above}).execute());
    expect_count(qs, 0);
}

TYPED_TEST(EnumStorageRangeTest, Int64MaxRoundTripsAfterARefusedInsert) {
    typename TestFixture::Qs qs;
    expect_out_of_range(qs.insert(RangeEnumRec{.name = "a", .flag = RangeFlag::Above}).execute());
    expect_ok(qs.insert(RangeEnumRec{
                                .name        = "a",
                                .flag        = RangeFlag::Largest,
                                .opt_flag    = RangeFlag::Largest,
                                .ulong_flag  = RangeULongFlag::Largest,
                                .ullong_flag = RangeULLongFlag::Largest,
                                .signed_flag = RangeSignedFlag::Minus
                        })
                      .execute());

    auto rows = qs.where(fields::RangeEnumRec.flag == RangeFlag::Largest).select().execute();
    ASSERT_TRUE(rows.has_value()) << rows.error().message();
    ASSERT_EQ(rows->size(), 1);
    EXPECT_EQ(rows->begin()->flag, RangeFlag::Largest);
    EXPECT_EQ(rows->begin()->opt_flag, RangeFlag::Largest);
    EXPECT_EQ(rows->begin()->ulong_flag, RangeULongFlag::Largest);
    EXPECT_EQ(rows->begin()->ullong_flag, RangeULLongFlag::Largest);
    EXPECT_EQ(rows->begin()->signed_flag, RangeSignedFlag::Minus);
    expect_count(qs.where(fields::RangeEnumRec.signed_flag == RangeSignedFlag::Minus), 1);
}

TYPED_TEST(EnumStorageRangeTest, BulkInsertAboveInt64MaxStoresNothing) {
    typename TestFixture::Qs qs;
    expect_out_of_range(qs.insert(
                                  std::vector<RangeEnumRec>{
                                          {.name = "a", .flag = RangeFlag::Five}, {.name = "b", .flag = RangeFlag::Top}
                                  }
    ).execute());
    expect_count(qs, 0);
}

TYPED_TEST(EnumStorageRangeTest, UpdateAboveInt64MaxLeavesTheRow) {
    typename TestFixture::Qs qs;
    auto                     id = qs.insert(RangeEnumRec{.name = "a", .flag = RangeFlag::Five}).execute();
    ASSERT_TRUE(id.has_value()) << id.error().message();
    const int key = static_cast<int>(id.value());

    expect_out_of_range(qs.update(RangeEnumRec{.id = key, .name = "a", .flag = RangeFlag::Above}).execute());
    expect_out_of_range(qs.update(RangeEnumRec{.id = key, .name = "a", .opt_flag = RangeFlag::Above}).execute());
    expect_out_of_range(qs.update(std::vector<RangeEnumRec>{
                                          {.id = key, .name = "a", .flag = RangeFlag::None},
                                          {.id = key, .name = "a", .flag = RangeFlag::Above},
                                  })
                                .execute());
    expect_count(qs.where(fields::RangeEnumRec.flag == RangeFlag::Five), 1);
}

TYPED_TEST(EnumStorageRangeTest, ConditionalUpdateAboveInt64MaxLeavesTheRow) {
    typename TestFixture::Qs qs;
    expect_ok(qs.insert(RangeEnumRec{.name = "a", .flag = RangeFlag::Five}).execute());
    const RangeEnumRec above{.flag = RangeFlag::Above, .opt_flag = RangeFlag::Above};

    expect_out_of_range(
            qs.where(fields::RangeEnumRec.name == "a").template update<fields::RangeEnumRec.flag>(above).execute()
    );
    expect_out_of_range(qs.template update_all<fields::RangeEnumRec.flag>(above).execute());
    expect_out_of_range(qs.template update_all<fields::RangeEnumRec.opt_flag>(above).execute());
    // The out-of-range value in the filter.
    expect_out_of_range(qs.where(fields::RangeEnumRec.flag != RangeFlag::Top)
                                .template update<fields::RangeEnumRec.flag>(RangeEnumRec{})
                                .execute());
    expect_count(qs.where(fields::RangeEnumRec.flag == RangeFlag::Five), 1);
}

TYPED_TEST(EnumStorageRangeTest, UpsertAboveInt64MaxLeavesTheRow) {
    typename TestFixture::Qs qs;
    expect_ok(qs.insert(RangeEnumRec{.name = "a", .flag = RangeFlag::Five}).execute());

    const RangeEnumRec above{.name = "a", .flag = RangeFlag::Above};
    expect_out_of_range(qs.insert(above)
                                .template on_conflict<fields::RangeEnumRec.name>()
                                .template update<fields::RangeEnumRec.flag>()
                                .execute());
    expect_out_of_range(qs.insert(above).template on_conflict<fields::RangeEnumRec.name>().nothing().execute());
    expect_count(qs.where(fields::RangeEnumRec.flag == RangeFlag::Five), 1);
}

TYPED_TEST(EnumStorageRangeTest, EveryComparisonAboveInt64MaxIsError) {
    typename TestFixture::Qs qs;
    expect_ok(qs.insert(RangeEnumRec{.name = "a", .flag = RangeFlag::Five}).execute());
    constexpr auto flag = fields::RangeEnumRec.flag;

    expect_out_of_range(qs.where(flag == RangeFlag::Above).select().execute());
    expect_out_of_range(qs.where(flag != RangeFlag::Above).select().execute());
    expect_out_of_range(qs.where(flag > RangeFlag::Above).select().execute());
    expect_out_of_range(qs.where(flag >= RangeFlag::Above).select().execute());
    expect_out_of_range(qs.where(flag < RangeFlag::Above).select().execute());
    expect_out_of_range(qs.where(flag <= RangeFlag::Top).select().execute());
    expect_out_of_range(qs.where(flag.in(RangeFlag::Five, RangeFlag::Above)).select().execute());
    expect_out_of_range(qs.where(flag.between(RangeFlag::None, RangeFlag::Above)).select().execute());
    expect_out_of_range(qs.where(flag.between(RangeFlag::Above, RangeFlag::Top)).select().execute());
    expect_out_of_range(qs.where(fields::RangeEnumRec.opt_flag == RangeFlag::Above).select().execute());
    expect_out_of_range(qs.where(fields::RangeEnumRec.opt_flag.in(RangeFlag::Above)).select().execute());
    expect_out_of_range(qs.where(fields::RangeEnumRec.ulong_flag == RangeULongFlag::Above).select().execute());
    expect_out_of_range(qs.where(fields::RangeEnumRec.ullong_flag == RangeULLongFlag::Above).select().execute());

    // The largest value that fits still works in each form.
    expect_count(qs.where(flag < RangeFlag::Largest), 1);
    expect_count(qs.where(flag.in(RangeFlag::Five, RangeFlag::Largest)), 1);
    expect_count(qs.where(flag.between(RangeFlag::None, RangeFlag::Largest)), 1);
}

TYPED_TEST(EnumStorageRangeTest, FilterErrorReachesEveryQueryForm) {
    typename TestFixture::Qs qs;
    expect_ok(qs.insert(RangeEnumRec{.name = "a", .flag = RangeFlag::Five}).execute());
    const auto above = fields::RangeEnumRec.flag < RangeFlag::Above;
    const auto fits  = fields::RangeEnumRec.flag == RangeFlag::Five;

    expect_out_of_range(qs.where(fits && above).select().execute());
    expect_out_of_range(qs.where(!above).count().execute());
    expect_out_of_range(qs.where(above).erase().execute());
    expect_out_of_range(qs.template group_by<fields::RangeEnumRec.flag>()
                                .having(fields::RangeEnumRec.flag < RangeFlag::Above)
                                .count()
                                .execute());
    expect_out_of_range(qs.template group_by<fields::RangeEnumRec.flag>()
                                .having(fields::RangeEnumRec.flag.in(RangeFlag::Above))
                                .count()
                                .execute());
    expect_count(qs, 1);
}

// Rows written before #1103 hold the negative number; reading them back is unchanged.
TYPED_TEST(EnumStorageRangeTest, StoredNegativeNumberReadsBackAsTheOriginalValue) {
    typename TestFixture::Qs qs;
    auto                     conn = storm::db::DefaultConnection<TypeParam>::get();
    expect_ok(conn->execute(
            R"(INSERT INTO "rangeenumrec" ("name", "flag", "ulong_flag", "ullong_flag", "signed_flag"))"
            R"( VALUES ('old', -1, 0, 0, 0))"
    ));
    auto rows = qs.select().execute();
    ASSERT_TRUE(rows.has_value()) << rows.error().message();
    ASSERT_EQ(rows->size(), 1);
    EXPECT_EQ(rows->begin()->flag, RangeFlag::Top);
}

// ── raw_bits: today's storage, unchanged ───────────────────────────────────────────────────

template <typename ConnType> class RawBitsTest : public StormTestFixture<BitsRec, ConnType> {
  public:
    using Qs = QuerySet<BitsRec, ConnType>;
};
TYPED_TEST_SUITE(RawBitsTest, DatabaseTypes);

TYPED_TEST(RawBitsTest, FullRangeRoundTripsAndCompares) {
    typename TestFixture::Qs qs;
    expect_ok(qs.insert(BitsRec{.name = "max", .hash = kMax, .opt_hash = kAbove, .ullong_hash = kMax}).execute());
    expect_ok(
            qs.insert(std::vector<BitsRec>{{.name = "above", .hash = kAbove}, {.name = "small", .hash = 5}}).execute()
    );

    auto rows = qs.where(fields::BitsRec.hash == kMax).select().execute();
    ASSERT_TRUE(rows.has_value()) << rows.error().message();
    ASSERT_EQ(rows->size(), 1);
    EXPECT_EQ(rows->begin()->name, "max");
    EXPECT_EQ(rows->begin()->hash, kMax);
    EXPECT_EQ(rows->begin()->opt_hash, kAbove);
    EXPECT_EQ(rows->begin()->ullong_hash, kMax);

    expect_count(qs.where(fields::BitsRec.hash != kMax), 2);
    expect_count(qs.where(fields::BitsRec.hash.in(kMax, kAbove)), 2);
    expect_count(qs.where(fields::BitsRec.opt_hash == kAbove), 1);
    expect_count(qs.where(fields::BitsRec.opt_hash.is_null()), 2);
}

// The stored number is the signed one: a value above INT64_MAX sorts first.
TYPED_TEST(RawBitsTest, OrderingAndRangesUseTheSignedNumber) {
    typename TestFixture::Qs qs;
    expect_ok(
            qs.insert(std::vector<BitsRec>{{.name = "small", .hash = 5}, {.name = "huge", .hash = kAbove}}).execute()
    );
    auto rows = qs.template order_by<fields::BitsRec.hash>().select().execute();
    ASSERT_TRUE(rows.has_value()) << rows.error().message();
    ASSERT_EQ(rows->size(), 2);
    EXPECT_EQ(rows->begin()->name, "huge");
    expect_count(qs.where(fields::BitsRec.hash > 0), 1);
    expect_count(qs.where(fields::BitsRec.hash.between(kAbove, kMax)), 1); // INT64_MIN .. -1
}

TYPED_TEST(RawBitsTest, UpdateAndUpsertStoreTheBits) {
    typename TestFixture::Qs qs;
    auto                     id = qs.insert(BitsRec{.name = "a", .hash = 5}).execute();
    ASSERT_TRUE(id.has_value()) << id.error().message();

    expect_ok(qs.update(BitsRec{.id = static_cast<int>(id.value()), .name = "a", .hash = kAbove}).execute());
    expect_count(qs.where(fields::BitsRec.hash == kAbove), 1);
    expect_ok(qs.where(fields::BitsRec.hash == kAbove)
                      .template update<fields::BitsRec.hash>(BitsRec{.hash = kAbove + 1})
                      .execute());
    expect_count(qs.where(fields::BitsRec.hash == kAbove + 1), 1);
    expect_ok(qs.insert(BitsRec{.name = "a", .hash = kMax})
                      .template on_conflict<fields::BitsRec.name>()
                      .template update<fields::BitsRec.hash>()
                      .execute());
    expect_count(qs.where(fields::BitsRec.hash == kMax), 1);
    expect_ok(qs.where(fields::BitsRec.hash == kMax).erase().execute());
    expect_count(qs, 0);
}

// ── Keys, and the FK columns that hold a copy of one ───────────────────────────────────────

template <typename ConnType>
class SignedStorageKeyTest : public StormTestFixture<RangeKey, ConnType, RangeParts, RangeChild, RangeLink> {
  public:
    // Rows whose key is -1 in the database: what kMax used to be bound as.
    static auto insert_negative_keys() -> void {
        auto conn = storm::db::DefaultConnection<ConnType>::get();
        expect_ok(conn->execute(R"(INSERT INTO "rangekey" ("id", "label") VALUES (-1, 'old'))"));
        expect_ok(conn->execute(R"(INSERT INTO "rangeparts" ("shard", "serial", "qty") VALUES (1, -1, 7))"));
        expect_ok(conn->execute(R"(INSERT INTO "rangelink" ("key_id", "slot", "note") VALUES (-1, 1, 7))"));
    }
};
TYPED_TEST_SUITE(SignedStorageKeyTest, DatabaseTypes);

TYPED_TEST(SignedStorageKeyTest, InsertOfKeyAboveInt64MaxIsError) {
    QuerySet<RangeKey, TypeParam>   keys;
    QuerySet<RangeParts, TypeParam> parts;
    expect_out_of_range(keys.insert(RangeKey{.id = kAbove}).execute());
    expect_out_of_range(keys.insert(std::vector<RangeKey>{{.id = 1}, {.id = kAbove}}).execute());
    expect_out_of_range(keys.insert(RangeKey{.id = kAbove})
                                .template on_conflict<fields::RangeKey.id>()
                                .template update<fields::RangeKey.label>()
                                .execute());
    expect_out_of_range(parts.insert(RangeParts{.shard = 1, .serial = kAbove}).execute());
    expect_ok(keys.insert(RangeKey{.id = kLargest}).execute());
    expect_ok(parts.insert(RangeParts{.shard = 1, .serial = kLargest}).execute());
    expect_count(keys, 1);
    expect_count(parts, 1);
}

// The WHERE of a by-key UPDATE / DELETE: kMax used to match the row whose key is -1.
TYPED_TEST(SignedStorageKeyTest, UpdateAndEraseByKeyAboveInt64MaxAreErrors) {
    this->insert_negative_keys();
    QuerySet<RangeKey, TypeParam>   keys;
    QuerySet<RangeParts, TypeParam> parts;
    QuerySet<RangeLink, TypeParam>  links;

    expect_out_of_range(keys.update(RangeKey{.id = kMax, .label = "x"}).execute());
    expect_out_of_range(parts.update(RangeParts{.shard = 1, .serial = kMax, .qty = 9}).execute());
    expect_out_of_range(links.update(RangeLink{.key = {.id = kMax}, .slot = 1, .note = 9}).execute());
    expect_out_of_range(links.erase(RangeLink{.key = {.id = kMax}, .slot = 1}).execute());
    expect_out_of_range(parts.erase(RangeParts{.shard = 1, .serial = kMax}).execute());
    expect_out_of_range(
            parts.erase(std::vector<RangeParts>{{.shard = 1, .serial = kMax}, {.shard = 2, .serial = 1}}).execute()
    );
    expect_out_of_range(keys.erase(std::vector<RangeKey>{{.id = 1}, {.id = kMax}}).execute());
    expect_count(links, 1);
    expect_count(parts, 1);
    expect_count(keys, 1);
}

TYPED_TEST(SignedStorageKeyTest, ForeignKeyAboveInt64MaxIsError) {
    this->insert_negative_keys();
    expect_ok(QuerySet<RangeKey, TypeParam>{}.insert(RangeKey{.id = 1}).execute());
    QuerySet<RangeChild, TypeParam> children;
    QuerySet<RangeLink, TypeParam>  links;

    expect_out_of_range(children.insert(RangeChild{.key = {.id = kMax}}).execute());
    expect_out_of_range(children.insert(RangeChild{.key = {.id = 1}, .opt_key = RangeKey{.id = kMax}}).execute());
    expect_out_of_range(
            children.insert(RangeChild{.key = {.id = 1}, .opt_parts = RangeParts{.shard = 1, .serial = kMax}}).execute()
    );
    expect_out_of_range(links.insert(RangeLink{.key = {.id = kMax}, .slot = 2}).execute());
    expect_count(children, 0);
    expect_count(links, 1);

    expect_out_of_range(children.where(fields::RangeChild.key == kMax).select().execute());
    expect_out_of_range(children.where(fields::RangeChild.opt_key.in(kMax)).select().execute());
    // JOIN path: the filter is on the base model's own FK column.
    expect_out_of_range(
            children.template join<fields::RangeChild.key>().where(fields::RangeChild.key != kMax).select().execute()
    );
}

template <typename ConnType>
class RawBitsKeyTest : public StormTestFixture<BitsKey, ConnType, BitsParts, BitsLink, BitsChild> {};
TYPED_TEST_SUITE(RawBitsKeyTest, DatabaseTypes);

TYPED_TEST(RawBitsKeyTest, KeysAndForeignKeysHoldTheFullRange) {
    QuerySet<BitsKey, TypeParam>   keys;
    QuerySet<BitsParts, TypeParam> parts;
    QuerySet<BitsLink, TypeParam>  links;
    QuerySet<BitsChild, TypeParam> children;

    expect_ok(keys.insert(BitsKey{.hash = kMax, .label = "max"}).execute());
    expect_ok(parts.insert(BitsParts{.shard = 1, .hash = kAbove}).execute());
    expect_ok(links.insert(BitsLink{.key = {.hash = kMax}, .slot = 1}).execute());
    expect_ok(children.insert(BitsChild{
                                      .key       = {.hash = kMax},
                                      .opt_key   = BitsKey{.hash = kMax},
                                      .opt_parts = BitsParts{.shard = 1, .hash = kAbove},
                                      .opt_link  = BitsLink{.key = {.hash = kMax}, .slot = 1}
                              })
                      .execute());

    auto rows = children.template join<fields::BitsChild.key>()
                        .where(fields::BitsChild.key == kMax && fields::BitsChild.opt_key.in(kMax))
                        .select()
                        .execute();
    ASSERT_TRUE(rows.has_value()) << rows.error().message();
    ASSERT_EQ(rows->size(), 1);
    EXPECT_EQ(rows->begin()->key.hash, kMax);
    EXPECT_EQ(rows->begin()->key.label, "max");
    ASSERT_TRUE(rows->begin()->opt_parts.has_value());
    EXPECT_EQ(rows->begin()->opt_parts->hash, kAbove);
    ASSERT_TRUE(rows->begin()->opt_link.has_value());
    EXPECT_EQ(rows->begin()->opt_link->key.hash, kMax);

    expect_ok(parts.update(BitsParts{.shard = 1, .hash = kAbove, .qty = 3}).execute());
    expect_ok(links.update(BitsLink{.key = {.hash = kMax}, .slot = 1, .note = 4}).execute());
    expect_ok(keys.update(BitsKey{.hash = kMax, .label = "new"}).execute());
    expect_count(keys.where(fields::BitsKey.label == "new"), 1);

    expect_ok(children.where(fields::BitsChild.key == kMax).erase().execute());
    expect_ok(links.erase(BitsLink{.key = {.hash = kMax}, .slot = 1}).execute());
    expect_ok(parts.erase(BitsParts{.shard = 1, .hash = kAbove}).execute());
    expect_ok(keys.erase(BitsKey{.hash = kMax}).execute());
    expect_count(links, 0);
    expect_count(parts, 0);
    expect_count(keys, 0);
}

// NOLINTEND(misc-const-correctness)
