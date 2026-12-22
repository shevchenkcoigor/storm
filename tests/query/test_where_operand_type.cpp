// #997: an operand of where() / having() must fit the type of the column it is compared with. The
// operators used to check only that the operand can be bound, so `name > 30` and `age == "old"`
// compiled. `age == "old"` then matched nothing on SQLite and failed on PostgreSQL, and
// `age > 24.5` worked on SQLite and failed on PostgreSQL.

#include <gtest/gtest.h>
#include <meta>

#include "test_db_helpers.h"

import storm;
import std;

#include "test_fixture.h" // NOSONAR cpp:S954
#include "test_operand_concepts.h"

namespace {

    enum class OtColor { Red, Green, Blue };
    enum class OtShape { Round, Square };
    enum OtPlainEnum { OtPlainZero, OtPlainOne };

    struct OtOwner {
        [[= storm::primary]] int id{};
        std::string              name;
    };

    struct OtRow {
        [[= storm::primary]] int                  id{};
        std::string                               name;
        std::optional<std::string>                nickname;
        int                                       age{};
        std::optional<int>                        score;
        short                                     small{};
        std::int64_t                              big{};
        [[= storm::signed_storage]] std::uint64_t total{};
        double                                    salary{};
        std::optional<float>                      ratio;
        bool                                      active{};
        std::optional<bool>                       flag;
        OtColor                                   color{};
        std::optional<OtColor>                    accent;
        [[= storm::fk<>]] OtOwner                 owner;
    };

    // Compile-time only: column types the runtime rows below do not need.
    struct OtOther {
        [[= storm::primary]] int                   id{};
        char                                       grade{};
        std::uint8_t                               tiny{};
        [[= storm::full_unsigned]] std::uint64_t   huge{};
        storm::UUID                                uuid;
        std::chrono::system_clock::time_point      created_at;
        std::chrono::year_month_day                on_date;
        [[= storm::fk<>]] std::optional<OtOwner>   maybe_owner;
        std::chrono::seconds                       elapsed{};
        std::filesystem::path                      file;
        std::vector<std::byte>                     blob;
        std::optional<std::chrono::year_month_day> maybe_date;
    };

} // namespace

namespace fields {

    inline constexpr auto OtRow   = storm::fields_of<::OtRow>;
    inline constexpr auto OtOther = storm::fields_of<::OtOther>;

} // namespace fields

// ── Integer columns: any integer, nothing else ─────────────────────────────────────────────────
static_assert(AcceptsOrderedOperand<fields::OtRow.age, int>);
static_assert(AcceptsOrderedOperand<fields::OtRow.age, const int&>, "cv-ref must not hide the operand type");
static_assert(AcceptsOrderedOperand<fields::OtRow.age, short>);
static_assert(AcceptsOrderedOperand<fields::OtRow.age, std::int64_t>);
static_assert(AcceptsOrderedOperand<fields::OtRow.age, unsigned int>);
static_assert(AcceptsOrderedOperand<fields::OtRow.age, std::uint64_t>);
static_assert(AcceptsOrderedOperand<fields::OtRow.age, std::uint8_t>);
static_assert(AcceptsOrderedOperand<fields::OtRow.small, int>);
static_assert(AcceptsOrderedOperand<fields::OtRow.big, int>);
static_assert(AcceptsOrderedOperand<fields::OtRow.total, int>);
static_assert(AcceptsOrderedOperand<fields::OtRow.score, int>, "std::optional<int> compares as int");
static_assert(AcceptsOrderedOperand<fields::OtOther.tiny, int>);

