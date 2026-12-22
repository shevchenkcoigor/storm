#include <gtest/gtest.h>
#include <meta>

#include "test_db_helpers.h"

import storm;
import std;

#include "../../shared/models/extended_types.h" // NOSONAR cpp:S954 — BLOB/path rejection probes
#include "test_fixture.h"

// ── #625: .in() on a nullable NON-FK column ────────────────────────────────────────────────────
//
// in_target_pk_info<MemberInfo>() (where_operand.cppm) unwrapped std::optional for the FK branch
// but returned std::meta::type_of(MemberInfo) verbatim in the non-FK else branch. So for
// `std::optional<std::string> nickname`, InTargetType was std::optional<std::string>,
// `constructible_from<optional<string>, const char*>` passed, normalize_operand had no matching
// fold, and InExpression<std::optional<std::string>> named a variant arm that does not exist —
// a hard error inside std::make_shared<ExpressionVariant>(...) instead of a clean rejection.
//
// Never hit in-tree before: the only nullable members tested with .in() were FK members, which
// unwrap correctly via the FK branch (test_fk_column_name_orderby_aggregate_body.h).
//
// This is the third instance of ONE invariant being violated (#578, #610, #625): the normalized
// target type must name an InExpression arm that exists. InStorableTarget now states it, so the
// failure mode is impossible for in() rather than patched a third time.
//
// WHERE_CLAUSES.md already promised this worked — its std::optional<T> row reads "Plus any
// operator T itself supports". The fix makes the code match its own documented contract.

// NOLINTBEGIN(readability-implicit-bool-conversion)

namespace {

    // Every nullable shape that resolves to a DIFFERENT InExpression arm, plus a bool column
    // (whose arm this change adds — see the variant note below).
    struct InNullableRow {
        [[= storm::primary]] int   id{};
        std::optional<std::string> nickname;
        std::optional<int>         score;
        std::optional<storm::UUID> opt_uuid;
        bool                       is_active{};
        std::optional<bool>        opt_flag;
    };

    // An FK to a model keyed by bool (#658). PrimaryKeyType rejects a bool key in any statement, so this
    // pair has no runtime test: it only pins that the operand gate looks through an FK to the target's key.
    struct BoolKeyed {
        [[= storm::primary_assigned]] bool id{};
        std::string                        label;
    };

    struct BoolKeyRef {
        [[= storm::primary]] int    id{};
        [[= storm::fk<>]] BoolKeyed keyed;
    };

    constexpr std::string_view kUuidA = "11111111-1111-4111-8111-111111111111";
    constexpr std::string_view kUuidB = "22222222-2222-4222-8222-222222222222";

    constexpr std::string_view kExpectedFilterError =
            "UUID comparison value must be explicitly set; auto-generation not allowed in a WHERE/HAVING clause";

} // namespace

namespace fields {

    inline constexpr auto InNullableRow = storm::fields_of<::InNullableRow>;
    inline constexpr auto BoolKeyRef    = storm::fields_of<::BoolKeyRef>;

} // namespace fields

// ── Compile-time surface ───────────────────────────────────────────────────────────────────────
// The reason #625 wants a `requires` constraint rather than a body static_assert: a constraint
// can be TESTED. A static_assert inside in() would only break the build, so none of the
// rejections below could be asserted.

template <typename V>
concept CanInNickname = requires(V v) { fields::InNullableRow.nickname.in(v); };
static_assert(CanInNickname<const char*>, ".in() on a nullable string column must compile (#625)");
static_assert(CanInNickname<std::string>, ".in() on a nullable string column must accept std::string");

template <typename V>
concept CanInScore = requires(V v) { fields::InNullableRow.score.in(v); };
static_assert(CanInScore<int>, ".in() on a nullable int column must compile (#625)");

template <typename V>
concept CanInOptUuid = requires(V v) { fields::InNullableRow.opt_uuid.in(v); };
static_assert(CanInOptUuid<storm::UUID>, ".in() on a nullable UUID column must compile (#625)");
static_assert(CanInOptUuid<std::string_view>, "a string operand converts to UUID via make_in_expr's static_cast");
static_assert(!CanInOptUuid<int>, ".in(5) on a UUID column must be rejected — UUID is not int-constructible");

