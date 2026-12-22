#include <gtest/gtest.h>
#include "test_db_helpers.h"

import storm_defaults;
import storm_db_default_connection;
import storm_db_pool;
import storm_db_postgresql;
import storm_db_sqlite;
import storm_model;
import storm_orm_indexes;
import storm_orm_queryset;
import storm_orm_schema;
import storm_orm_statements_erase;
import storm_orm_statements_insert;
import storm_orm_statements_update;
import storm_orm_utilities;
import storm_orm_where;
import std;

#include "../../shared/models/person.h" // NOSONAR cpp:S954
#include "test_person_seed_fixture.h"
#include "test_seed_helpers.h"

static auto sorted_names(const auto& people) -> std::vector<std::string> {
    std::vector<std::string> names;
    for (const auto& p : people) {
        names.push_back(p.name);
    }
    std::ranges::sort(names);
    return names;
}

template <typename ConnType> class ComplexWhereTest : public PersonSeedFixture<ConnType> {};

TYPED_TEST_SUITE(ComplexWhereTest, DatabaseTypes);

TYPED_TEST(ComplexWhereTest, OrWithAnd) {
    auto young    = fields::Person.age < 26;
    auto old      = fields::Person.age > 35;
    auto mkt      = fields::Person.department == "Marketing";
    auto combined = young || (old && mkt);

    auto result = this->qs->where(combined).select().execute();
    ASSERT_TRUE(result.has_value()) << "Complex OR/AND should work";
    // age < 26: Alice, Grace, Karen, Paul, Yara.  age > 35 && Marketing: Sam (40), Xander (38).
    EXPECT_EQ(
            sorted_names(result.value()),
            (std::vector<std::string>{"Alice", "Grace", "Karen", "Paul", "Sam", "Xander", "Yara"})
    );
}

TYPED_TEST(ComplexWhereTest, NestedAndOr) {
    auto eng_young = fields::Person.department == "Engineering" && fields::Person.age < 30;
    auto sales_old = fields::Person.department == "Sales" && fields::Person.age > 29;

    auto result = this->qs->where(eng_young || sales_old).select().execute();
    ASSERT_TRUE(result.has_value());
    // Engineering && age < 30: Alice.  Sales && age > 29: Bob (30), Frank (45), Olivia (48).
    EXPECT_EQ(sorted_names(result.value()), (std::vector<std::string>{"Alice", "Bob", "Frank", "Olivia"}));
}

// ============================================================================
// Negation: !expr (#955)
// ============================================================================

template <typename ConnType> class NegatedWhereTest : public PersonSeedFixture<ConnType> {
  public:
    // Executes `expr` and compares the names with the PEOPLE_25 rows `matches` accepts.
    auto check_where(const storm::orm::where::Expr& expr, auto matches) -> void {
        auto result = this->qs->where(expr).select().execute();
        ASSERT_TRUE(result.has_value()) << result.error().message();
        const auto expected =
                sorted_names(storm::test::PEOPLE_25 | std::views::filter(matches) | std::ranges::to<std::vector>());
        ASSERT_FALSE(expected.empty()) << "the expectation must match some row to prove anything";
        EXPECT_EQ(sorted_names(result.value()), expected);
    }

    static auto sql_of(const storm::orm::where::Expr& expr) -> std::string {
        return storm::orm::where::to_sql(*expr.get());
    }
};

TYPED_TEST_SUITE(NegatedWhereTest, DatabaseTypes);

// Only an expression is negatable: a bare field is not one, so `!fields::Person.age == 30` — which C++
// parses as `(!age) == 30` — stays a compile error instead of filtering on something else.
template <typename Operand>
concept Negatable = requires(const Operand& operand) { !operand; };
static_assert(Negatable<storm::orm::where::Expr>);
static_assert(!Negatable<decltype(fields::Person.age)>);
static_assert(!Negatable<decltype(fields::Person.is_active)>);
static_assert(!Negatable<decltype(fields::Person.name.collate(storm::orm::utilities::Collate::NoCase))>);

TYPED_TEST(NegatedWhereTest, SqlTextOfEachLeaf) {
    EXPECT_EQ(this->sql_of(!(fields::Person.age == 30)), R"((NOT "age" = ?))");
    EXPECT_EQ(this->sql_of(!fields::Person.age.in(25, 30)), R"((NOT "age" IN (?, ?)))");
    EXPECT_EQ(this->sql_of(!fields::Person.age.in()), "(NOT 1 = 0)");
    EXPECT_EQ(this->sql_of(!fields::Person.name.like("A%")), R"((NOT "name" LIKE ?))");
    EXPECT_EQ(this->sql_of(!fields::Person.name.ilike("a%")), R"((NOT lower("name") LIKE lower(?)))");
    EXPECT_EQ(this->sql_of(!fields::Person.name.startswith("A")), R"((NOT "name" LIKE ? ESCAPE '!'))");
    EXPECT_EQ(this->sql_of(!fields::Person.age.between(28, 40)), R"((NOT "age" BETWEEN ? AND ?))");
    EXPECT_EQ(this->sql_of(!fields::Person.score.is_null()), R"((NOT "score" IS NULL))");
    EXPECT_EQ(this->sql_of(!fields::Person.score.is_not_null()), R"((NOT "score" IS NOT NULL))");
}

