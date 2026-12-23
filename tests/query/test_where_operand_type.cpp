// #997: an operand of where() / having() must fit the type of the column it is compared with. The
// operators used to check only that the operand can be bound, so `name > 30` and `age == "old"`
// compiled. `age == "old"` then matched nothing on SQLite and failed on PostgreSQL, and
// `age > 24.5` worked on SQLite and failed on PostgreSQL.

#include <gtest/gtest.h>
#include <meta>

#include "test_db_helpers.h"

import storm;
import storm_orm_where_operand;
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
        std::vector<std::byte>                     blob;
        std::vector<std::uint8_t>                  bytes;
        std::optional<std::vector<std::byte>>      maybe_blob;
        std::optional<std::chrono::year_month_day> maybe_date;
        std::chrono::duration<double>              fractional{};
    };

    // Column types whose operand is stored as another type: a duration as its count, a path as text.
    struct OtFile {
        [[= storm::primary]] int             id{};
        std::string                          name;
        std::chrono::seconds                 elapsed{};
        std::optional<std::chrono::minutes>  pause;
        std::chrono::duration<short>         brief{};
        std::chrono::milliseconds            precise{};
        std::chrono::duration<double>        fractional{};
        std::filesystem::path                file;
        std::optional<std::filesystem::path> backup;
    };

    // Compile-time only: no statement accepts a model with such a key (PrimaryKeyType), but the selector of an FK
    // to it can be named, and it follows the key's rule.
    struct OtDateKey {
        [[= storm::primary]] std::chrono::year_month_day id;
    };
    struct OtSpanKey {
        [[= storm::primary]] std::chrono::seconds id{};
    };
    struct OtPathKey {
        [[= storm::primary]] std::filesystem::path id;
    };
    struct OtKeyRefs {
        [[= storm::primary]] int                   id{};
        [[= storm::fk<>]] OtDateKey                date;
        [[= storm::fk<>]] std::optional<OtSpanKey> span;
        [[= storm::fk<>]] OtPathKey                path;
    };

} // namespace

namespace fields {