// std::nullopt as an IN operand: SQL's `x IN (1, NULL)` never matches NULL rows (it is
// `x = 1 OR x = NULL` -> NULL), so this can only ever be a query that silently matches nothing.
// Before #625 it was worse than useless — constructible_from<optional<string>, nullopt_t> is
// TRUE, so it passed the constraint and then hard-errored in the variant. Unwrapping the target
// makes it a clean rejection. To match NULL rows, compose is_null() || in(...) — tested below.
static_assert(!CanInNickname<std::nullopt_t>, ".in(std::nullopt) must be rejected, not hard-error (#625)");
static_assert(!CanInScore<std::nullopt_t>, ".in(std::nullopt) must be rejected on a nullable int column too");

// bool gained an InExpression arm in this change. Investigation found NO recorded rationale
// anywhere in src/ or docs/ for its absence — ComparisonExpr<bool> was an arm and
// InExpression<bool> simply was not, so `.in()` on a bool column hard-errored in the same place
// as #625's nullable columns. (Contrast UUID, whose ordering exclusion IS deliberate and
// documented — #609/#407.)
template <typename V>
concept CanInIsActive = requires(V v) { fields::InNullableRow.is_active.in(v); };
static_assert(CanInIsActive<bool>, ".in() on a bool column must compile");
// bool is constructible from every scalar and pointer, unlike every other target type
// (constructible_from<int, const char*> is false), so constructible_from alone would let
// `.in("yes", nullptr, 3.7)` compile and bind 1, 0, 1 — the string's contents silently dropped.
// BoolOperandFor requires a bool operand to be spelled bool.
static_assert(!CanInIsActive<const char*>, ".in(\"yes\") on a bool column must not coerce to true");
static_assert(!CanInIsActive<std::nullptr_t>, ".in(nullptr) on a bool column must be rejected");
static_assert(!CanInIsActive<double>, ".in(3.7) on a bool column must be rejected");
// ...and the carve-out must not leak to other targets: numeric narrowing stays allowed, matching
// make_in_expr's documented truncate-on-overflow tradeoff (#610).
static_assert(CanInScore<bool>, "an int column still accepts a bool operand — BoolOperandFor gates bool TARGETS only");

// The optional unwrap (#625) meets the new bool arm: a nullable bool column takes plain bool
// operands, and std::optional<bool> stays rejected — constructible_from<bool, optional<bool>> is
// TRUE via optional's explicit operator bool, which would bind has_value() instead of the value.
template <typename V>
concept CanInOptFlag = requires(V v) { fields::InNullableRow.opt_flag.in(v); };
static_assert(CanInOptFlag<bool>, ".in() on a nullable bool column must compile (#625)");
static_assert(!CanInOptFlag<std::optional<bool>>, ".in(optional<bool>) must be rejected, not bind has_value()");
static_assert(!CanInOptFlag<std::nullopt_t>, ".in(std::nullopt) on a nullable bool column must be rejected");

// ── #658: comparisons on a bool column require a bool operand, as .in() does ───────────────────
template <auto Column, typename V>
concept CanCompareEqual = requires(V v) { Column == v; };
template <auto Column, typename V>
concept CanCompareNotEqual = requires(V v) { Column != v; };
template <auto Column, typename V>
concept CanOrderOrBetween = requires(V v) { Column > v; } || requires(V v) { Column >= v; } || requires(V v) {
    Column < v;
} || requires(V v) { Column <= v; } || requires(V v) { Column.between(v, v); };
template <auto Column, typename V>
concept CanCompareCollated = requires(V v) { Column.collate(storm::orm::utilities::Collate::Binary) == v; };

template <auto Column, typename V>
concept RejectsOperand = !CanCompareEqual<Column, V> && !CanCompareNotEqual<Column, V> &&
                         !CanOrderOrBetween<Column, V> && !CanCompareCollated<Column, V>;
template <auto Column, typename V>
concept AcceptsOperand = CanCompareEqual<Column, V> && CanCompareNotEqual<Column, V> && CanCompareCollated<Column, V>;

