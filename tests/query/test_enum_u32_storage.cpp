#include <gtest/gtest.h>
#include "test_db_helpers.h"

// NOLINTBEGIN(misc-const-correctness)

// #973: an enum whose underlying type is a 32-bit UNSIGNED integer must be stored with its full
// magnitude. bind_enum and normalize_operand picked the width by sizeof alone, so a 4-byte
// unsigned value went through static_cast<int>: an enumerator above INT_MAX was stored (and
// filtered) negative. Equality and the read-back round trip still worked, which hid it, but
// ORDER BY and every range filter (>, <, between) disagreed with the C++ values. The same class
// as #729 for a plain `unsigned int` field.
//
// Seeds four rows, in this insert order:
//   r1: perm=HighBit (2^31)
//   r2: perm=Low     (1)
//   r3: perm=Top     (2^32 - 1)
//   r4: perm=IntMax  (2^31 - 1)
// opt_perm mirrors perm except r4, where it is NULL (the std::optional<enum> path).

import storm;
import std;

using storm::QuerySet;

#include "test_fixture.h" // NOSONAR cpp:S954

enum class Eu32Perm : std::uint32_t { Low = 1, IntMax = 0x7FFF'FFFF, HighBit = 0x8000'0000, Top = 0xFFFF'FFFF };

struct Eu32PermRec {
    [[= storm::primary]] int id{};
    Eu32Perm                 perm{};
    std::optional<Eu32Perm>  opt_perm;
    std::string              label;
};

namespace fields {
    inline constexpr auto Eu32PermRec = storm::fields_of<::Eu32PermRec>;
} // namespace fields

template <typename ConnType> class EnumU32StorageTest : public StormTestFixture<Eu32PermRec, ConnType> {
  public:
    auto on_after_setup(const std::shared_ptr<ConnType>&) -> void override {
        std::vector<Eu32PermRec> batch = {
                {.perm = Eu32Perm::HighBit, .opt_perm = Eu32Perm::HighBit, .label = "r1"},
                {.perm = Eu32Perm::Low, .opt_perm = Eu32Perm::Low, .label = "r2"},
                {.perm = Eu32Perm::Top, .opt_perm = Eu32Perm::Top, .label = "r3"},
                {.perm = Eu32Perm::IntMax, .opt_perm = std::nullopt, .label = "r4"},
        };
        ASSERT_TRUE((QuerySet<Eu32PermRec, ConnType>{}.insert(batch).execute().has_value()));
    }

    static auto labels_where(auto expr) -> std::vector<std::string> {
        auto result = QuerySet<Eu32PermRec, ConnType>{}.where(expr).select().execute();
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

    static auto all_labels() -> std::vector<std::string> {
        return labels_where(fields::Eu32PermRec.id > 0);
    }
};

TYPED_TEST_SUITE(EnumU32StorageTest, DatabaseTypes);

using Labels = std::vector<std::string>;

// The column must hold the unsigned magnitude, not its signed 32-bit reinterpretation.
TYPED_TEST(EnumU32StorageTest, RawStoredValueKeepsMagnitude) {
    const auto conn = storm::db::BasicDefaultConnection<TypeParam>::get();
    auto       stmt = conn->prepare(R"(SELECT "perm" FROM "eu32permrec" ORDER BY "id")");
    ASSERT_TRUE(stmt.has_value()) << stmt.error().message();
    std::vector<std::int64_t> raw;
    while (true) {
        auto row = stmt->step();
        ASSERT_TRUE(row.has_value()) << row.error().message();
        if (!row.value()) {
            break;
        }
        raw.push_back(stmt->extract_int64(0));
    }
    EXPECT_EQ(raw, (std::vector<std::int64_t>{2'147'483'648LL, 1LL, 4'294'967'295LL, 2'147'483'647LL}));
}

TYPED_TEST(EnumU32StorageTest, OrderByKeepsMagnitudeOrder) {
    auto result = QuerySet<Eu32PermRec, TypeParam>{}.template order_by<fields::Eu32PermRec.perm>().select().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    Labels labels;
    for (const auto& row : result.value()) {
        labels.push_back(row.label);
    }
    EXPECT_EQ(labels, (Labels{"r2", "r4", "r1", "r3"}));
}

TYPED_TEST(EnumU32StorageTest, RoundTripsEveryValue) {
    auto result = QuerySet<Eu32PermRec, TypeParam>{}.template order_by<fields::Eu32PermRec.id>().select().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    std::vector<Eu32Perm> perms;
    for (const auto& row : result.value()) {
        perms.push_back(row.perm);
    }
    EXPECT_TRUE((perms == std::vector<Eu32Perm>{Eu32Perm::HighBit, Eu32Perm::Low, Eu32Perm::Top, Eu32Perm::IntMax}));
}

TYPED_TEST(EnumU32StorageTest, EqualAboveIntMax) {
    EXPECT_EQ(this->labels_where(fields::Eu32PermRec.perm == Eu32Perm::Top), (Labels{"r3"}));
}
TYPED_TEST(EnumU32StorageTest, GreaterThanIntMax) {
    EXPECT_EQ(this->labels_where(fields::Eu32PermRec.perm > Eu32Perm::IntMax), (Labels{"r1", "r3"}));
}
TYPED_TEST(EnumU32StorageTest, GreaterEqualHighBit) {
    EXPECT_EQ(this->labels_where(fields::Eu32PermRec.perm >= Eu32Perm::HighBit), (Labels{"r1", "r3"}));
}
TYPED_TEST(EnumU32StorageTest, LessThanIntMax) {
    EXPECT_EQ(this->labels_where(fields::Eu32PermRec.perm < Eu32Perm::IntMax), (Labels{"r2"}));
}
TYPED_TEST(EnumU32StorageTest, LessEqualHighBit) {
    EXPECT_EQ(this->labels_where(fields::Eu32PermRec.perm <= Eu32Perm::HighBit), (Labels{"r1", "r2", "r4"}));
}
TYPED_TEST(EnumU32StorageTest, BetweenLowAndTop) {
    EXPECT_EQ(
            this->labels_where(fields::Eu32PermRec.perm.between(Eu32Perm::Low, Eu32Perm::Top)),
            (Labels{"r1", "r2", "r3", "r4"})
    );
}
TYPED_TEST(EnumU32StorageTest, InAboveIntMax) {
    EXPECT_EQ(this->labels_where(fields::Eu32PermRec.perm.in(Eu32Perm::HighBit, Eu32Perm::Top)), (Labels{"r1", "r3"}));
}

TYPED_TEST(EnumU32StorageTest, ConditionalEraseWithRangeFilter) {
    auto erased =
            QuerySet<Eu32PermRec, TypeParam>{}.where(fields::Eu32PermRec.perm > Eu32Perm::IntMax).erase().execute();
    ASSERT_TRUE(erased.has_value()) << erased.error().message();
    EXPECT_EQ(this->all_labels(), (Labels{"r2", "r4"}));
}

TYPED_TEST(EnumU32StorageTest, ConditionalUpdateWithRangeFilter) {
    auto updated = QuerySet<Eu32PermRec, TypeParam>{}
                           .where(fields::Eu32PermRec.perm >= Eu32Perm::HighBit)
                           .template update<fields::Eu32PermRec.label>(Eu32PermRec{.label = "high"})
                           .execute();
    ASSERT_TRUE(updated.has_value()) << updated.error().message();
    EXPECT_EQ(this->all_labels(), (Labels{"high", "high", "r2", "r4"}));
}

// update<perm>() binds the SET value through the same enum path as INSERT: the stored value must
// keep its magnitude there too, so a range filter afterwards still sees it above INT_MAX.
TYPED_TEST(EnumU32StorageTest, ConditionalUpdateSetsValueAboveIntMax) {
    auto updated = QuerySet<Eu32PermRec, TypeParam>{}
                           .where(fields::Eu32PermRec.perm == Eu32Perm::Low)
                           .template update<fields::Eu32PermRec.perm>(Eu32PermRec{.perm = Eu32Perm::Top})
                           .execute();
    ASSERT_TRUE(updated.has_value()) << updated.error().message();
    EXPECT_EQ(this->labels_where(fields::Eu32PermRec.perm > Eu32Perm::IntMax), (Labels{"r1", "r2", "r3"}));
}

// std::optional<enum>: the nullable column takes the same bind/WHERE/extract path as its inner
// enum, so its stored values must keep their magnitude too, and NULL stays NULL.
TYPED_TEST(EnumU32StorageTest, OptionalRoundTripsEveryValue) {
    auto result = QuerySet<Eu32PermRec, TypeParam>{}.template order_by<fields::Eu32PermRec.id>().select().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    std::vector<std::optional<Eu32Perm>> perms;
    for (const auto& row : result.value()) {
        perms.push_back(row.opt_perm);
    }
    EXPECT_TRUE((
            perms == std::vector<std::optional<Eu32Perm>>{Eu32Perm::HighBit, Eu32Perm::Low, Eu32Perm::Top, std::nullopt}
    ));
}
TYPED_TEST(EnumU32StorageTest, OptionalGreaterThanIntMax) {
    EXPECT_EQ(this->labels_where(fields::Eu32PermRec.opt_perm > Eu32Perm::IntMax), (Labels{"r1", "r3"}));
}
TYPED_TEST(EnumU32StorageTest, OptionalInAboveIntMax) {
    EXPECT_EQ(
            this->labels_where(fields::Eu32PermRec.opt_perm.in(Eu32Perm::HighBit, Eu32Perm::Top)), (Labels{"r1", "r3"})
    );
}

// Single-row INSERT takes the non-batch bind path.
TYPED_TEST(EnumU32StorageTest, SingleInsertKeepsMagnitude) {
    auto inserted =
            QuerySet<Eu32PermRec, TypeParam>{}.insert(Eu32PermRec{.perm = Eu32Perm::Top, .label = "r5"}).execute();
    ASSERT_TRUE(inserted.has_value()) << inserted.error().message();
    EXPECT_EQ(this->labels_where(fields::Eu32PermRec.perm > Eu32Perm::IntMax), (Labels{"r1", "r3", "r5"}));
}

// values<perm>() extracts through the projection path; ORDER BY must follow the magnitude.
TYPED_TEST(EnumU32StorageTest, ValuesOrderedByMagnitude) {
    auto result = QuerySet<Eu32PermRec, TypeParam>{}
                          .template order_by<fields::Eu32PermRec.perm>()
                          .template values<fields::Eu32PermRec.perm>()
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    std::vector<Eu32Perm> perms(result.value().begin(), result.value().end());
    EXPECT_TRUE((perms == std::vector<Eu32Perm>{Eu32Perm::Low, Eu32Perm::IntMax, Eu32Perm::HighBit, Eu32Perm::Top}));
}

// NOLINTEND(misc-const-correctness)