TYPED_TEST(NegatedWhereTest, SqlTextKeepsPrecedence) {
    auto older = fields::Person.age > 30;
    auto bob   = fields::Person.name == "Bob";

    EXPECT_EQ(this->sql_of(!(older || bob)), R"((NOT ("age" > ? OR "name" = ?)))");
    EXPECT_EQ(this->sql_of(!older || bob), R"(((NOT "age" > ?) OR "name" = ?))");
    EXPECT_EQ(this->sql_of(older && !bob), R"(("age" > ? AND (NOT "name" = ?)))");
    EXPECT_EQ(this->sql_of(!(older && !bob)), R"((NOT ("age" > ? AND (NOT "name" = ?))))");
    EXPECT_EQ(this->sql_of(!!older), R"((NOT (NOT "age" > ?)))");
}

// `!` builds a new expression: the operand can still be used un-negated.
TYPED_TEST(NegatedWhereTest, OperandIsUnchanged) {
    auto older   = fields::Person.age > 30;
    auto negated = !older;

    EXPECT_EQ(this->sql_of(older), R"("age" > ?)");
    this->check_where(older, [](const Person& p) { return p.age > 30; });
    this->check_where(negated, [](const Person& p) { return p.age <= 30; });
}

TYPED_TEST(NegatedWhereTest, EveryComparisonOperator) {
    this->check_where(!(fields::Person.age == 30), [](const Person& p) { return p.age != 30; });
    this->check_where(!(fields::Person.age != 30), [](const Person& p) { return p.age == 30; });
    this->check_where(!(fields::Person.age > 30), [](const Person& p) { return p.age <= 30; });
    this->check_where(!(fields::Person.age >= 30), [](const Person& p) { return p.age < 30; });
    this->check_where(!(fields::Person.age < 30), [](const Person& p) { return p.age >= 30; });
    this->check_where(!(fields::Person.age <= 30), [](const Person& p) { return p.age > 30; });
}

TYPED_TEST(NegatedWhereTest, ComparisonOfOtherColumnTypes) {
    this->check_where(!(fields::Person.salary > 60000.0), [](const Person& p) { return p.salary <= 60000.0; });
    this->check_where(!(fields::Person.is_active == true), [](const Person& p) { return !p.is_active; });
    this->check_where(!(fields::Person.department == "Sales"), [](const Person& p) { return p.department != "Sales"; });
}

TYPED_TEST(NegatedWhereTest, In) {
    this->check_where(!fields::Person.age.in(25, 30, 35), [](const Person& p) {
        return p.age != 25 && p.age != 30 && p.age != 35;
    });
    this->check_where(!fields::Person.name.in("Alice", "Bob"), [](const Person& p) {
        return p.name != "Alice" && p.name != "Bob";
    });
}

// An empty IN is false for every row, NULL ones included, so its negation keeps every row.
TYPED_TEST(NegatedWhereTest, EmptyInMatchesEveryRow) {
    this->check_where(!fields::Person.score.in(), [](const Person& /*p*/) { return true; });
}

// The seeded text starts and ends with one case only, so the backends' LIKE case rules agree here.
TYPED_TEST(NegatedWhereTest, InTogetherWithItsNegation) {
    auto&      age      = fields::Person.age;
    const auto contrary = [this](const storm::orm::where::Expr& expr) {
        auto result = this->qs->where(expr).select().execute();
        ASSERT_TRUE(result.has_value()) << result.error().message();
        EXPECT_TRUE(result->empty());
    };

    contrary(age.in(25, 30) && !age.in(25, 30));
    contrary(age.in() && !age.in());
    contrary(age.in() && !age.in(25, 30));
    this->check_where(age.in(25, 30) && !age.in(), [](const Person& p) { return p.age == 25 || p.age == 30; });
    this->check_where(!fields::Person.name.in(), [](const Person& /*p*/) { return true; });
}
TYPED_TEST(NegatedWhereTest, LikeForms) {
    const auto not_a = [](const Person& p) { return !p.name.starts_with('A'); };
    this->check_where(!fields::Person.name.like("A%"), not_a);
    this->check_where(!fields::Person.name.ilike("a%"), not_a);
    this->check_where(!fields::Person.name.startswith("A"), not_a);
    this->check_where(!fields::Person.name.endswith("y"), [](const Person& p) { return !p.name.ends_with('y'); });
    this->check_where(!fields::Person.department.contains("port"), [](const Person& p) {
        return p.department != "Support";
    });
}