static_assert(RejectsOperand<fields::InNullableRow.is_active, const char*>, "bool == \"yes\" must be rejected (#658)");
static_assert(RejectsOperand<fields::InNullableRow.is_active, std::string>);
static_assert(RejectsOperand<fields::InNullableRow.is_active, std::string_view>);
static_assert(RejectsOperand<fields::InNullableRow.is_active, std::nullptr_t>);
static_assert(RejectsOperand<fields::InNullableRow.is_active, double>);
static_assert(RejectsOperand<fields::InNullableRow.is_active, int>, "== 1 must be spelled == true (#658)");
static_assert(RejectsOperand<fields::InNullableRow.is_active, std::optional<bool>>);
static_assert(AcceptsOperand<fields::InNullableRow.is_active, bool>);
static_assert(AcceptsOperand<fields::InNullableRow.is_active, const bool&>, "cv-ref must not hide a bool operand");

static_assert(RejectsOperand<fields::InNullableRow.opt_flag, const char*>, "nullable bool column (#658)");
static_assert(RejectsOperand<fields::InNullableRow.opt_flag, std::nullptr_t>);
static_assert(RejectsOperand<fields::InNullableRow.opt_flag, double>);
static_assert(RejectsOperand<fields::InNullableRow.opt_flag, int>);
static_assert(RejectsOperand<fields::InNullableRow.opt_flag, std::optional<bool>>);
static_assert(AcceptsOperand<fields::InNullableRow.opt_flag, bool>);
static_assert(CanCompareEqual<fields::InNullableRow.opt_flag, std::nullopt_t>, "== nullopt is IS NULL, not a value");

static_assert(RejectsOperand<fields::BoolKeyRef.keyed, const char*>, "FK to a bool-PK model (#658)");
static_assert(RejectsOperand<fields::BoolKeyRef.keyed, int>);
static_assert(AcceptsOperand<fields::BoolKeyRef.keyed, bool>);

// Only bool COLUMNS are gated: a bool operand on an int column is #997's question, unchanged here.
static_assert(CanCompareEqual<fields::InNullableRow.score, bool>);
static_assert(CanCompareEqual<fields::InNullableRow.score, int>);
static_assert(CanCompareEqual<fields::InNullableRow.nickname, const char*>);

// Both in() requires-clauses changed, and #578 was exactly a Field/CollatedField body drift, so
// pin the collated twin on a nullable column rather than trusting the two to stay in step.
template <typename V>
concept CanCollateInNickname =
        requires(V v) { fields::InNullableRow.nickname.collate(storm::orm::utilities::Collate::NoCase).in(v); };
static_assert(CanCollateInNickname<const char*>, "CollatedField::in must accept a nullable string column too (#625)");
static_assert(
        !CanCollateInNickname<std::nullopt_t>, "CollatedField::in must reject std::nullopt the same as Field::in"
);

// Still rejected, but now AT THE CONSTRAINT rather than inside the variant construction.
// ExpressionVariant has no InExpression arm for either, and normalize_operand folds neither to
// a type that does. Both are documented non-filterable in WHERE_CLAUSES.md; path is an
// accidental gap tracked separately, BLOB needs cross-backend comparison semantics first.
template <typename V>
concept CanInRawData = requires(V v) { fields::ExtendedTypes.raw_data.in(v); };
static_assert(!CanInRawData<std::vector<std::byte>>, ".in() on a BLOB column must be rejected cleanly");

template <typename V>
concept CanInFilePath = requires(V v) { fields::ExtendedTypes.file_path.in(v); };
static_assert(!CanInFilePath<std::filesystem::path>, ".in() on a path column must be rejected cleanly");

// ── Runtime behaviour, both backends ───────────────────────────────────────────────────────────

namespace {