static_assert(RejectsOperand<fields::OtRow.age, const char*>, "age == \"old\" must not compile");
static_assert(RejectsOperand<fields::OtRow.age, const char (&)[4]>, "a string literal is an array, not a pointer");
static_assert(RejectsOperand<fields::OtRow.age, std::string>);
static_assert(RejectsOperand<fields::OtRow.age, std::string_view>);
static_assert(RejectsOperand<fields::OtRow.age, double>, "a floating operand needs a floating column");
static_assert(RejectsOperand<fields::OtRow.age, float>);
static_assert(RejectsOperand<fields::OtRow.age, long double>);
static_assert(RejectsOperand<fields::OtRow.age, bool>);
static_assert(RejectsOperand<fields::OtRow.age, char>, "'5' is 53, not 5");
static_assert(RejectsOperand<fields::OtRow.age, char32_t>);
static_assert(RejectsOperand<fields::OtRow.age, OtColor>);
static_assert(RejectsOperand<fields::OtRow.age, OtPlainEnum>, "an unscoped enum is not an integer operand either");
static_assert(RejectsOperand<fields::OtRow.age, storm::UUID>);
static_assert(RejectsOperand<fields::OtRow.age, std::chrono::system_clock::time_point>);
static_assert(RejectsOperand<fields::OtRow.age, std::optional<int>>);
static_assert(RejectsOperand<fields::OtRow.score, const char*>, "nullable column, same rule");
static_assert(RejectsOperand<fields::OtRow.score, double>);
static_assert(RejectsOperand<fields::OtRow.big, double>);
static_assert(RejectsOperand<fields::OtRow.small, const char*>);
static_assert(RejectsOperand<fields::OtRow.total, double>);

// A char column stores an integer, so it takes its own type as well as integers.
static_assert(AcceptsOrderedOperand<fields::OtOther.grade, char>);
static_assert(AcceptsOrderedOperand<fields::OtOther.grade, int>);
static_assert(RejectsOperand<fields::OtOther.grade, const char*>);
static_assert(RejectsOperand<fields::OtOther.grade, bool>);

// ── Floating columns: floating or integer ──────────────────────────────────────────────────────
static_assert(AcceptsOrderedOperand<fields::OtRow.salary, double>);
static_assert(AcceptsOrderedOperand<fields::OtRow.salary, float>);
static_assert(AcceptsOrderedOperand<fields::OtRow.salary, int>);
static_assert(AcceptsOrderedOperand<fields::OtRow.salary, std::int64_t>);
static_assert(AcceptsOrderedOperand<fields::OtRow.ratio, float>);
static_assert(AcceptsOrderedOperand<fields::OtRow.ratio, double>);
static_assert(AcceptsOrderedOperand<fields::OtRow.ratio, int>);
static_assert(RejectsOperand<fields::OtRow.salary, const char*>);
static_assert(RejectsOperand<fields::OtRow.salary, std::string>);
static_assert(RejectsOperand<fields::OtRow.salary, bool>);
static_assert(RejectsOperand<fields::OtRow.salary, char>);
static_assert(RejectsOperand<fields::OtRow.salary, OtColor>);
static_assert(RejectsOperand<fields::OtRow.ratio, const char*>);

// ── Text columns: a string literal, std::string or std::string_view ────────────────────────────
static_assert(AcceptsOrderedOperand<fields::OtRow.name, const char*>);
static_assert(AcceptsOrderedOperand<fields::OtRow.name, const char (&)[4]>);
static_assert(AcceptsOrderedOperand<fields::OtRow.name, std::string>);
static_assert(AcceptsOrderedOperand<fields::OtRow.name, const std::string&>);
static_assert(AcceptsOrderedOperand<fields::OtRow.name, std::string_view>);
static_assert(AcceptsOrderedOperand<fields::OtRow.nickname, const char*>);
static_assert(RejectsOperand<fields::OtRow.name, int>, "name > 30 must not compile");
static_assert(RejectsOperand<fields::OtRow.name, double>);
static_assert(RejectsOperand<fields::OtRow.name, bool>);
static_assert(RejectsOperand<fields::OtRow.name, char>, "'A' would bind the number 65");
static_assert(RejectsOperand<fields::OtRow.name, OtColor>);
static_assert(RejectsOperand<fields::OtRow.name, storm::UUID>);
static_assert(RejectsOperand<fields::OtRow.name, std::filesystem::path>);
static_assert(RejectsOperand<fields::OtRow.name, std::chrono::year_month_day>);
static_assert(RejectsOperand<fields::OtRow.nickname, int>);

// ── Bool columns: only bool, and only ==, != and IN ────────────────────────────────────────────
static_assert(AcceptsOperand<fields::OtRow.active, bool>);
static_assert(AcceptsOperand<fields::OtRow.flag, bool>);
static_assert(RejectsOperand<fields::OtRow.active, int>);
static_assert(RejectsOperand<fields::OtRow.active, const char*>);
static_assert(!CanOrderOrBetween<fields::OtRow.active, bool>, "a bool column has no order");
static_assert(!CanOrderOrBetweenCollated<fields::OtRow.active, bool>);
static_assert(!CanOrderOrBetween<fields::OtRow.flag, bool>, "nullable bool column, same rule");

