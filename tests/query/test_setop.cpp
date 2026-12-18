#include <gtest/gtest.h>
#include "test_db_helpers.h"
#include "plf_hive/plf_hive.h"

// NOLINTBEGIN(misc-const-correctness)

import storm;
import std;

using storm::QuerySet;

#include "../../shared/models/message.h" // NOSONAR cpp:S954
#include "../../shared/models/people_25.h"
#include "../../shared/models/person.h"
#include "test_fixture.h"

template <typename ConnType> class SetOpTest : public StormTestFixture<Person, ConnType, Message> {
  protected:
    auto on_after_setup(const std::shared_ptr<ConnType>& /*conn*/) -> void override {
        QuerySet<Person, ConnType> qs;
        auto                       result = qs.insert(std::span<const Person>(storm::test::PEOPLE_25)).execute();
        ASSERT_TRUE(result.has_value()) << "Seed insert failed: " << result.error().message();
    }
};

TYPED_TEST_SUITE(SetOpTest, DatabaseTypes);

// The chains whose expectation is a row count (one per operator, WHERE shape, LIMIT / OFFSET
// without ORDER BY, empty results, a 4-way union) are YAML cases in tests/test_cases/setop.yaml
// (#930). What stays here is what the corpus cannot express: full row order, to_sql(), a nested
// operand tree, more than 4 operands, re-executing one builder, and the SQL text of an INTERSECT
// after another operator (#908).

// ============================================================================
// ORDER BY on combined result
// ============================================================================

TYPED_TEST(SetOpTest, UnionWithOrderBy) {
    QuerySet<Person, TypeParam> qs_left;
    QuerySet<Person, TypeParam> qs_right;

    auto result = qs_left.where(fields::Person.department == "Engineering")
                          .union_(qs_right.where(fields::Person.department == "Sales"))
                          .template order_by<fields::Person.name>()
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    ASSERT_EQ(result->size(), 11);

    std::vector<std::string> names;
    for (const auto& p : *result) {
        names.push_back(p.name);
    }
    EXPECT_TRUE(std::ranges::is_sorted(names));
}

// ============================================================================
// ORDER BY + LIMIT
// ============================================================================

TYPED_TEST(SetOpTest, UnionWithOrderByAndLimit) {
    QuerySet<Person, TypeParam> qs_left;
    QuerySet<Person, TypeParam> qs_right;

    auto result = qs_left.where(fields::Person.department == "Engineering")
                          .union_(qs_right.where(fields::Person.department == "Sales"))
                          .template order_by<fields::Person.name>()
                          .limit(3)
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    // Engineering + Sales by name: Alice Bob Eve Frank Ivy Karen Leo Olivia Quinn Tina Victor.
    std::vector<std::string> names;
    for (const auto& p : *result) {
        names.push_back(p.name);
    }
    EXPECT_EQ(names, (std::vector<std::string>{"Alice", "Bob", "Eve"}));
}

// ============================================================================
// ORDER BY + LIMIT + OFFSET
// ============================================================================

TYPED_TEST(SetOpTest, UnionWithOrderByLimitOffset) {
    QuerySet<Person, TypeParam> qs_left;
    QuerySet<Person, TypeParam> qs_right;

    auto result = qs_left.where(fields::Person.department == "Engineering")
                          .union_(qs_right.where(fields::Person.department == "Sales"))
                          .template order_by<fields::Person.name>()
                          .limit(3)
                          .offset(2)
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    // Same ordering as above; OFFSET 2 skips Alice and Bob.
    std::vector<std::string> names;
    for (const auto& p : *result) {
        names.push_back(p.name);
    }
    EXPECT_EQ(names, (std::vector<std::string>{"Eve", "Frank", "Ivy"}));
}

// ============================================================================
// to_sql() with ORDER BY + LIMIT
// ============================================================================