    template <typename ConnType> class InNullableTest : public StormTestFixture<InNullableRow, ConnType> {
      public:
        // Row 3 has every nullable member NULL. Its absence from the .in() results below is the
        // point: SQL three-valued logic, asserted rather than reasoned about. `NULL IN (...)`
        // evaluates to NULL, which is not TRUE, so WHERE excludes the row — on SQLite and PG
        // alike. Nothing in Storm guards this and nothing needs to: the emitted text is
        // `col IN (?, ?)` (nullability leaves no trace) and the bound params are the OPERANDS,
        // never the column.
        auto on_after_setup(const std::shared_ptr<ConnType>& /*conn*/) -> void override {
            storm::QuerySet<InNullableRow, ConnType> qs;
            ASSERT_TRUE(qs.insert(InNullableRow{
                                          .id        = 1,
                                          .nickname  = "alice",
                                          .score     = 10,
                                          .opt_uuid  = storm::UUID{kUuidA},
                                          .is_active = true,
                                          .opt_flag  = true
                                  })
                                .execute()
                                .has_value());
            ASSERT_TRUE(qs.insert(InNullableRow{
                                          .id        = 2,
                                          .nickname  = "bob",
                                          .score     = 20,
                                          .opt_uuid  = storm::UUID{kUuidB},
                                          .is_active = false,
                                          .opt_flag  = false
                                  })
                                .execute()
                                .has_value());
            ASSERT_TRUE(qs.insert(InNullableRow{.id = 3, .is_active = true}).execute().has_value());
        }
    };

} // namespace
TYPED_TEST_SUITE(InNullableTest, DatabaseTypes);

TYPED_TEST(InNullableTest, InOnNullableStringMatchesAndOmitsNullRow) {
    storm::QuerySet<InNullableRow, TypeParam> qs;
    auto result = qs.where(fields::InNullableRow.nickname.in("alice", "carol")).select().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    ASSERT_EQ(result.value().size(), 1U);
    EXPECT_EQ(result.value().begin()->id, 1);
}

TYPED_TEST(InNullableTest, InOnNullableIntMatchesBothAndOmitsNullRow) {
    storm::QuerySet<InNullableRow, TypeParam> qs;
    auto result = qs.where(fields::InNullableRow.score.in(10, 20)).select().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    EXPECT_EQ(result.value().size(), 2U);
    for (const auto& row : result.value()) {
        EXPECT_NE(row.id, 3) << "the NULL-score row must not match IN";
    }
}

TYPED_TEST(InNullableTest, InOnNullableUuidWithUuidOperand) {
    storm::QuerySet<InNullableRow, TypeParam> qs;
    auto result = qs.where(fields::InNullableRow.opt_uuid.in(storm::UUID{kUuidA})).select().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    ASSERT_EQ(result.value().size(), 1U);
    EXPECT_EQ(result.value().begin()->id, 1);
}

// make_in_expr static_casts each operand to TargetType before normalizing, so a string operand
// becomes UUID(str) by construction — which is why .in() never needed #622's comparison-side fix.
TYPED_TEST(InNullableTest, InOnNullableUuidWithStringOperand) {
    storm::QuerySet<InNullableRow, TypeParam> qs;
    auto result = qs.where(fields::InNullableRow.opt_uuid.in(kUuidA, kUuidB)).select().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    EXPECT_EQ(result.value().size(), 2U);
}

// ── #609/#622's UUID guard on a NULLABLE UUID column ──────────────────────────────────────────
// std::optional<storm::UUID> is a shape no in-tree model had before: UuidFilterDoc's columns are
// non-nullable, so the existing rejection tests (test_where_uuid_filter.cpp) cannot cover it. The
// unwrap is what makes the guard REACHABLE here — before #625 this shape hard-errored — so the
// three tests below assert that rather than argue it. #609's whole point was that a silently
// auto-generated UUID matches zero rows and reports success.

TYPED_TEST(InNullableTest, InOnNullableUuidWithEmptyUuidIsRejected) {
    storm::QuerySet<InNullableRow, TypeParam> qs;
    auto result = qs.where(fields::InNullableRow.opt_uuid.in(storm::UUID{kUuidA}, storm::UUID{})).select().execute();
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error().message(), kExpectedFilterError);
}

TYPED_TEST(InNullableTest, InOnNullableUuidWithMalformedTextIsRejected) {
    storm::QuerySet<InNullableRow, TypeParam> qs;
    auto result = qs.where(fields::InNullableRow.opt_uuid.in(storm::UUID{"not-a-uuid"})).select().execute();
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error().message(), "Invalid UUID format: 'not-a-uuid'");
}

