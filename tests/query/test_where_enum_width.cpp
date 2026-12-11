#include <gtest/gtest.h>
#include "test_db_helpers.h"

// NOLINTBEGIN(misc-const-correctness)

// #923: a WHERE operand of a 64-bit-underlying enum must be bound with its full width, the
// same width INSERT binds it with (bind_enum). normalize_operand used to fold every enum to
// `int`, so an enumerator above INT_MAX lost its high bits: `perm == Perm::Admin` (2^40) bound
// 0, matched nothing — or, as here, the row that really holds 0. Every filter path folds
// through normalize_operand: the comparisons, between(), in(), HAVING, and the WHERE of a
// conditional erase()/update().
//
// Seeds three rows:
//   r1: perm=None  (0),    level=Low  (-(2^40))
//   r2: perm=Admin (2^40), level=Mid  (2^35)
//   r3: perm=Owner (2^41), level=High (2^36)

import storm;
import std;

using storm::QuerySet;

#include "test_fixture.h" // NOSONAR cpp:S954

enum class WeWidePerm : std::uint64_t { None = 0, Admin = 1ULL << 40U, Owner = 1ULL << 41U };
enum class WeWideLevel : std::int64_t { Low = -(1LL << 40U), Mid = 1LL << 35U, High = 1LL << 36U };

struct WeWideEnumRec {
    [[= storm::primary]] int id{};
    WeWidePerm               perm{};
    WeWideLevel              level{};
    std::string              label;
};

namespace fields {
    inline constexpr auto WeWideEnumRec = storm::fields_of<::WeWideEnumRec>;
} // namespace fields

template <typename ConnType> class WhereEnumWidthTest : public StormTestFixture<WeWideEnumRec, ConnType> {
  public:
    auto on_after_setup(const std::shared_ptr<ConnType>&) -> void override {
        std::vector<WeWideEnumRec> batch = {
                {.perm = WeWidePerm::None, .level = WeWideLevel::Low, .label = "r1"},
                {.perm = WeWidePerm::Admin, .level = WeWideLevel::Mid, .label = "r2"},
                {.perm = WeWidePerm::Owner, .level = WeWideLevel::High, .label = "r3"},
        };
        ASSERT_TRUE((QuerySet<WeWideEnumRec, ConnType>{}.insert(batch).execute().has_value()));
    }

    static auto labels_where(auto expr) -> std::vector<std::string> {
        auto result = QuerySet<WeWideEnumRec, ConnType>{}.where(expr).select().execute();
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
        return labels_where(fields::WeWideEnumRec.id > 0);
    }
};

TYPED_TEST_SUITE(WhereEnumWidthTest, DatabaseTypes);

using Labels = std::vector<std::string>;

// ===== unsigned 64-bit underlying =====

TYPED_TEST(WhereEnumWidthTest, EqualAboveIntMax) {
    EXPECT_EQ(this->labels_where(fields::WeWideEnumRec.perm == WeWidePerm::Admin), (Labels{"r2"}));
}
TYPED_TEST(WhereEnumWidthTest, NotEqualAboveIntMax) {
    EXPECT_EQ(this->labels_where(fields::WeWideEnumRec.perm != WeWidePerm::Admin), (Labels{"r1", "r3"}));
}
TYPED_TEST(WhereEnumWidthTest, GreaterAboveIntMax) {
    EXPECT_EQ(this->labels_where(fields::WeWideEnumRec.perm > WeWidePerm::Admin), (Labels{"r3"}));
}
TYPED_TEST(WhereEnumWidthTest, GreaterEqualAboveIntMax) {
    EXPECT_EQ(this->labels_where(fields::WeWideEnumRec.perm >= WeWidePerm::Admin), (Labels{"r2", "r3"}));
}
TYPED_TEST(WhereEnumWidthTest, LessAboveIntMax) {
    EXPECT_EQ(this->labels_where(fields::WeWideEnumRec.perm < WeWidePerm::Owner), (Labels{"r1", "r2"}));
}
TYPED_TEST(WhereEnumWidthTest, LessEqualAboveIntMax) {
    EXPECT_EQ(this->labels_where(fields::WeWideEnumRec.perm <= WeWidePerm::Admin), (Labels{"r1", "r2"}));
}
TYPED_TEST(WhereEnumWidthTest, BetweenAboveIntMax) {
    EXPECT_EQ(
            this->labels_where(fields::WeWideEnumRec.perm.between(WeWidePerm::Admin, WeWidePerm::Owner)),
            (Labels{"r2", "r3"})
    );
}
TYPED_TEST(WhereEnumWidthTest, InAboveIntMax) {
    EXPECT_EQ(
            this->labels_where(fields::WeWideEnumRec.perm.in(WeWidePerm::Admin, WeWidePerm::Owner)),
            (Labels{"r2", "r3"})
    );
}

// ===== signed 64-bit underlying, below INT_MIN and above INT_MAX =====

TYPED_TEST(WhereEnumWidthTest, SignedEqualBelowIntMin) {
    EXPECT_EQ(this->labels_where(fields::WeWideEnumRec.level == WeWideLevel::Low), (Labels{"r1"}));
}
TYPED_TEST(WhereEnumWidthTest, SignedGreaterAboveIntMax) {
    EXPECT_EQ(this->labels_where(fields::WeWideEnumRec.level > WeWideLevel::Mid), (Labels{"r3"}));
}
TYPED_TEST(WhereEnumWidthTest, SignedBetweenAcrossZero) {
    EXPECT_EQ(
            this->labels_where(fields::WeWideEnumRec.level.between(WeWideLevel::Low, WeWideLevel::Mid)),
            (Labels{"r1", "r2"})
    );
}
TYPED_TEST(WhereEnumWidthTest, SignedIn) {
    EXPECT_EQ(
            this->labels_where(fields::WeWideEnumRec.level.in(WeWideLevel::Low, WeWideLevel::High)),
            (Labels{"r1", "r3"})
    );
}

// ===== the other paths that fold an enum operand =====

TYPED_TEST(WhereEnumWidthTest, HavingAboveIntMax) {
    auto result = QuerySet<WeWideEnumRec, TypeParam>{}
                          .template group_by<fields::WeWideEnumRec.perm>()
                          .having(fields::WeWideEnumRec.perm == WeWidePerm::Owner)
                          .count()
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    ASSERT_EQ(result.value().size(), 1U);
    const auto [perm, count] = *result.value().begin();
    EXPECT_TRUE(perm == WeWidePerm::Owner) << "HAVING kept the group of " << std::to_underlying(perm);
    EXPECT_EQ(count, 1);
}

TYPED_TEST(WhereEnumWidthTest, ConditionalEraseAboveIntMax) {
    auto erased = QuerySet<WeWideEnumRec, TypeParam>{}
                          .where(fields::WeWideEnumRec.perm == WeWidePerm::Admin)
                          .erase()
                          .execute();
    ASSERT_TRUE(erased.has_value()) << erased.error().message();
    EXPECT_EQ(this->all_labels(), (Labels{"r1", "r3"}));
}

TYPED_TEST(WhereEnumWidthTest, ConditionalUpdateAboveIntMax) {
    auto updated = QuerySet<WeWideEnumRec, TypeParam>{}
                           .where(fields::WeWideEnumRec.perm == WeWidePerm::Owner)
                           .template update<fields::WeWideEnumRec.label>(WeWideEnumRec{.label = "owner"})
                           .execute();
    ASSERT_TRUE(updated.has_value()) << updated.error().message();
    EXPECT_EQ(this->all_labels(), (Labels{"owner", "r1", "r2"}));
}

// NOLINTEND(misc-const-correctness)