TYPED_TEST(SetOpTest, ToSqlWithModifiers) {
    QuerySet<Person, TypeParam> qs_left;
    QuerySet<Person, TypeParam> qs_right;

    auto sql = qs_left.where(fields::Person.age > 30)
                       .union_(qs_right.where(fields::Person.age < 25))
                       .template order_by<fields::Person.name>()
                       .limit(5)
                       .to_sql();
    ASSERT_TRUE(sql.has_value()) << sql.error().message();
    constexpr std::string_view columns =
            R"(SELECT "id", "name", "age", "salary", "is_active", "years_experience", "department", "score", )"
            R"("nickname", "avatar" FROM "person")";
    // PostgreSQL inlines literals quoted and spells the NULL ordering out.
    constexpr bool pg = storm::db::SupportsPgDialect<TypeParam>;
    std::string    expected{columns};
    expected += pg ? R"( WHERE "age" > '30' UNION )" : R"( WHERE "age" > 30 UNION )";
    expected += columns;
    expected += pg ? R"( WHERE "age" < '25' ORDER BY "name" ASC NULLS FIRST LIMIT 5)"
                   : R"( WHERE "age" < 25 ORDER BY "name" ASC LIMIT 5)";
    EXPECT_EQ(*sql, expected);
}

// ============================================================================
// Complex nested expression: (A && B) || C
// ============================================================================

TYPED_TEST(SetOpTest, IntersectWithComplexNested) {
    QuerySet<Person, TypeParam> qs_left;
    QuerySet<Person, TypeParam> qs_right;

    // Left: (age > 40 && is_active) || department == "HR"
    //   age>40 && active: Frank(45),Leo(42),Olivia(48),Victor(45) = 4
    //   HR: Diana,Jack,Paul,Uma = 4
    //   No overlap -> 8
    // Right: salary > 50000
    //   All with salary > 50000 = 18 (excludes Paul(32k),Yara(35k),Tina(44k),Mia(46k),Diana(48k)) -> wait
    //   salary > 50000: 25 - 5 (Paul=32k,Yara=35k,Tina=44k,Mia=46k,Diana=48k) = 20
    // INTERSECT: rows in both = those from 8 that have salary>50k
    //   Frank(88k)✓,Leo(95k)✓,Olivia(98k)✓,Victor(93k)✓,Jack(85k)✓,Uma(69k)✓ = 6
    //   Diana(48k)✗,Paul(32k)✗ -> 6
    auto result = qs_left.where((fields::Person.age > 40 && fields::Person.is_active == true) ||
                                fields::Person.department == "HR")
                          .intersect_(qs_right.where(fields::Person.salary > 50000.0))
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    EXPECT_EQ(result->size(), 6);
}

// ============================================================================
// ORDER BY DESC
// ============================================================================

TYPED_TEST(SetOpTest, UnionWithOrderByDesc) {
    QuerySet<Person, TypeParam> qs_left;
    QuerySet<Person, TypeParam> qs_right;

    auto result = qs_left.where(fields::Person.department == "Engineering")
                          .union_(qs_right.where(fields::Person.department == "Sales"))
                          .template order_by<fields::Person.age, false>()
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    ASSERT_EQ(result->size(), 11);

    std::vector<int> ages;
    for (const auto& p : *result) {
        ages.push_back(p.age);
    }
    EXPECT_TRUE(std::ranges::is_sorted(ages, std::greater<>{}));
}

// ============================================================================
// Large result set (100+ rows via 5-way UNION ALL)
// ============================================================================

TYPED_TEST(SetOpTest, UnionAllLarge100Plus) {
    QuerySet<Person, TypeParam> qs1;
    QuerySet<Person, TypeParam> qs2;
    QuerySet<Person, TypeParam> qs3;
    QuerySet<Person, TypeParam> qs4;
    QuerySet<Person, TypeParam> qs5;

    // 5x UNION ALL of all 25 = 125
    auto builder = qs1.where(fields::Person.age > 0).union_all(qs2.where(fields::Person.age > 0));
    auto result  = std::move(builder)
                          .union_all(qs3.where(fields::Person.age > 0).capture_operand())
                          .union_all(qs4.where(fields::Person.age > 0).capture_operand())
                          .union_all(qs5.where(fields::Person.age > 0).capture_operand())
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    EXPECT_EQ(result->size(), 125);
}

// ============================================================================
// Repeated execution (statement caching correctness)
// ============================================================================

TYPED_TEST(SetOpTest, RepeatedExecution) {
    QuerySet<Person, TypeParam> qs_left;
    QuerySet<Person, TypeParam> qs_right;

    auto builder = qs_left.where(fields::Person.department == "Engineering")
                           .union_(qs_right.where(fields::Person.department == "Sales"));

    auto result1 = builder.execute();
    ASSERT_TRUE(result1.has_value()) << result1.error().message();
    EXPECT_EQ(result1->size(), 11);

    // Second execution on same builder should use cached statement
    auto result2 = builder.execute();
    ASSERT_TRUE(result2.has_value()) << result2.error().message();
    EXPECT_EQ(result2->size(), 11);
}