// ── Enum columns: the same enum ────────────────────────────────────────────────────────────────
static_assert(AcceptsOrderedOperand<fields::OtRow.color, OtColor>);
static_assert(AcceptsOrderedOperand<fields::OtRow.accent, OtColor>);
static_assert(RejectsOperand<fields::OtRow.color, OtShape>, "another enum with the same values");
static_assert(RejectsOperand<fields::OtRow.color, int>);
static_assert(RejectsOperand<fields::OtRow.color, const char*>);
static_assert(RejectsOperand<fields::OtRow.accent, OtShape>);

// ── FK members: the rules of the related model's key ───────────────────────────────────────────
static_assert(AcceptsOrderedOperand<fields::OtRow.owner, int>);
static_assert(AcceptsOrderedOperand<fields::OtRow.owner, std::int64_t>, "the id insert() returns");
static_assert(AcceptsOrderedOperand<fields::OtOther.maybe_owner, int>);
static_assert(RejectsOperand<fields::OtRow.owner, const char*>);
static_assert(RejectsOperand<fields::OtRow.owner, double>);
static_assert(RejectsOperand<fields::OtRow.owner, bool>);
static_assert(RejectsOperand<fields::OtOther.maybe_owner, const char*>);

// ── Unchanged column types ─────────────────────────────────────────────────────────────────────
static_assert(AcceptsOrderedOperand<fields::OtOther.huge, std::uint64_t>);
static_assert(RejectsOperand<fields::OtOther.huge, int>, "full_unsigned takes an unsigned integer only (#924)");
static_assert(AcceptsOperand<fields::OtOther.uuid, storm::UUID>);
static_assert(AcceptsOperand<fields::OtOther.uuid, std::string>);
static_assert(RejectsOperand<fields::OtOther.uuid, int>);
static_assert(AcceptsOrderedOperand<fields::OtOther.created_at, std::chrono::system_clock::time_point>);
static_assert(AcceptsOrderedOperand<fields::OtOther.on_date, std::chrono::year_month_day>);
static_assert(CanCompareEqual<fields::OtRow.score, std::nullopt_t>, "== nullopt is IS NULL, not a value");

// Date/time, duration, path and BLOB columns do not check a comparison operand: an integer, a floating
// value, a bool and text all compile, and so does between() except with bool. Pinned so that a change here is a
// decision, not a side effect. in() is stricter: the operand must convert to the column's type, and only date/time has
// an IN at all.
template <auto Column, typename V>
concept ComparesUnchecked =
        CanCompareEqual<Column, V> && CanCompareNotEqual<Column, V> && CanOrder<Column, V> && !CanIn<Column, V>;
template <auto Column>
concept UncheckedColumn =
        ComparesUnchecked<Column, int> && ComparesUnchecked<Column, double> && ComparesUnchecked<Column, bool> &&
        ComparesUnchecked<Column, const char*> && CanOrderAndBetween<Column, int> &&
        CanOrderAndBetween<Column, double> && CanOrderAndBetween<Column, const char*>;
static_assert(UncheckedColumn<fields::OtOther.created_at>);
static_assert(UncheckedColumn<fields::OtOther.on_date>);
static_assert(UncheckedColumn<fields::OtOther.maybe_date>);
static_assert(UncheckedColumn<fields::OtOther.elapsed>);
static_assert(UncheckedColumn<fields::OtOther.file>);
static_assert(UncheckedColumn<fields::OtOther.blob>);
static_assert(!CanIn<fields::OtOther.elapsed, std::chrono::seconds>);
static_assert(!CanIn<fields::OtOther.file, std::filesystem::path>);
static_assert(!CanIn<fields::OtOther.blob, std::vector<std::byte>>);