TYPED_TEST(NegatedWhereTest, Between) {
    this->check_where(!fields::Person.age.between(28, 40), [](const Person& p) { return p.age < 28 || p.age > 40; });
}

TYPED_TEST(NegatedWhereTest, NullChecks) {
    this->check_where(!fields::Person.score.is_null(), [](const Person& p) { return p.score.has_value(); });
    this->check_where(!fields::Person.score.is_not_null(), [](const Person& p) { return !p.score.has_value(); });
    this->check_where(!(fields::Person.score == std::nullopt), [](const Person& p) { return p.score.has_value(); });
}

// The rows differ from those of a misplaced NOT: `NOT age > 30 OR name = 'Bob'` would keep Bob.
TYPED_TEST(NegatedWhereTest, NestedAndOr) {
    auto older = fields::Person.age > 30;
    auto bob   = fields::Person.name == "Bob";
    auto sales = fields::Person.department == "Sales";

    this->check_where(!(older || bob), [](const Person& p) { return p.age <= 30 && p.name != "Bob"; });
    this->check_where(!older || bob, [](const Person& p) { return p.age <= 30 || p.name == "Bob"; });
    this->check_where(!(older && sales), [](const Person& p) { return p.age <= 30 || p.department != "Sales"; });
    this->check_where(!older && sales, [](const Person& p) { return p.age <= 30 && p.department == "Sales"; });
    this->check_where(!((older && !sales) || bob), [](const Person& p) {
        return (p.age <= 30 || p.department == "Sales") && p.name != "Bob";
    });
}

// Parameters are bound in text order across a NOT that sits between two other operands.
TYPED_TEST(NegatedWhereTest, BindsParametersInTextOrder) {
    this->check_where(
            fields::Person.age > 25 && !fields::Person.age.between(30, 40) && fields::Person.name != "Leo",
            [](const Person& p) { return p.age > 25 && (p.age < 30 || p.age > 40) && p.name != "Leo"; }
    );
}

TYPED_TEST(NegatedWhereTest, DoubleNegation) {
    this->check_where(!!(fields::Person.age > 30), [](const Person& p) { return p.age > 30; });
    // Still no NULL rows: NOT NOT NULL is NULL.
    this->check_where(!!(fields::Person.score > 70), [](const Person& p) { return p.score > 70; });
}

// Three-valued logic: a predicate on a NULL column is NULL, and so is its negation. Such a row is in
// neither result, for every operator that takes an operand.
TYPED_TEST(NegatedWhereTest, NullOperandMatchesNeitherSide) {
    this->check_where(!(fields::Person.score > 70), [](const Person& p) {
        return p.score.has_value() && *p.score <= 70;
    });
    this->check_where(!(fields::Person.score == 85), [](const Person& p) {
        return p.score.has_value() && *p.score != 85;
    });
    this->check_where(!fields::Person.score.in(85, 90), [](const Person& p) {
        return p.score.has_value() && *p.score != 85 && *p.score != 90;
    });
    this->check_where(!fields::Person.score.between(60, 90), [](const Person& p) {
        return p.score.has_value() && (*p.score < 60 || *p.score > 90);
    });
    this->check_where(!fields::Person.nickname.startswith("Ali"), [](const Person& p) {
        return p.nickname.has_value() && !p.nickname->starts_with("Ali");
    });
}

TYPED_TEST(NegatedWhereTest, NullRowsAreAddedWithIsNull) {
    this->check_where(!(fields::Person.score > 70) || fields::Person.score.is_null(), [](const Person& p) {
        return !p.score.has_value() || *p.score <= 70;
    });
}

// NULL OR TRUE is TRUE and NULL AND FALSE is FALSE, so a NULL inside does not always hide the row.
TYPED_TEST(NegatedWhereTest, NullInsideNegatedAndOr) {
    this->check_where(!(fields::Person.score > 70 && fields::Person.age > 30), [](const Person& p) {
        return p.age <= 30 || (p.score.has_value() && *p.score <= 70);
    });
    this->check_where(!(fields::Person.score > 70 || fields::Person.age > 30), [](const Person& p) {
        return p.score.has_value() && *p.score <= 70 && p.age <= 30;
    });
}

TYPED_TEST(NegatedWhereTest, NoMatchingRow) {
    auto result = this->qs->where(!(fields::Person.age > 0)).select().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    EXPECT_TRUE(result->empty());
}

TYPED_TEST(NegatedWhereTest, ChainedWhereOrderByAndLimit) {
    auto result = this->qs->where(!fields::Person.department.in("Sales", "HR"))
                          .where(!(fields::Person.age < 40))
                          .template order_by<fields::Person.name>()
                          .limit(2)
                          .select()
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    std::vector<std::string> names;
    for (const auto& p : *result) {
        names.push_back(p.name);
    }
    // Eve (40), Leo (42), Sam (40), Victor (45) match; the first two by name.
    EXPECT_EQ(names, (std::vector<std::string>{"Eve", "Leo"}));
}