    inline constexpr auto OtRow     = storm::fields_of<::OtRow>;
    inline constexpr auto OtOther   = storm::fields_of<::OtOther>;
    inline constexpr auto OtFile    = storm::fields_of<::OtFile>;
    inline constexpr auto OtKeyRefs = storm::fields_of<::OtKeyRefs>;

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

// uuid_column.in(nullptr) would build a std::string from a null pointer (#1049).
static_assert(RejectsOperand<fields::OtOther.uuid, std::nullptr_t>);
static_assert(AcceptsOperand<fields::OtOther.uuid, const char*>);
static_assert(AcceptsOperand<fields::OtOther.uuid, std::string_view>);

// ── Date/time, duration, path and BLOB columns (#1049) ─────────────────────────────────────────
using OtTimePoint = std::chrono::system_clock::time_point;
using OtDate      = std::chrono::year_month_day;
using OtPath      = std::filesystem::path;

// None of the operands these columns used to take without a check.
template <auto Column>
concept RejectsPlainValues =
        RejectsOperand<Column, int> && RejectsOperand<Column, std::int64_t> && RejectsOperand<Column, double> &&
        RejectsOperand<Column, bool> && RejectsOperand<Column, OtColor> && RejectsOperand<Column, storm::UUID> &&
        RejectsOperand<Column, std::nullptr_t>;
template <auto Column>
concept RejectsText = RejectsOperand<Column, const char*> && RejectsOperand<Column, const char (&)[4]> &&
                      RejectsOperand<Column, std::string> && RejectsOperand<Column, std::string_view>;
// duration and path columns have no in().
template <auto Column, typename V>
concept ComparesWithoutIn =
        CanCompareEqual<Column, V> && CanCompareNotEqual<Column, V> && CanOrderAndBetween<Column, V> &&
        CanCompareCollated<Column, V> && !CanIn<Column, V> && !CanInCollated<Column, V>;

static_assert(RejectsPlainValues<fields::OtOther.created_at> && RejectsText<fields::OtOther.created_at>);
static_assert(RejectsOperand<fields::OtOther.created_at, OtDate>);
static_assert(RejectsOperand<fields::OtOther.created_at, std::chrono::seconds>);

static_assert(RejectsPlainValues<fields::OtOther.on_date> && RejectsText<fields::OtOther.on_date>);
static_assert(RejectsOperand<fields::OtOther.on_date, OtTimePoint>);
static_assert(AcceptsOrderedOperand<fields::OtOther.maybe_date, OtDate>);
static_assert(RejectsPlainValues<fields::OtOther.maybe_date> && RejectsText<fields::OtOther.maybe_date>);
static_assert(CanCompareEqual<fields::OtOther.maybe_date, std::nullopt_t>);

static_assert(ComparesWithoutIn<fields::OtFile.elapsed, std::chrono::seconds>);
static_assert(ComparesWithoutIn<fields::OtFile.elapsed, std::chrono::minutes>, "2min is exactly 120s");
static_assert(ComparesWithoutIn<fields::OtFile.elapsed, std::chrono::duration<int>>);
static_assert(ComparesWithoutIn<fields::OtFile.pause, std::chrono::hours>);
static_assert(RejectsOperand<fields::OtFile.elapsed, std::chrono::milliseconds>, "500ms is not a whole second");
static_assert(RejectsOperand<fields::OtFile.elapsed, std::chrono::duration<double>>, "1.5s is not a whole second");
static_assert(RejectsOperand<fields::OtFile.pause, std::chrono::seconds>);
static_assert(RejectsPlainValues<fields::OtFile.elapsed> && RejectsText<fields::OtFile.elapsed>);
static_assert(RejectsPlainValues<fields::OtFile.pause> && RejectsText<fields::OtFile.pause>);
static_assert(RejectsOperand<fields::OtFile.elapsed, OtTimePoint>);
static_assert(ComparesWithoutIn<fields::OtOther.fractional, std::chrono::milliseconds>);

// The bound count, evaluated at compile time: undefined behaviour in the conversion would not compile.
using storm::orm::where::stored_duration_count;
using OtMillis    = std::chrono::milliseconds;
using OtFloatSecs = std::chrono::duration<double>;
using OtLimits    = std::numeric_limits<std::int64_t>;
using OtFloats    = std::numeric_limits<double>;
static_assert(stored_duration_count<std::chrono::seconds>(std::chrono::minutes{-2}) == -120);
static_assert(stored_duration_count<std::chrono::seconds>(std::chrono::seconds::max()) == OtLimits::max());
static_assert(stored_duration_count<std::chrono::seconds>(std::chrono::seconds::min()) == OtLimits::min());
static_assert(stored_duration_count<OtMillis>(std::chrono::seconds::max()) == OtLimits::max());
static_assert(stored_duration_count<OtMillis>(std::chrono::seconds::min()) == OtLimits::min());
static_assert(
        stored_duration_count<OtMillis>(std::chrono::seconds{9'223'372'036'854'775}) == 9'223'372'036'854'775'000
);
static_assert(stored_duration_count<OtMillis>(std::chrono::seconds{9'223'372'036'854'776}) == OtLimits::max());
static_assert(
        stored_duration_count<OtMillis>(std::chrono::seconds{-9'223'372'036'854'775}) == -9'223'372'036'854'775'000
);
static_assert(stored_duration_count<OtMillis>(std::chrono::seconds{-9'223'372'036'854'776}) == OtLimits::min());
static_assert(
        stored_duration_count<std::chrono::seconds>(std::chrono::duration<std::uint64_t>{
                std::numeric_limits<std::uint64_t>::max()
        }) == OtLimits::max()
);
static_assert(stored_duration_count<std::chrono::seconds>(std::chrono::duration<char>{'a'}) == 97);
static_assert(stored_duration_count<OtFloatSecs>(OtFloatSecs{1.5}) == 1);
static_assert(stored_duration_count<OtFloatSecs>(OtFloatSecs{-1.5}) == -1);
static_assert(stored_duration_count<OtFloatSecs>(OtMillis{2500}) == 2);
static_assert(stored_duration_count<OtFloatSecs>(OtFloatSecs{1e300}) == OtLimits::max());
static_assert(stored_duration_count<OtFloatSecs>(OtFloatSecs{0x1p63}) == OtLimits::max());
static_assert(stored_duration_count<OtFloatSecs>(OtFloatSecs{-0x1p63}) == OtLimits::min());
static_assert(stored_duration_count<OtFloatSecs>(OtFloatSecs{-OtFloats::infinity()}) == OtLimits::min());
static_assert(stored_duration_count<OtFloatSecs>(OtFloatSecs{OtFloats::quiet_NaN()}) == 0);
static_assert(stored_duration_count<std::chrono::duration<float>>(OtFloatSecs{1e300}) == OtLimits::max());

static_assert(ComparesWithoutIn<fields::OtFile.file, OtPath>);
static_assert(ComparesWithoutIn<fields::OtFile.file, const char*>);
static_assert(ComparesWithoutIn<fields::OtFile.file, const char (&)[4]>);
static_assert(ComparesWithoutIn<fields::OtFile.file, std::string>);
static_assert(ComparesWithoutIn<fields::OtFile.file, std::string_view>);
static_assert(ComparesWithoutIn<fields::OtFile.backup, OtPath>);
static_assert(ComparesWithoutIn<fields::OtFile.backup, const char*>);
static_assert(RejectsPlainValues<fields::OtFile.file>);
static_assert(RejectsPlainValues<fields::OtFile.backup>);

template <auto Column>
concept RejectsEveryOperand =
        RejectsPlainValues<Column> && RejectsText<Column> && RejectsOperand<Column, std::vector<std::byte>> &&
        RejectsOperand<Column, std::vector<std::uint8_t>> && RejectsOperand<Column, OtPath>;
static_assert(RejectsEveryOperand<fields::OtOther.blob>);
static_assert(RejectsEveryOperand<fields::OtOther.bytes>);
static_assert(RejectsEveryOperand<fields::OtOther.maybe_blob>);
static_assert(CanCompareEqual<fields::OtOther.maybe_blob, std::nullopt_t>, "IS NULL stays");
static_assert(requires { fields::OtOther.maybe_blob.is_not_null(); });

static_assert(AcceptsOrderedOperand<fields::OtKeyRefs.date, OtDate>);
static_assert(RejectsPlainValues<fields::OtKeyRefs.date> && RejectsText<fields::OtKeyRefs.date>);
static_assert(ComparesWithoutIn<fields::OtKeyRefs.span, std::chrono::minutes>);
static_assert(RejectsPlainValues<fields::OtKeyRefs.span>);
static_assert(RejectsOperand<fields::OtKeyRefs.span, std::chrono::milliseconds>);
static_assert(ComparesWithoutIn<fields::OtKeyRefs.path, OtPath>);
static_assert(RejectsPlainValues<fields::OtKeyRefs.path>);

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

// ── Duration and path columns: right rows on both backends (#1049) ─────────────────────────────
template <typename ConnType> class WhereDurationPathTest : public StormTestFixture<OtFile, ConnType> {
  public:
    auto on_after_setup(const std::shared_ptr<ConnType>& /*conn*/) -> void override {
        using namespace std::chrono_literals;
        const std::vector<OtFile> rows = {
                {.name       = "ann",
                 .elapsed    = 60s,
                 .pause      = 5min,
                 .brief      = std::chrono::duration<short>{1},
                 .precise    = -1500ms,
                 .fractional = 1.5s,
                 .file       = "/a/one",
                 .backup     = "/z/one"},
                {.name       = "bob",
                 .elapsed    = 120s,
                 .pause      = 120min,
                 .brief      = std::chrono::duration<short>{2},
                 .precise    = 0ms,
                 .fractional = 2.0s,
                 .file       = "/b/two",
                 .backup     = "/z/two"},
                {.name       = "cid",
                 .elapsed    = 5'000'000'000s,
                 .pause      = std::nullopt,
                 .brief      = std::chrono::duration<short>{3},
                 .precise    = 2500ms,
                 .fractional = 2.5s,
                 .file       = "/c/three",
                 .backup     = std::nullopt},
        };
        storm::QuerySet<OtFile, ConnType> qs;
        ASSERT_TRUE(qs.insert(rows).execute().has_value());
    }

    static auto names(auto expr) -> std::vector<std::string> {
        const auto result = storm::QuerySet<OtFile, ConnType>{}.where(expr).select().execute();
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

TYPED_TEST_SUITE(WhereDurationPathTest, DatabaseTypes);

TYPED_TEST(WhereDurationPathTest, DurationComparesInTheUnitOfTheColumn) {
    using namespace std::chrono_literals;
    EXPECT_EQ(this->names(fields::OtFile.elapsed == 120s), (OtNames{"bob"}));
    EXPECT_EQ(this->names(fields::OtFile.elapsed == 2min), (OtNames{"bob"}));
    EXPECT_EQ(this->names(fields::OtFile.elapsed != 2min), (OtNames{"ann", "cid"}));
    EXPECT_EQ(this->names(fields::OtFile.elapsed > 1min), (OtNames{"bob", "cid"}));
    EXPECT_EQ(this->names(fields::OtFile.elapsed >= 1min), (OtNames{"ann", "bob", "cid"}));
    EXPECT_EQ(this->names(fields::OtFile.elapsed < 2min), (OtNames{"ann"}));
    EXPECT_EQ(this->names(fields::OtFile.elapsed <= 2min), (OtNames{"ann", "bob"}));
    EXPECT_EQ(this->names(fields::OtFile.elapsed == 5'000'000'000s), (OtNames{"cid"}));
}

TYPED_TEST(WhereDurationPathTest, DurationBetween) {
    using namespace std::chrono_literals;
    EXPECT_EQ(this->names(fields::OtFile.elapsed.between(1min, 2min)), (OtNames{"ann", "bob"}));
    EXPECT_EQ(this->names(fields::OtFile.elapsed.between(61s, 120s)), (OtNames{"bob"}));
}

TYPED_TEST(WhereDurationPathTest, OptionalDurationSkipsNullRow) {
    using namespace std::chrono_literals;
    EXPECT_EQ(this->names(fields::OtFile.pause == 2h), (OtNames{"bob"}));
    EXPECT_EQ(this->names(fields::OtFile.pause != 2h), (OtNames{"ann"}));
    EXPECT_EQ(this->names(fields::OtFile.pause.between(0min, 10min)), (OtNames{"ann"}));
    EXPECT_EQ(this->names(fields::OtFile.pause == std::nullopt), (OtNames{"cid"}));
}

// 65537 cut to the column's 16 bits would be 1, ann's value. SQLite compares the numbers, PostgreSQL
// reports the value as out of range; neither returns the row.
TYPED_TEST(WhereDurationPathTest, DurationCountIsNotCutToTheRepOfTheColumn) {
    const auto result = storm::QuerySet<OtFile, TypeParam>{}
                                .where(fields::OtFile.brief == std::chrono::duration<int>{65'537})
                                .select()
                                .execute();
    EXPECT_TRUE(!result.has_value() || result.value().empty());
}

// seconds::max() has no int64_t count of milliseconds. It used to wrap to -1000 and drop rows from `<=`.
TYPED_TEST(WhereDurationPathTest, CoarseLimitsKeepEveryRowOfAFinerColumn) {
    using std::chrono::seconds;
    const OtNames all{"ann", "bob", "cid"};
    EXPECT_EQ(this->names(fields::OtFile.precise <= seconds::max()), all);
    EXPECT_EQ(this->names(fields::OtFile.precise >= seconds::min()), all);
    EXPECT_EQ(this->names(fields::OtFile.precise.between(seconds::min(), seconds::max())), all);
    EXPECT_EQ(this->names(fields::OtFile.precise > seconds::max()), OtNames{});
    EXPECT_EQ(this->names(fields::OtFile.precise < seconds::min()), OtNames{});
}

// A floating rep is stored as a whole count, so 1.5 and 2.5 are stored, and compared, as 1 and 2.
TYPED_TEST(WhereDurationPathTest, FractionalDurationComparesAsTheStoredWholeCount) {
    using namespace std::chrono_literals;
    EXPECT_EQ(this->names(fields::OtFile.fractional == 1.5s), (OtNames{"ann"}));
    EXPECT_EQ(this->names(fields::OtFile.fractional == 1s), (OtNames{"ann"}));
    EXPECT_EQ(this->names(fields::OtFile.fractional == 2.5s), (OtNames{"bob", "cid"}));
    EXPECT_EQ(this->names(fields::OtFile.fractional > 2.25s), OtNames{}) << "2.5s is stored as 2";
    EXPECT_EQ(this->names(fields::OtFile.fractional > 1500ms), (OtNames{"bob", "cid"}));
}

// A floating count outside int64_t binds the nearest limit, and NaN binds 0, which no row here holds.
TYPED_TEST(WhereDurationPathTest, FractionalDurationOutsideInt64BindsTheNearestLimit) {
    const OtNames     all{"ann", "bob", "cid"};
    const OtFloatSecs huge{1e300};
    const OtFloatSecs not_a_number{OtFloats::quiet_NaN()};
    EXPECT_EQ(this->names(fields::OtFile.fractional <= huge), all);
    EXPECT_EQ(this->names(fields::OtFile.fractional > huge), OtNames{});
    EXPECT_EQ(this->names(fields::OtFile.fractional >= -huge), all);
    EXPECT_EQ(this->names(fields::OtFile.fractional < -huge), OtNames{});
    EXPECT_EQ(this->names(fields::OtFile.fractional == not_a_number), OtNames{});
    EXPECT_EQ(this->names(fields::OtFile.fractional != not_a_number), all);
}

TYPED_TEST(WhereDurationPathTest, HavingTakesADuration) {
    using namespace std::chrono_literals;
    storm::QuerySet<OtFile, TypeParam> qs;
    const auto                         groups =
            qs.template group_by<fields::OtFile.elapsed>().having(fields::OtFile.elapsed >= 2min).count().execute();
    ASSERT_TRUE(groups.has_value()) << groups.error().message();
    EXPECT_EQ(groups.value().size(), 2U);
}

TYPED_TEST(WhereDurationPathTest, PathTakesAPathOrText) {
    EXPECT_EQ(this->names(fields::OtFile.file == OtPath{"/b/two"}), (OtNames{"bob"}));
    EXPECT_EQ(this->names(fields::OtFile.file == "/b/two"), (OtNames{"bob"}));
    EXPECT_EQ(this->names(fields::OtFile.file == std::string{"/b/two"}), (OtNames{"bob"}));
    EXPECT_EQ(this->names(fields::OtFile.file == std::string_view{"/b/two"}), (OtNames{"bob"}));
    EXPECT_EQ(this->names(fields::OtFile.file != OtPath{"/b/two"}), (OtNames{"ann", "cid"}));
}

TYPED_TEST(WhereDurationPathTest, PathOrderingAndBetween) {
    EXPECT_EQ(this->names(fields::OtFile.file > OtPath{"/a/one"}), (OtNames{"bob", "cid"}));
    EXPECT_EQ(this->names(fields::OtFile.file >= "/b/two"), (OtNames{"bob", "cid"}));
    EXPECT_EQ(this->names(fields::OtFile.file < "/b/two"), (OtNames{"ann"}));
    EXPECT_EQ(this->names(fields::OtFile.file <= OtPath{"/b/two"}), (OtNames{"ann", "bob"}));
    EXPECT_EQ(this->names(fields::OtFile.file.between(OtPath{"/a/one"}, OtPath{"/b/two"})), (OtNames{"ann", "bob"}));
}

TYPED_TEST(WhereDurationPathTest, OptionalPathSkipsNullRow) {
    EXPECT_EQ(this->names(fields::OtFile.backup == OtPath{"/z/two"}), (OtNames{"bob"}));
    EXPECT_EQ(this->names(fields::OtFile.backup != "/z/two"), (OtNames{"ann"}));
    EXPECT_EQ(this->names(fields::OtFile.backup.is_null()), (OtNames{"cid"}));
}

// The expression owns the text: the path it was built from is gone when the query runs.
TYPED_TEST(WhereDurationPathTest, PathOperandIsCopied) {
    const auto by_file = [] {
        const OtPath local{"/b/two"};
        return fields::OtFile.file == local;
    };
    EXPECT_EQ(this->names(by_file()), (OtNames{"bob"}));
}