// ============================================================================
// UNION ALL, EXCEPT, UNION, EXCEPT in one chain (INTERSECT is covered separately)
// ============================================================================

TYPED_TEST(SetOpTest, UnionAllExceptUnionExceptChained) {
    QuerySet<Person, TypeParam> qs1;
    QuerySet<Person, TypeParam> qs2;
    QuerySet<Person, TypeParam> qs3;
    QuerySet<Person, TypeParam> qs4;
    QuerySet<Person, TypeParam> qs5;

    // UNION ALL + EXCEPT + UNION: one precedence level, left to right on every backend.
    // Eng(6) UNION ALL Sales(5)=11 → EXCEPT age>40=7 → UNION HR(4)=11 → EXCEPT !active=7
    auto builder = qs1.where(fields::Person.department == "Engineering")
                           .union_all(qs2.where(fields::Person.department == "Sales"));
    auto result = std::move(builder)
                          .except_(qs3.where(fields::Person.age > 40).capture_operand())
                          .union_(qs4.where(fields::Person.department == "HR").capture_operand())
                          .except_(qs5.where(fields::Person.is_active == false).capture_operand())
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    EXPECT_EQ(result->size(), 7);
}

// ============================================================================
// INTERSECT after another operator: left to right on every backend (#908)
// ============================================================================

// SQLite reads a compound SELECT left to right; PostgreSQL binds INTERSECT tighter than UNION /
// EXCEPT. Storm keeps the left-to-right reading on both: on PostgreSQL an INTERSECT that follows
// another operator gets everything before it parenthesized, (A UNION B) INTERSECT C. Each chain
// below returns different rows under PostgreSQL's own precedence, so a missing parenthesis fails.
//
// PEOPLE_25: Engineering 6 rows (Eve inactive), Sales 5 rows (all active).

TYPED_TEST(SetOpTest, IntersectAfterUnionEvaluatesLeftToRight) {
    QuerySet<Person, TypeParam> qs1;
    QuerySet<Person, TypeParam> qs2;
    QuerySet<Person, TypeParam> qs3;

    // (Eng UNION Sales) INTERSECT active = 5 + 5 = 10. INTERSECT first would keep inactive Eve: 11.
    auto builder = qs1.where(fields::Person.department == "Engineering")
                           .union_(qs2.where(fields::Person.department == "Sales"));
    auto result =
            std::move(builder).intersect_(qs3.where(fields::Person.is_active == true).capture_operand()).execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    EXPECT_EQ(result->size(), 10);
}

TYPED_TEST(SetOpTest, IntersectAfterExceptEvaluatesLeftToRight) {
    QuerySet<Person, TypeParam> qs1;
    QuerySet<Person, TypeParam> qs2;
    QuerySet<Person, TypeParam> qs3;

    // (Eng EXCEPT age > 40) = Alice, Eve, Ivy, Quinn; INTERSECT active = Alice, Ivy, Quinn.
    // INTERSECT first, Eng EXCEPT (age > 40 AND active), would keep Eve: 4.
    auto builder = qs1.where(fields::Person.department == "Engineering").except_(qs2.where(fields::Person.age > 40));
    auto result =
            std::move(builder).intersect_(qs3.where(fields::Person.is_active == true).capture_operand()).execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    EXPECT_EQ(result->size(), 3);
}

TYPED_TEST(SetOpTest, IntersectAfterUnionAllEvaluatesLeftToRight) {
    QuerySet<Person, TypeParam> qs1;
    QuerySet<Person, TypeParam> qs2;
    QuerySet<Person, TypeParam> qs3;

    // (Eng UNION ALL Eng) = 12 rows, each twice; INTERSECT active removes duplicates: 5.
    // INTERSECT first, Eng UNION ALL (Eng INTERSECT active), would return 6 + 5 = 11.
    auto builder = qs1.where(fields::Person.department == "Engineering")
                           .union_all(qs2.where(fields::Person.department == "Engineering"));
    auto result =
            std::move(builder).intersect_(qs3.where(fields::Person.is_active == true).capture_operand()).execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    EXPECT_EQ(result->size(), 5);
}