// Pins the comparison side too: comparison_column_info now returns an UNWRAPPED type for this
// member, so ColumnIsUuid must still resolve it as a UUID column.
TYPED_TEST(InNullableTest, EqualsOnNullableUuidWithEmptyUuidIsRejected) {
    storm::QuerySet<InNullableRow, TypeParam> qs;
    auto result = qs.where(fields::InNullableRow.opt_uuid == storm::UUID{}).select().execute();
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error().message(), kExpectedFilterError);
}

TYPED_TEST(InNullableTest, InOnBoolColumn) {
    storm::QuerySet<InNullableRow, TypeParam> qs;
    auto result = qs.where(fields::InNullableRow.is_active.in(true)).select().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    EXPECT_EQ(result.value().size(), 2U);
}

// A bound FALSE must really be 0 — on PG the untyped text parameter '0' is parsed as boolean.
TYPED_TEST(InNullableTest, InOnBoolColumnWithFalse) {
    storm::QuerySet<InNullableRow, TypeParam> qs;
    auto result = qs.where(fields::InNullableRow.is_active.in(false)).select().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    ASSERT_EQ(result.value().size(), 1U);
    EXPECT_EQ(result.value().begin()->id, 2);
}

// Several bool operands: values_ is the std::vector<bool> bitset, so this exercises the proxy
// conversion in InExpression::bind_impl and param_index advancing once per element.
TYPED_TEST(InNullableTest, InOnBoolColumnWithBothValues) {
    storm::QuerySet<InNullableRow, TypeParam> qs;
    const auto                                where_expr = fields::InNullableRow.is_active.in(true, false);
    const auto                                sql        = qs.where(where_expr).select().sql();
    EXPECT_TRUE(sql.contains(R"("is_active" IN (?, ?))")) << sql;
    auto result = qs.where(where_expr).select().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    EXPECT_EQ(result.value().size(), 3U);
}

TYPED_TEST(InNullableTest, InOnNullableBoolOmitsNullRow) {
    storm::QuerySet<InNullableRow, TypeParam> qs;
    auto result = qs.where(fields::InNullableRow.opt_flag.in(true, false)).select().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    EXPECT_EQ(result.value().size(), 2U);
    for (const auto& row : result.value()) {
        EXPECT_NE(row.id, 3) << "the NULL opt_flag row must not match IN";
    }
}

// #658: the comparisons that stay legal must still bind a real bool on both backends.
namespace {

    template <typename ConnType> auto matching_ids(const storm::orm::where::Expr& expr) -> std::vector<int> {
        storm::QuerySet<InNullableRow, ConnType> qs;
        auto result = qs.where(expr).template order_by<fields::InNullableRow.id>().select().execute();
        EXPECT_TRUE(result.has_value()) << result.error().message();
        std::vector<int> ids;
        if (result.has_value()) {
            for (const auto& row : result.value()) {
                ids.push_back(row.id);
            }
        }
        return ids;
    }

} // namespace

TYPED_TEST(InNullableTest, CompareBoolColumnWithBool) {
    EXPECT_EQ(matching_ids<TypeParam>(fields::InNullableRow.is_active == true), (std::vector{1, 3}));
    EXPECT_EQ(matching_ids<TypeParam>(fields::InNullableRow.is_active == false), (std::vector{2}));
    EXPECT_EQ(matching_ids<TypeParam>(fields::InNullableRow.is_active != true), (std::vector{2}));
    EXPECT_EQ(matching_ids<TypeParam>(fields::InNullableRow.is_active != false), (std::vector{1, 3}));
}

// Row 3's opt_flag is NULL, so neither == nor != matches it.
TYPED_TEST(InNullableTest, CompareNullableBoolColumnWithBoolOmitsNullRow) {
    EXPECT_EQ(matching_ids<TypeParam>(fields::InNullableRow.opt_flag == true), (std::vector{1}));
    EXPECT_EQ(matching_ids<TypeParam>(fields::InNullableRow.opt_flag == false), (std::vector{2}));
    EXPECT_EQ(matching_ids<TypeParam>(fields::InNullableRow.opt_flag != true), (std::vector{2}));
    EXPECT_EQ(matching_ids<TypeParam>(fields::InNullableRow.opt_flag != false), (std::vector{1}));
    EXPECT_EQ(matching_ids<TypeParam>(fields::InNullableRow.opt_flag == std::nullopt), (std::vector{3}));
}

