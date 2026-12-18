#include <gtest/gtest.h>
#include "test_db_helpers.h"

// NOLINTBEGIN(misc-const-correctness)

// #900: a LEFT JOIN on a nullable FK decided "no match" by testing the joined target's
// FIRST selected column for NULL. That column is the target's first declared member,
// which need not be its primary key: a matched target whose first member is a NULL
// optional came back as std::nullopt. The match test now reads the target's primary-key
// column, which is NOT NULL on every matched row and NULL only when the LEFT JOIN found
// nothing.
//
// The targets cover each way the key can sit after a nullable column:
//   PnCity — a nullable text column, then a single-column PK;
//   PnPart — a nullable FK to a composite-PK target (two columns), then a nullable text
//            column, then the PK, so the key's column offset must count the FK's width;
//   PnSlot — a nullable text column, then a two-part composite PK.

import storm;
import std;

using storm::QuerySet;

#include "test_fixture.h" // NOSONAR cpp:S954

struct PnLine {
    [[= storm::primary_part]] int order_id{};
    [[= storm::primary_part]] int product_id{};
};

struct PnCity {
    std::optional<std::string> nickname;
    [[= storm::primary]] int   id{};
    std::string                name;
};

struct PnPart {
    [[= storm::fk<storm::RefAction::SetNull>]] std::optional<PnLine> line;
    std::optional<std::string>                                       label;
    [[= storm::primary]] int                                         id{};
    std::string                                                      code;
};

struct PnSlot {
    std::optional<std::string>    memo;
    [[= storm::primary_part]] int row{};
    [[= storm::primary_part]] int col{};
    std::string                   tag;
};

struct PnHouse {
    [[= storm::primary]] int                                         id{};
    std::string                                                      label;
    [[= storm::fk<storm::RefAction::SetNull>]] std::optional<PnCity> city;
    [[= storm::fk<storm::RefAction::SetNull>]] std::optional<PnPart> part;
    [[= storm::fk<storm::RefAction::SetNull>]] std::optional<PnSlot> slot;
    int                                                              value{};
};

namespace fields {
    inline constexpr auto PnHouse = storm::fields_of<::PnHouse>;
} // namespace fields

// Seeds three houses:
//   "matched-null-first" — every FK set, each target's first column NULL;
//   "unmatched"          — every FK NULL;
//   "matched-full"       — every FK set, each target's first column non-NULL.
template <typename ConnType>
class LeftJoinPkNotFirstTest : public StormTestFixture<PnLine, ConnType, PnCity, PnPart, PnSlot, PnHouse> {
  public:
    int null_city_id{};
    int full_city_id{};
    int null_part_id{};
    int full_part_id{};

    auto on_after_setup(const std::shared_ptr<ConnType>& /*conn*/) -> void override {
        ASSERT_TRUE((QuerySet<PnLine, ConnType>{}.insert(PnLine{.order_id = 1, .product_id = 10}).execute()));

        QuerySet<PnCity, ConnType> city_qs;
        auto null_city = city_qs.insert(PnCity{.nickname = std::nullopt, .name = "Lviv"}).execute();
        ASSERT_TRUE(null_city.has_value()) << null_city.error().message();
        null_city_id   = static_cast<int>(*null_city);
        auto full_city = city_qs.insert(PnCity{.nickname = "K", .name = "Kyiv"}).execute();
        ASSERT_TRUE(full_city.has_value()) << full_city.error().message();
        full_city_id = static_cast<int>(*full_city);

        QuerySet<PnPart, ConnType> part_qs;
        auto null_part = part_qs.insert(PnPart{.line = std::nullopt, .label = std::nullopt, .code = "p1"}).execute();
        ASSERT_TRUE(null_part.has_value()) << null_part.error().message();
        null_part_id = static_cast<int>(*null_part);
        auto full_part =
                part_qs.insert(PnPart{.line = PnLine{.order_id = 1, .product_id = 10}, .label = "L", .code = "p2"})
                        .execute();
        ASSERT_TRUE(full_part.has_value()) << full_part.error().message();
        full_part_id = static_cast<int>(*full_part);

        QuerySet<PnSlot, ConnType> slot_qs;
        ASSERT_TRUE((slot_qs.insert(PnSlot{.memo = std::nullopt, .row = 1, .col = 2, .tag = "s1"}).execute()));
        ASSERT_TRUE((slot_qs.insert(PnSlot{.memo = "m", .row = 3, .col = 4, .tag = "s2"}).execute()));

        QuerySet<PnHouse, ConnType> house_qs;
        ASSERT_TRUE((house_qs.insert(PnHouse{
                                             .label = "matched-null-first",
                                             .city  = PnCity{.id = null_city_id},
                                             .part  = PnPart{.id = null_part_id},
                                             .slot  = PnSlot{.row = 1, .col = 2},
                                             .value = 1,
                                     })
                             .execute()));
        ASSERT_TRUE((house_qs.insert(PnHouse{.label = "unmatched", .value = 2}).execute()));
        ASSERT_TRUE((house_qs.insert(PnHouse{
                                             .label = "matched-full",
                                             .city  = PnCity{.id = full_city_id},
                                             .part  = PnPart{.id = full_part_id},
                                             .slot  = PnSlot{.row = 3, .col = 4},
                                             .value = 3,
                                     })
                             .execute()));
    }

    // The rows of a select() result, ordered by value so the assertions are positional.
    static auto sorted(const auto& rows) -> std::vector<PnHouse> {
        std::vector<PnHouse> out(rows.begin(), rows.end());
        std::ranges::sort(out, {}, &PnHouse::value);
        return out;
    }
};