TYPED_TEST(SetOpTest, TwoIntersectsAfterOtherOperatorsEvaluateLeftToRight) {
    QuerySet<Person, TypeParam> qs1;
    QuerySet<Person, TypeParam> qs2;
    QuerySet<Person, TypeParam> qs3;
    QuerySet<Person, TypeParam> qs4;
    QuerySet<Person, TypeParam> qs5;

    // (Eng UNION Sales) INTERSECT active = 10; EXCEPT age > 40 drops Frank, Leo, Olivia, Victor = 6
    // (Alice, Bob, Ivy, Karen, Quinn, Tina); INTERSECT salary > 60000 = Bob, Ivy, Quinn.
    // PostgreSQL's precedence, Eng UNION (Sales INTERSECT active) EXCEPT (age > 40 INTERSECT
    // salary > 60000), would return 11 - 4 = 7.
    auto builder = qs1.where(fields::Person.department == "Engineering")
                           .union_(qs2.where(fields::Person.department == "Sales"));
    auto query = std::move(builder)
                         .intersect_(qs3.where(fields::Person.is_active == true).capture_operand())
                         .except_(qs4.where(fields::Person.age > 40).capture_operand())
                         .intersect_(qs5.where(fields::Person.salary > 60000.0).capture_operand())
                         .template order_by<fields::Person.name>();
    auto result = query.execute();
    ASSERT_TRUE(result.has_value()) << result.error().message() << " SQL: " << query.sql();
    std::vector<std::string> names;
    for (const auto& p : *result) {
        names.push_back(p.name);
    }
    EXPECT_EQ(names, (std::vector<std::string>{"Bob", "Ivy", "Quinn"})) << " SQL: " << query.sql();
}

TYPED_TEST(SetOpTest, OrderByAndLimitApplyToParenthesizedChain) {
    QuerySet<Person, TypeParam> qs1;
    QuerySet<Person, TypeParam> qs2;
    QuerySet<Person, TypeParam> qs3;

    // (Eng UNION Sales) INTERSECT active by name: Alice Bob Frank Ivy Karen Leo Olivia Quinn Tina
    // Victor. With INTERSECT first, inactive Eve would be third.
    auto builder = qs1.where(fields::Person.department == "Engineering")
                           .union_(qs2.where(fields::Person.department == "Sales"));
    auto query = std::move(builder)
                         .intersect_(qs3.where(fields::Person.is_active == true).capture_operand())
                         .template order_by<fields::Person.name>()
                         .limit(3)
                         .offset(1);
    auto result = query.execute();
    ASSERT_TRUE(result.has_value()) << result.error().message() << " SQL: " << query.sql();
    std::vector<std::string> names;
    for (const auto& p : *result) {
        names.push_back(p.name);
    }
    EXPECT_EQ(names, (std::vector<std::string>{"Bob", "Frank", "Ivy"})) << " SQL: " << query.sql();
}

// The SQL text: parentheses only on PostgreSQL, only before an INTERSECT that follows another
// operator, wrapping everything before it. The operands' own SQL is unchanged.
TYPED_TEST(SetOpTest, IntersectAfterOtherOperatorParenthesizesOnlyOnPostgresql) {
    QuerySet<Person, TypeParam> qs;
    const auto                  a = qs.where(fields::Person.department == "Engineering").capture_operand().sql;
    const auto                  b = qs.where(fields::Person.department == "Sales").capture_operand().sql;
    const auto                  c = qs.where(fields::Person.is_active == true).capture_operand().sql;
    const auto                  d = qs.where(fields::Person.age > 40).capture_operand().sql;
    const auto                  e = qs.where(fields::Person.salary > 60000.0).capture_operand().sql;

    auto query = qs.where(fields::Person.department == "Engineering")
                         .union_(qs.where(fields::Person.department == "Sales"))
                         .intersect_(qs.where(fields::Person.is_active == true).capture_operand())
                         .except_(qs.where(fields::Person.age > 40).capture_operand())
                         .intersect_(qs.where(fields::Person.salary > 60000.0).capture_operand());

    std::string expected;
    if constexpr (storm::db::SupportsPgDialect<TypeParam>) {
        expected += "((";
        expected += a;
        expected += " UNION ";
        expected += b;
        expected += ") INTERSECT ";
        expected += c;
        expected += " EXCEPT ";
        expected += d;
        expected += ") INTERSECT ";
    } else {
        expected += a;
        expected += " UNION ";
        expected += b;
        expected += " INTERSECT ";
        expected += c;
        expected += " EXCEPT ";
        expected += d;
        expected += " INTERSECT ";
    }
    expected += e;
    EXPECT_EQ(query.sql(), expected);
}

