#include <gtest/gtest.h>
#include "test_db_helpers.h"

import storm_defaults;
import storm_db_sqlite;
import storm_model;
import storm_orm_indexes;
import storm_orm_schema;
import storm_orm_statements_insert;
import storm_orm_statements_select;
import storm_orm_statements_update;
import std;

#include "../../shared/models/person.h" // NOSONAR cpp:S954
using storm::db::sqlite::Connection;
using storm::orm::schema::SchemaStatement;
using storm::orm::statements::InsertStatement;
using storm::orm::statements::SelectStatement;
using storm::orm::statements::UpdateStatement;

// Issue #748: the batch execute(span) used to prepare the UPDATE statement and hold
// its Statement* across TransactionGuard::begin(). On SQLite, BEGIN then went through
// prepare_cached(), so with the statement cache at capacity the BEGIN entry evicted
// the UPDATE entry and the loop bound/stepped a destroyed Statement. Since #742 the
// guard bypasses the cache; these cases keep the batch correct at capacity 1. Capacity 1 makes
// the eviction deterministic. ASAN in CI (rule 7) reports the use-after-free itself;
// an unsanitized build fails too: before the fix every 2+ row case returned "Failed
// to bind text parameter" on each run, with or without MallocScribble=1 (macOS).
// The single-object path runs no transaction, so nothing is prepared between
// obtaining the statement and using it; it is covered to show it is unaffected.
namespace {

    constexpr std::size_t kCacheCapacity = 1;
    constexpr int         kAgeBump       = 100;

    class UpdateBatchCacheEvictionTest : public ::testing::TestWithParam<int> {
      public:
        std::shared_ptr<Connection> conn_;
        std::vector<Person>         people_;

        auto SetUp() -> void override {
            conn_ = std::make_shared<Connection>(
                    Connection::open(":memory:", {.statement_cache_capacity = kCacheCapacity}).value()
            );
            ASSERT_TRUE(SchemaStatement<Person>::create_table_if_not_exists(conn_).has_value());
            const int rows = GetParam();
            for (int i = 1; i <= rows; ++i) {
                people_.emplace_back(Person{.id = i, .name = std::format("Person{}", i), .age = i});
            }
            auto inserted =
                    InsertStatement<Person, Connection>{conn_}.query(std::span<const Person>(people_)).execute();
            ASSERT_TRUE(inserted.has_value());
            conn_->clear_statement_cache(); // start the update from an empty, capacity-limited cache
            for (auto& person : people_) {
                person.age += kAgeBump;
            }
        }

        auto expect_stored_ages(int bumps = 1) const -> void {
            auto rows = SelectStatement<Person, Connection>{conn_}.all().execute();
            ASSERT_TRUE(rows.has_value()) << rows.error().message();
            ASSERT_EQ(std::ranges::distance(*rows), std::ssize(people_));
            for (const auto& row : *rows) {
                EXPECT_EQ(row.age, row.id + bumps * kAgeBump) << "row id " << row.id;
            }
        }
    };

} // namespace

TEST_P(UpdateBatchCacheEvictionTest, BatchUpdateStoresEveryRow) {
    auto result = UpdateStatement<Person, Connection>{conn_}.query(std::span<const Person>(people_)).execute();

    ASSERT_TRUE(result.has_value()) << result.error().message();
    expect_stored_ages();
}

TEST_P(UpdateBatchCacheEvictionTest, RepeatedBatchUpdateStoresEveryRow) {
    // The second run starts with the UPDATE statement (from the first run) cached, not empty.
    auto first = UpdateStatement<Person, Connection>{conn_}.query(std::span<const Person>(people_)).execute();
    ASSERT_TRUE(first.has_value()) << first.error().message();
    for (auto& person : people_) {
        person.age += kAgeBump;
    }

    auto second = UpdateStatement<Person, Connection>{conn_}.query(std::span<const Person>(people_)).execute();

    ASSERT_TRUE(second.has_value()) << second.error().message();
    expect_stored_ages(2);
}

// 1 row exercises the span path's no-transaction branch; 2+ the transactional batch.
INSTANTIATE_TEST_SUITE_P(RowCounts, UpdateBatchCacheEvictionTest, ::testing::Values(1, 2, 10, 1000));

TEST(UpdateSingleObjectCacheEvictionTest, SingleObjectUpdateStillWorks) {
    auto conn = std::make_shared<Connection>(
            Connection::open(":memory:", {.statement_cache_capacity = kCacheCapacity}).value()
    );
    ASSERT_TRUE(SchemaStatement<Person>::create_table_if_not_exists(conn).has_value());
    Person person{.id = 1, .name = "Solo", .age = 30};
    auto   inserted = InsertStatement<Person, Connection>{conn}.query(person).execute();
    ASSERT_TRUE(inserted.has_value());
    conn->clear_statement_cache();

    person.age  = 31;
    auto result = UpdateStatement<Person, Connection>{conn}.query(person).execute();

    ASSERT_TRUE(result.has_value()) << result.error().message();
    auto rows = SelectStatement<Person, Connection>{conn}.all().execute();
    ASSERT_TRUE(rows.has_value());
    ASSERT_EQ(std::ranges::distance(*rows), 1);
    EXPECT_EQ(rows->begin()->age, 31);
}