TYPED_TEST_SUITE(LeftJoinPkNotFirstTest, DatabaseTypes);

// A matched single-column-PK target whose first column is NULL is still loaded.
TYPED_TEST(LeftJoinPkNotFirstTest, MatchedTargetWithNullFirstColumnIsLoaded) {
    QuerySet<PnHouse, TypeParam> qs;
    auto                         result = qs.template left_join<fields::PnHouse.city>().select().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    const auto houses = this->sorted(*result);
    ASSERT_EQ(houses.size(), 3U);

    ASSERT_TRUE(houses[0].city.has_value()) << "matched row with a NULL first column came back as no match";
    EXPECT_EQ(houses[0].city->id, this->null_city_id);
    EXPECT_FALSE(houses[0].city->nickname.has_value());
    EXPECT_EQ(houses[0].city->name, "Lviv");

    EXPECT_FALSE(houses[1].city.has_value());

    ASSERT_TRUE(houses[2].city.has_value());
    EXPECT_EQ(houses[2].city->id, this->full_city_id);
    EXPECT_EQ(houses[2].city->nickname, "K");
    EXPECT_EQ(houses[2].city->name, "Kyiv");
}

// The key sits after a two-column composite FK and a nullable column: its offset counts
// the FK's width, and a NULL in the FK's columns does not read as "no match".
TYPED_TEST(LeftJoinPkNotFirstTest, MatchedTargetAfterMultiColumnFkIsLoaded) {
    QuerySet<PnHouse, TypeParam> qs;
    auto                         result = qs.template left_join<fields::PnHouse.part>().select().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    const auto houses = this->sorted(*result);
    ASSERT_EQ(houses.size(), 3U);

    ASSERT_TRUE(houses[0].part.has_value()) << "matched row with a NULL first column came back as no match";
    EXPECT_EQ(houses[0].part->id, this->null_part_id);
    EXPECT_FALSE(houses[0].part->line.has_value());
    EXPECT_FALSE(houses[0].part->label.has_value());
    EXPECT_EQ(houses[0].part->code, "p1");

    EXPECT_FALSE(houses[1].part.has_value());

    ASSERT_TRUE(houses[2].part.has_value());
    EXPECT_EQ(houses[2].part->id, this->full_part_id);
    ASSERT_TRUE(houses[2].part->line.has_value());
    EXPECT_EQ(houses[2].part->line->order_id, 1);
    EXPECT_EQ(houses[2].part->line->product_id, 10);
    EXPECT_EQ(houses[2].part->label, "L");
    EXPECT_EQ(houses[2].part->code, "p2");
}

// A composite-PK target whose first column is NULL is still loaded.
TYPED_TEST(LeftJoinPkNotFirstTest, MatchedCompositeTargetWithNullFirstColumnIsLoaded) {
    QuerySet<PnHouse, TypeParam> qs;
    auto                         result = qs.template left_join<fields::PnHouse.slot>().select().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    const auto houses = this->sorted(*result);
    ASSERT_EQ(houses.size(), 3U);

    ASSERT_TRUE(houses[0].slot.has_value()) << "matched row with a NULL first column came back as no match";
    EXPECT_EQ(houses[0].slot->row, 1);
    EXPECT_EQ(houses[0].slot->col, 2);
    EXPECT_FALSE(houses[0].slot->memo.has_value());
    EXPECT_EQ(houses[0].slot->tag, "s1");

    EXPECT_FALSE(houses[1].slot.has_value());

    ASSERT_TRUE(houses[2].slot.has_value());
    EXPECT_EQ(houses[2].slot->row, 3);
    EXPECT_EQ(houses[2].slot->col, 4);
    EXPECT_EQ(houses[2].slot->memo, "m");
    EXPECT_EQ(houses[2].slot->tag, "s2");
}

// All three in one statement: each joined block's key offset is relative to its own
// block, after the previous blocks' columns.
TYPED_TEST(LeftJoinPkNotFirstTest, SeveralLeftJoinsUseEachTargetsKeyColumn) {
    QuerySet<PnHouse, TypeParam> qs;
    auto result = qs.template left_join<fields::PnHouse.city, fields::PnHouse.part, fields::PnHouse.slot>()
                          .select()
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    const auto houses = this->sorted(*result);
    ASSERT_EQ(houses.size(), 3U);

    EXPECT_TRUE(houses[0].city.has_value());
    EXPECT_TRUE(houses[0].part.has_value());
    EXPECT_TRUE(houses[0].slot.has_value());
    EXPECT_EQ(houses[0].label, "matched-null-first");

    EXPECT_FALSE(houses[1].city.has_value());
    EXPECT_FALSE(houses[1].part.has_value());
    EXPECT_FALSE(houses[1].slot.has_value());

    ASSERT_TRUE(houses[2].city.has_value());
    ASSERT_TRUE(houses[2].part.has_value());
    ASSERT_TRUE(houses[2].slot.has_value());
    EXPECT_EQ(houses[2].city->name, "Kyiv");
    EXPECT_EQ(houses[2].part->code, "p2");
    EXPECT_EQ(houses[2].slot->tag, "s2");
}

// first() shares the extraction.
TYPED_TEST(LeftJoinPkNotFirstTest, FirstLoadsMatchedTargetWithNullFirstColumn) {
    QuerySet<PnHouse, TypeParam> qs;
    auto result = qs.template left_join<fields::PnHouse.city>().where(fields::PnHouse.value == 1).first().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    ASSERT_TRUE(result->has_value());
    ASSERT_TRUE((*result)->city.has_value());
    EXPECT_EQ((*result)->city->name, "Lviv");
}

// NOLINTEND(misc-const-correctness)