// No INTERSECT after another operator: the same flat text on both backends, no parentheses.
TYPED_TEST(SetOpTest, ChainWithoutIntersectAfterOtherOperatorHasNoParentheses) {
    QuerySet<Person, TypeParam> qs;
    const auto                  a = qs.where(fields::Person.department == "Engineering").capture_operand().sql;
    const auto                  b = qs.where(fields::Person.is_active == true).capture_operand().sql;
    const auto                  c = qs.where(fields::Person.age > 40).capture_operand().sql;
    const auto                  d = qs.where(fields::Person.department == "HR").capture_operand().sql;
    const auto                  e = qs.where(fields::Person.department == "Sales").capture_operand().sql;

    // INTERSECT INTERSECT, then UNION, EXCEPT, UNION ALL: left to right reads the same everywhere.
    auto query = qs.where(fields::Person.department == "Engineering")
                         .intersect_(qs.where(fields::Person.is_active == true))
                         .intersect_(qs.where(fields::Person.age > 40).capture_operand())
                         .union_(qs.where(fields::Person.department == "HR").capture_operand())
                         .except_(qs.where(fields::Person.department == "Sales").capture_operand())
                         .union_all(qs.where(fields::Person.department == "HR").capture_operand());

    std::string expected = a;
    expected += " INTERSECT ";
    expected += b;
    expected += " INTERSECT ";
    expected += c;
    expected += " UNION ";
    expected += d;
    expected += " EXCEPT ";
    expected += e;
    expected += " UNION ALL ";
    expected += d;
    const auto sql = query.sql();
    EXPECT_EQ(sql, expected);
    EXPECT_FALSE(sql.starts_with("(")) << sql;
}

// ============================================================================
// Compile-time safety: Finalized QuerySet cannot be used as set-op operand
// ============================================================================

// is_finalized() compile-time checks
static_assert(!QuerySet<Person, storm::db::sqlite::Connection>::is_finalized());
static_assert(QuerySet<Person, storm::db::sqlite::Connection, true>::is_finalized());

// Concepts for compile-time constraint verification
// (template SFINAE via concepts avoids experimental Clang requires-expression bug)
template <typename QS, typename Other>
concept CanUnion = requires(QS qs, Other other) { qs.union_(other); };

template <typename QS, typename Other>
concept CanUnionAll = requires(QS qs, Other other) { qs.union_all(other); };

template <typename QS, typename Other>
concept CanExcept = requires(QS qs, Other other) { qs.except_(other); };

template <typename QS, typename Other>
concept CanIntersect = requires(QS qs, Other other) { qs.intersect_(other); };

template <typename QS>
concept CanCaptureOperand = requires(QS qs) { qs.capture_operand(); };

using NormalQS    = QuerySet<Person, storm::db::sqlite::Connection>;
using FinalizedQS = QuerySet<Person, storm::db::sqlite::Connection, true>;

// Finalized QuerySet must NOT have set-op methods
static_assert(!CanUnion<FinalizedQS, NormalQS>);
static_assert(!CanUnionAll<FinalizedQS, NormalQS>);
static_assert(!CanExcept<FinalizedQS, NormalQS>);
static_assert(!CanIntersect<FinalizedQS, NormalQS>);

// Set-op methods must NOT accept finalized operands
static_assert(!CanUnion<NormalQS, FinalizedQS>);
static_assert(!CanUnionAll<NormalQS, FinalizedQS>);
static_assert(!CanExcept<NormalQS, FinalizedQS>);
static_assert(!CanIntersect<NormalQS, FinalizedQS>);

// capture_operand() must NOT be callable on finalized QuerySet
static_assert(!CanCaptureOperand<FinalizedQS>);

// limit/offset/order_by return finalized QS (not void) — [[nodiscard]] makes discard a warning
static_assert(!std::is_void_v<decltype(std::declval<NormalQS>().limit(1))>);
static_assert(!std::is_void_v<decltype(std::declval<NormalQS>().offset(1))>);
static_assert(!std::is_void_v<decltype(std::declval<NormalQS>().template order_by<fields::Person.name>())>);

// Non-finalized QuerySet MUST still have set-op methods (positive checks)
static_assert(CanUnion<NormalQS, NormalQS>);
static_assert(CanUnionAll<NormalQS, NormalQS>);
static_assert(CanExcept<NormalQS, NormalQS>);
static_assert(CanIntersect<NormalQS, NormalQS>);
static_assert(CanCaptureOperand<NormalQS>);

// NOLINTEND(misc-const-correctness)