// ── The mixes that stay allowed return the right rows on both backends ─────────────────────────
template <typename ConnType> class WhereOperandTypeTest : public StormTestFixture<OtRow, ConnType, OtOwner> {
  public:
    auto on_after_setup(const std::shared_ptr<ConnType>& /*conn*/) -> void override {
        storm::QuerySet<OtOwner, ConnType> owners;
        ASSERT_TRUE(owners.insert(OtOwner{.name = "first"}).execute().has_value());
        ASSERT_TRUE(owners.insert(OtOwner{.name = "second"}).execute().has_value());

        const std::vector<OtRow> rows = {
                {.name   = "ann",
                 .age    = 20,
                 .small  = 1,
                 .big    = 10,
                 .salary = 5.0,
                 .active = true,
                 .color  = OtColor::Red,
                 .owner  = {.id = 1}},
                {.name   = "bob",
                 .age    = 30,
                 .small  = 2,
                 .big    = 5'000'000'000,
                 .salary = 7.5,
                 .active = false,
                 .color  = OtColor::Green,
                 .owner  = {.id = 2}},
                {.name   = "cid",
                 .age    = 40,
                 .small  = 3,
                 .big    = 30,
                 .salary = 9.0,
                 .active = true,
                 .color  = OtColor::Blue,
                 .owner  = {.id = 2}},
        };
        storm::QuerySet<OtRow, ConnType> qs;
        ASSERT_TRUE(qs.insert(rows).execute().has_value());
    }

    static auto names(auto expr) -> std::vector<std::string> {
        const auto result = storm::QuerySet<OtRow, ConnType>{}.where(expr).select().execute();
        EXPECT_TRUE(result.has_value()) << result.error().message();
        std::vector<std::string> found;
        if (result.has_value()) {
            for (const auto& row : result.value()) {
                found.push_back(row.name);
            }
        }
        std::ranges::sort(found);
        return found;
    }
};

TYPED_TEST_SUITE(WhereOperandTypeTest, DatabaseTypes);

using OtNames = std::vector<std::string>;

TYPED_TEST(WhereOperandTypeTest, IntegerColumnTakesOtherIntegerWidths) {
    EXPECT_EQ(this->names(fields::OtRow.age > std::int64_t{20}), (OtNames{"bob", "cid"}));
    EXPECT_EQ(this->names(fields::OtRow.age == static_cast<short>(30)), (OtNames{"bob"}));
    EXPECT_EQ(this->names(fields::OtRow.small.between(2, 3)), (OtNames{"bob", "cid"}));
    EXPECT_EQ(this->names(fields::OtRow.big.in(10, 5'000'000'000)), (OtNames{"ann", "bob"}));
}

TYPED_TEST(WhereOperandTypeTest, FloatingColumnTakesIntegers) {
    EXPECT_EQ(this->names(fields::OtRow.salary == 5), (OtNames{"ann"}));
    EXPECT_EQ(this->names(fields::OtRow.salary > 7), (OtNames{"bob", "cid"}));
    EXPECT_EQ(this->names(fields::OtRow.salary.between(6, 8)), (OtNames{"bob"}));
    EXPECT_EQ(this->names(fields::OtRow.salary.in(5, 9)), (OtNames{"ann", "cid"}));
}

TYPED_TEST(WhereOperandTypeTest, TextColumnTakesEveryStringSpelling) {
    EXPECT_EQ(this->names(fields::OtRow.name == "ann"), (OtNames{"ann"}));
    EXPECT_EQ(this->names(fields::OtRow.name > std::string{"ann"}), (OtNames{"bob", "cid"}));
    EXPECT_EQ(this->names(fields::OtRow.name.in(std::string_view{"cid"}, "bob")), (OtNames{"bob", "cid"}));
}

TYPED_TEST(WhereOperandTypeTest, BoolEnumAndForeignKeyTakeTheirOwnType) {
    EXPECT_EQ(this->names(fields::OtRow.active != false), (OtNames{"ann", "cid"}));
    EXPECT_EQ(this->names(fields::OtRow.color >= OtColor::Green), (OtNames{"bob", "cid"}));
    EXPECT_EQ(this->names(fields::OtRow.color.between(OtColor::Red, OtColor::Green)), (OtNames{"ann", "bob"}));
    EXPECT_EQ(this->names(fields::OtRow.owner == 2), (OtNames{"bob", "cid"}));
    EXPECT_EQ(this->names(fields::OtRow.owner.in(std::int64_t{1})), (OtNames{"ann"}));
}

TYPED_TEST(WhereOperandTypeTest, HavingFollowsTheSameRules) {
    storm::QuerySet<OtRow, TypeParam> qs;
    const auto groups = qs.template group_by<fields::OtRow.salary>().having(fields::OtRow.salary > 6).count().execute();
    ASSERT_TRUE(groups.has_value()) << groups.error().message();
    EXPECT_EQ(groups.value().size(), 2U);
}
