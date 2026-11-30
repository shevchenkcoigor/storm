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
// operand tree, more than 4 operands, re-executing one builder, and the backend-specific
// INTERSECT precedence.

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

    // Uses UNION ALL + EXCEPT + UNION (same precedence, left-to-right in all backends).
    // Avoids INTERSECT which has higher precedence in PostgreSQL vs left-to-right in SQLite.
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
// INTERSECT after UNION: the same SQL text, different rows per backend (#870)
// ============================================================================

// A chain is emitted as one flat compound SELECT, without parentheses (SQLite rejects a parenthesised
// compound operand). SQLite reads it left to right, (Eng UNION Sales) INTERSECT active; PostgreSQL
// binds INTERSECT tighter, Eng UNION (Sales INTERSECT active). This pins today's behaviour, so a
// library fix shows up here; the YAML corpus rejects such a chain at compile time.
TYPED_TEST(SetOpTest, IntersectAfterUnionFollowsEachBackendsPrecedence) {
    QuerySet<Person, TypeParam> qs1;
    QuerySet<Person, TypeParam> qs2;
    QuerySet<Person, TypeParam> qs3;

    // Engineering: 6 rows, 5 active. Sales: 5 rows, all active.
    // Left to right: the active rows of Engineering + Sales = 5 + 5 = 10.
    // INTERSECT first: all 6 Engineering rows + the 5 active Sales rows = 11.
    auto builder = qs1.where(fields::Person.department == "Engineering")
                           .union_(qs2.where(fields::Person.department == "Sales"));
    auto result =
            std::move(builder).intersect_(qs3.where(fields::Person.is_active == true).capture_operand()).execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    constexpr std::size_t expected = storm::test::is_postgresql<TypeParam>() ? 11 : 10;
    EXPECT_EQ(result->size(), expected);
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
