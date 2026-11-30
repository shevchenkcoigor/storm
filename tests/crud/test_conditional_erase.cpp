#include <gtest/gtest.h>
#include "test_db_helpers.h"

import storm_defaults;
import storm_db_default_connection;
import storm_db_postgresql;
import storm_db_sqlite;
import storm_model;
import storm_orm_indexes;
import storm_orm_schema;
import storm_orm_statements_erase;
import storm_orm_statements_insert;
import storm_orm_statements_select;
import std;

#include "../../shared/models/person.h" // NOSONAR cpp:S954
#include "test_fixture.h"
#include "test_seed_helpers.h"
using storm::orm::statements::EraseStatement;
using storm::orm::statements::SelectStatement;

// clang-tidy's readability-implicit-bool-conversion mis-fires on the GTest
// streamed-message idiom `EXPECT_*(...) << "literal"` (the const char* message,
// not the asserted condition). Band the whole file like other test files do.
// NOLINTBEGIN(readability-implicit-bool-conversion)

// Conditional bulk DELETE: (EraseStatement<Person, TypeParam>{}).query_where(cond)  (#198)
// The per-operator, IN/BETWEEN/LIKE/NULL, AND/OR and large-result cases are erase_where cases in
// tests/test_cases/writes.yaml (#930); what stays here is what the YAML corpus cannot express:
// the empty-where refusal and to_sql().
template <typename ConnType> class ConditionalEraseTest : public StormTestFixture<Person, ConnType> {
  public:
    auto on_after_setup(const std::shared_ptr<ConnType>&) -> void override {
        const std::vector<Person> seeded = {
                {.id = 1, .name = "Alice", .age = 30, .salary = 50000.0, .is_active = true, .department = "Eng"},
                {.id = 2, .name = "Bob", .age = 25, .salary = 40000.0, .is_active = false, .department = "Eng"},
                {.id = 3, .name = "Charlie", .age = 35, .salary = 60000.0, .is_active = true, .department = "Sales"},
                {.id = 4, .name = "Dave", .age = 40, .salary = 70000.0, .is_active = false, .department = "Sales"},
                {.id = 5, .name = "Eve", .age = 45, .salary = 80000.0, .is_active = true, .department = "Legacy"},
        };
        ASSERT_TRUE((storm::test::batch_insert<Person, ConnType>(seeded)));
    }

    static auto countPersons() -> int {
        auto result = (SelectStatement<Person, ConnType>{}).all().count().execute();
        return result.has_value() ? static_cast<int>(result.value()) : -1;
    }
};

TYPED_TEST_SUITE(ConditionalEraseTest, DatabaseTypes);

// --- Safety: empty WHERE refuses the full-table wipe --------------------
TYPED_TEST(ConditionalEraseTest, EmptyWhereIsRefused) {
    auto result = (EraseStatement<Person, TypeParam>{}).query_where(nullptr).execute();
    ASSERT_FALSE(result.has_value()) << "erase() with no where() must refuse to wipe the table";
    EXPECT_EQ(this->countPersons(), 5) << "Table must be untouched";
}

// --- to_sql() shape ------------------------------------------------------
TYPED_TEST(ConditionalEraseTest, ToSqlShape) {
    auto sql = (EraseStatement<Person, TypeParam>{}).query_where(fields::Person.age > 30).to_sql();
    ASSERT_TRUE(sql.has_value());
    EXPECT_TRUE(sql.value().contains("DELETE FROM")) << sql.value();
    EXPECT_TRUE(sql.value().contains("WHERE")) << sql.value();
}

TYPED_TEST(ConditionalEraseTest, ToSqlEmptyWhereRefused) {
    auto sql = (EraseStatement<Person, TypeParam>{}).query_where(nullptr).to_sql();
    EXPECT_FALSE(sql.has_value()) << "to_sql() on an unfiltered erase() must also refuse";
}

// NOLINTEND(readability-implicit-bool-conversion)