// HAVING takes the same Expr as where(), so the same gate and the same bind apply.
TYPED_TEST(InNullableTest, HavingComparesBoolGroupKey) {
    storm::QuerySet<InNullableRow, TypeParam> qs;
    auto                                      result = qs.template group_by<fields::InNullableRow.is_active>()
                          .having(fields::InNullableRow.is_active == true)
                          .count()
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    ASSERT_EQ(result.value().size(), 1U);
    EXPECT_TRUE(std::get<0>(*result.value().begin()));
    EXPECT_EQ(std::get<1>(*result.value().begin()), 2);
}

// The documented way to include NULL rows: IN alone never can.
TYPED_TEST(InNullableTest, IsNullOrInIncludesTheNullRow) {
    storm::QuerySet<InNullableRow, TypeParam> qs;
    auto result = qs.where(fields::InNullableRow.nickname.is_null() || fields::InNullableRow.nickname.in("alice"))
                          .select()
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    EXPECT_EQ(result.value().size(), 2U);
}

// Empty list -> `1 = 0` (where.cppm InExpression::to_sql). Matches nothing, NULL row included.
TYPED_TEST(InNullableTest, EmptyInMatchesNothing) {
    storm::QuerySet<InNullableRow, TypeParam> qs;
    auto                                      result = qs.where(fields::InNullableRow.nickname.in()).select().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    EXPECT_EQ(result.value().size(), 0U);
}

// The same empty list on integer columns — a non-null one (the PK) and a nullable one. The
// `1 = 0` fold is shared, but this is the int arm, not the string arm above (upstream: SQLAlchemy
// test_empty_set_against_integer_direct, #811).
TYPED_TEST(InNullableTest, EmptyInOnIntegerColumnsMatchesNothing) {
    storm::QuerySet<InNullableRow, TypeParam> qs;
    auto                                      by_pk = qs.where(fields::InNullableRow.id.in()).select().execute();
    ASSERT_TRUE(by_pk.has_value()) << by_pk.error().message();
    EXPECT_EQ(by_pk.value().size(), 0U);

    auto by_nullable = qs.where(fields::InNullableRow.score.in()).select().execute();
    ASSERT_TRUE(by_nullable.has_value()) << by_nullable.error().message();
    EXPECT_EQ(by_nullable.value().size(), 0U);
}

// Two empty INs ANDed: each folds to `1 = 0`, so the conjunction must still parse and match
// nothing (upstream: SQLAlchemy test_multiple_empty_sets_direct, #811).
TYPED_TEST(InNullableTest, TwoEmptyInsAndedMatchNothing) {
    storm::QuerySet<InNullableRow, TypeParam> qs;
    auto query = qs.where(fields::InNullableRow.score.in() && fields::InNullableRow.nickname.in()).select();
    // A literal `IN ()` is accepted by SQLite but rejected by PostgreSQL; pin the text so SQLite catches it too.
    const auto sql = query.sql();
    EXPECT_TRUE(sql.contains("1 = 0")) << sql;
    EXPECT_FALSE(sql.contains("IN (")) << sql;
    auto result = query.execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    EXPECT_EQ(result.value().size(), 0U);
}

// Nullability must leave no trace in the emitted text — the column's NULL-ness is row data the
// DB evaluates, never something Storm binds or spells.
TYPED_TEST(InNullableTest, NullableColumnEmitsPlainInText) {
    storm::QuerySet<InNullableRow, TypeParam> qs;
    const auto sql = qs.where(fields::InNullableRow.nickname.in("alice", "bob")).select().sql();
    EXPECT_TRUE(sql.contains(R"("nickname" IN (?, ?))")) << sql;
}

// NOLINTEND(readability-implicit-bool-conversion)
