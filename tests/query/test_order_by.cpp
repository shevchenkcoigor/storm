// test_order_by.cpp - Comprehensive tests for ORDER BY functionality
#include <gtest/gtest.h>
#include "test_db_helpers.h"

// NOLINTBEGIN(misc-const-correctness,performance-unnecessary-copy-initialization)

import storm_db_concept;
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
import storm_orm_statements_select;
import storm_orm_statements_update;
import storm_orm_where;
import std;

#include "../../shared/models/message.h"   // NOSONAR cpp:S954
#include "../../shared/models/people_25.h" // NOSONAR cpp:S954
#include "../../shared/models/person.h"
#include "test_fixture.h"
#include "test_seed_helpers.h"
#include "test_select_runner.h"
using storm::orm::statements::EraseStatement;
using storm::orm::statements::InsertStatement;
using storm::orm::statements::SelectStatement;

template <typename ConnType> auto insert_test_data(const std::vector<Person>& data) -> void {
    auto result = (InsertStatement<Person, ConnType>{}).query(data).execute();
    ASSERT_TRUE(result.has_value()) << "Failed to insert test data";
}

template <typename ConnType> class OrderByTest : public StormTestFixture<Person, ConnType> {
  protected:
    // Helper: verify age and name at each position in result set.
    // entries is a vector of {expected_age, expected_name} pairs.
    static void
    verify_order(const auto& people, const std::vector<std::pair<int, std::string>>& entries) { // NOSONAR(S6024)
        auto it = people.begin();
        for (std::size_t i = 0; i < entries.size(); ++i) {
            EXPECT_EQ(std::ranges::next(people.begin(), static_cast<std::ptrdiff_t>(i))->age, entries[i].first)
                    << "Wrong age at index " << i;
            EXPECT_EQ(std::ranges::next(people.begin(), static_cast<std::ptrdiff_t>(i))->name, entries[i].second)
                    << "Wrong name at index " << i;
        }
    }

    auto on_after_setup(const std::shared_ptr<ConnType>&) -> void override {
        ASSERT_TRUE((storm::test::batch_insert<Person, ConnType>(
                std::vector<Person>(storm::test::PEOPLE_25.begin(), storm::test::PEOPLE_25.end())
        )));
    }
};

TYPED_TEST_SUITE(OrderByTest, DatabaseTypes);

// ── One order_by() per chain (#909) ─────────────────────────────────────────────────────
// A second call used to replace the first one's terms silently. It is a compile error on every
// chain type that has order_by(), whatever is called between the two.

template <typename Chain, auto... Args>
concept AcceptsOrderBy = requires(Chain chain) { std::move(chain).template order_by<Args...>(); };

TYPED_TEST(OrderByTest, SecondOrderByOnQuerySetIsRejected) {
    using Qs      = storm::QuerySet<Person, TypeParam>;
    using Ordered = decltype(std::declval<Qs>().template order_by<fields::Person.age>());

    static_assert(AcceptsOrderBy<Qs, fields::Person.age>);
    static_assert(AcceptsOrderBy<Qs, fields::Person.age, false, fields::Person.name>);
    static_assert(AcceptsOrderBy<decltype(std::declval<Qs>().limit(1).offset(1)), fields::Person.age>);

    static_assert(!AcceptsOrderBy<Ordered, fields::Person.name>);
    static_assert(!AcceptsOrderBy<Ordered, fields::Person.age>);
    static_assert(
            !AcceptsOrderBy<decltype(std::declval<Ordered>().where(fields::Person.age > 1)), fields::Person.name>
    );
    static_assert(!AcceptsOrderBy<decltype(std::declval<Ordered>().limit(1)), fields::Person.name>);
    static_assert(!AcceptsOrderBy<decltype(std::declval<Ordered>().offset(1)), fields::Person.name>);
    static_assert(!AcceptsOrderBy<decltype(std::declval<Ordered>().to_finalized()), fields::Person.name>);
}

TYPED_TEST(OrderByTest, SecondOrderByAfterJoinIsRejected) {
    using Qs      = storm::QuerySet<Message, TypeParam>;
    using Ordered = decltype(std::declval<Qs>().template order_by<fields::Message.id>());

    static_assert(
            AcceptsOrderBy<decltype(std::declval<Qs>().template join<fields::Message.sender>()), fields::Message.id>
    );
    static_assert(!AcceptsOrderBy<
                  decltype(std::declval<Ordered>().template join<fields::Message.sender>()),
                  fields::Message.id>);
    static_assert(!AcceptsOrderBy<
                  decltype(std::declval<Ordered>().template left_join<fields::Message.sender>()),
                  fields::Message.id>);
}

TYPED_TEST(OrderByTest, SecondOrderByOnQueryIsRejected) {
    // select() / first() / get() on an already ordered QuerySet keep the flag ...
    using Qs      = storm::QuerySet<Person, TypeParam>;
    using Ordered = decltype(std::declval<Qs>().template order_by<fields::Person.age>());
    static_assert(AcceptsOrderBy<decltype(std::declval<Qs>().select()), fields::Person.age>);
    static_assert(AcceptsOrderBy<decltype(std::declval<Qs>().first()), fields::Person.age>);
    static_assert(AcceptsOrderBy<decltype(std::declval<Qs>().get()), fields::Person.age>);
    static_assert(!AcceptsOrderBy<decltype(std::declval<Ordered>().select()), fields::Person.name>);
    static_assert(!AcceptsOrderBy<decltype(std::declval<Ordered>().first()), fields::Person.name>);
    static_assert(!AcceptsOrderBy<decltype(std::declval<Ordered>().get()), fields::Person.name>);

    // ... and so does a chain built on the statement itself.
    using Query        = decltype(SelectStatement<Person, TypeParam>{}.all());
    using OrderedQuery = decltype(std::declval<Query>().template order_by<fields::Person.age>());
    using OrderedFirst = decltype(std::declval<Query>().first().template order_by<fields::Person.age>());
    using OrderedGet   = decltype(std::declval<Query>().get().template order_by<fields::Person.age>());
    static_assert(AcceptsOrderBy<Query, fields::Person.age, false, fields::Person.name>);
    static_assert(!AcceptsOrderBy<OrderedQuery, fields::Person.name>);
    static_assert(!AcceptsOrderBy<decltype(std::declval<OrderedQuery>().limit(1).offset(1)), fields::Person.name>);
    static_assert(
            !AcceptsOrderBy<decltype(std::declval<OrderedQuery>().where(fields::Person.age > 1)), fields::Person.name>
    );
    static_assert(!AcceptsOrderBy<decltype(std::declval<OrderedQuery>().first()), fields::Person.name>);
    static_assert(!AcceptsOrderBy<decltype(std::declval<OrderedQuery>().get()), fields::Person.name>);
    static_assert(!AcceptsOrderBy<OrderedFirst, fields::Person.name>);
    static_assert(!AcceptsOrderBy<decltype(std::declval<OrderedFirst>().offset(1)), fields::Person.name>);
    static_assert(!AcceptsOrderBy<OrderedGet, fields::Person.name>);
}

TYPED_TEST(OrderByTest, SecondOrderByOnSetOperationIsRejected) {
    using Qs      = storm::QuerySet<Person, TypeParam>;
    using SetOp   = decltype(std::declval<Qs>().union_(std::declval<const Qs&>()));
    using Ordered = std::remove_cvref_t<decltype(std::declval<SetOp>().template order_by<fields::Person.age>())>;
    using Operand = decltype(std::declval<Qs>().capture_operand());

    static_assert(AcceptsOrderBy<SetOp, fields::Person.age, false, fields::Person.name>);
    static_assert(!AcceptsOrderBy<Ordered, fields::Person.name>);
    static_assert(!AcceptsOrderBy<decltype(std::declval<Ordered>().limit(1)), fields::Person.name>);
    static_assert(!AcceptsOrderBy<decltype(std::declval<Ordered>().offset(1)), fields::Person.name>);
    static_assert(
            !AcceptsOrderBy<decltype(std::declval<Ordered>().union_all(std::declval<Operand>())), fields::Person.name>
    );
}

// order_by() on a set operation returns another type, so the operands, LIMIT and OFFSET set before
// it must be carried over, and a named builder must stay usable afterwards.
TYPED_TEST(OrderByTest, SetOperationOrderByKeepsEarlierState) {
    storm::QuerySet<Person, TypeParam> qs;

    auto       builder  = qs.where(fields::Person.age < 30).union_(qs.where(fields::Person.age >= 30));
    const auto unsorted = builder.sql();
    const auto by_age   = builder.template order_by<fields::Person.age>().sql();
    const auto by_name  = builder.template order_by<fields::Person.name, false>().sql();
    EXPECT_EQ(builder.sql(), unsorted);
    EXPECT_TRUE(by_age.starts_with(unsorted)) << by_age;
    EXPECT_TRUE(by_age.contains(R"(ORDER BY "age" ASC)")) << by_age;
    EXPECT_TRUE(by_name.contains(R"(ORDER BY "name" DESC)")) << by_name;
    EXPECT_FALSE(by_name.contains(R"("age" ASC)")) << by_name;

    auto window = std::move(builder).limit(3).offset(2).template order_by<fields::Person.id>().execute();
    ASSERT_TRUE(window.has_value()) << window.error().message();
    auto all = qs.template order_by<fields::Person.id>().limit(3).offset(2).select().execute();
    ASSERT_TRUE(all.has_value()) << all.error().message();
    ASSERT_EQ(window->size(), 3U);
    EXPECT_TRUE(std::ranges::equal(*window, *all, {}, &Person::id, &Person::id));
}

// limit() / offset() return the named builder itself, as an rvalue reference: order_by() must not
// move its connection and operands away.
TYPED_TEST(OrderByTest, SetOperationOrderByAfterLimitKeepsNamedBuilderUsable) {
    storm::QuerySet<Person, TypeParam> qs;

    auto builder = qs.where(fields::Person.age < 30).union_(qs.where(fields::Person.age >= 30));
    auto ordered = builder.limit(3).template order_by<fields::Person.id>();
    auto sorted  = ordered.execute();
    ASSERT_TRUE(sorted.has_value()) << sorted.error().message();
    EXPECT_EQ(sorted->size(), 3U);

    ASSERT_TRUE(builder.sql().contains(" UNION ")) << "order_by() emptied the named builder: " << builder.sql();
    auto again = builder.execute();
    ASSERT_TRUE(again.has_value()) << again.error().message();
    EXPECT_EQ(again->size(), 3U);
}

// The position of order_by() relative to limit() / offset() does not change the SQL; a joined
// leftmost operand also needs its alias flag carried over (SQLite qualifies ORDER BY with t1).
TYPED_TEST(OrderByTest, SetOperationOrderByPositionDoesNotChangeSql) {
    storm::QuerySet<Message, TypeParam> qs;
    const auto                          joined_union = [&qs] {
        return qs.template join<fields::Message.sender>().where(fields::Message.id > 1).union_(qs);
    };

    const auto last  = joined_union().limit(3).offset(2).template order_by<fields::Message.id>().sql();
    const auto first = joined_union().template order_by<fields::Message.id>().limit(3).offset(2).sql();
    EXPECT_EQ(last, first);

    constexpr std::string_view tail = storm::db::SupportsPgDialect<TypeParam>
                                              ? R"( ORDER BY "id" ASC NULLS FIRST LIMIT 3 OFFSET 2)"
                                              : R"( ORDER BY t1."id" ASC LIMIT 3 OFFSET 2)";
    EXPECT_EQ(last, joined_union().sql() + std::string(tail));
}

// ============================================================================
// Multiple Fields ORDER BY Tests
// ============================================================================

TYPED_TEST(OrderByTest, MultipleFieldsAllAsc) {
    // Order by age ASC, then name ASC
    auto result = (SelectStatement<Person, TypeParam>{})
                          .all()
                          .template order_by<fields::Person.age, fields::Person.name>()
                          .execute();
    ASSERT_TRUE(result.has_value());

    auto people = result.value();
    ASSERT_EQ(people.size(), 25);

    // Verify ordering: age ASC, then name ASC within same age
    // Age 22: Paul, Yara | Age 25: Alice, Grace, Karen | Age 27: Tina
    this->verify_order(people, {{22, "Paul"}, {22, "Yara"}, {25, "Alice"}, {25, "Grace"}, {25, "Karen"}, {27, "Tina"}});
}

TYPED_TEST(OrderByTest, MultipleFieldsMixedDirections) {
    // Order by age ASC, then name DESC
    auto result = (SelectStatement<Person, TypeParam>{})
                          .all()
                          .template order_by<fields::Person.age, true, fields::Person.name, false>()
                          .execute();
    ASSERT_TRUE(result.has_value());

    auto people = result.value();
    ASSERT_EQ(people.size(), 25);

    // Verify ordering: age ASC, then name DESC within same age
    // Age 22: Yara, Paul (DESC) | Age 25: Karen, Grace, Alice (DESC) | Age 27: Tina
    this->verify_order(people, {{22, "Yara"}, {22, "Paul"}, {25, "Karen"}, {25, "Grace"}, {25, "Alice"}, {27, "Tina"}});
}

TYPED_TEST(OrderByTest, MultipleFieldsAllDesc) {
    // Order by age DESC, then name DESC
    auto result = (SelectStatement<Person, TypeParam>{})
                          .all()
                          .template order_by<fields::Person.age, false, fields::Person.name, false>()
                          .execute();
    ASSERT_TRUE(result.has_value());

    auto people = result.value();
    ASSERT_EQ(people.size(), 25);

    // Verify ordering: age DESC, then name DESC
    // Age 48: Olivia | Age 45: Victor, Frank | Age 42: Leo | Age 40: Sam, Eve
    this->verify_order(people, {{48, "Olivia"}, {45, "Victor"}, {45, "Frank"}, {42, "Leo"}, {40, "Sam"}, {40, "Eve"}});
}

// ============================================================================
// Combined with WHERE Tests
// ============================================================================

TYPED_TEST(OrderByTest, WhereWithMultipleOrderBy) {
    // Filter age >= 30 and order by age ASC, name DESC
    auto result = (SelectStatement<Person, TypeParam>{})
                          .where(fields::Person.age >= 30)
                          .template order_by<fields::Person.age, true, fields::Person.name, false>()
                          .execute();
    ASSERT_TRUE(result.has_value());

    auto people = result.value();
    ASSERT_EQ(people.size(), 16);

    // age ASC, then name DESC inside each age.
    this->verify_order(
            people,
            {{30, "Quinn"},
             {30, "Ivy"},
             {30, "Bob"},
             {33, "Uma"},
             {33, "Henry"},
             {35, "Nick"},
             {35, "Charlie"},
             {36, "Rachel"},
             {38, "Xander"},
             {38, "Jack"},
             {40, "Sam"},
             {40, "Eve"},
             {42, "Leo"},
             {45, "Victor"},
             {45, "Frank"},
             {48, "Olivia"}}
    );
}

// ============================================================================
// Combined with LIMIT/OFFSET Tests
// ============================================================================

TYPED_TEST(OrderByTest, WithLimit) {
    // Get youngest 3 people
    auto result =
            (SelectStatement<Person, TypeParam>{}).all().template order_by<fields::Person.age>().limit(3).execute();
    ASSERT_TRUE(result.has_value());

    auto people = result.value();
    ASSERT_EQ(people.size(), 3);

    // First two should be age 22, third should be age 25
    EXPECT_EQ(std::ranges::next(people.begin(), 0)->age, 22);
    EXPECT_EQ(std::ranges::next(people.begin(), 1)->age, 22);
    EXPECT_EQ(std::ranges::next(people.begin(), 2)->age, 25);
}

TYPED_TEST(OrderByTest, WithLimitAndOffset) {
    // Get people ranked 4-6 by name
    auto result = (SelectStatement<Person, TypeParam>{})
                          .all()
                          .template order_by<fields::Person.name>()
                          .limit(3)
                          .offset(3)
                          .execute();
    ASSERT_TRUE(result.has_value());

    auto people = result.value();
    ASSERT_EQ(people.size(), 3);

    EXPECT_EQ(std::ranges::next(people.begin(), 0)->name, "Diana");
    EXPECT_EQ(std::ranges::next(people.begin(), 1)->name, "Eve");
    EXPECT_EQ(std::ranges::next(people.begin(), 2)->name, "Frank");
}

TYPED_TEST(OrderByTest, OrderByBeforeLimitOffset) {
    // Test that order_by works correctly with limit and offset
    auto result = (SelectStatement<Person, TypeParam>{})
                          .all()
                          .template order_by<fields::Person.age, false>()
                          .limit(5)
                          .offset(2)
                          .execute();
    ASSERT_TRUE(result.has_value());

    auto people = result.value();
    ASSERT_EQ(people.size(), 5);

    // Should get ages in descending order, skipping first 2 (48, 45)
    EXPECT_EQ(std::ranges::next(people.begin(), 0)->age, 45);
}

// ============================================================================
// Edge Cases
// ============================================================================

// EmptyResult: migrated to tests/test_cases/*.yaml (order_by_empty_result_where_no_match)

TYPED_TEST(OrderByTest, BooleanField) {
    // Order by boolean field
    auto result =
            (SelectStatement<Person, TypeParam>{}).all().template order_by<fields::Person.is_active, false>().execute();
    ASSERT_TRUE(result.has_value());

    auto people = result.value();
    ASSERT_EQ(people.size(), 25);

    // true comes before false in DESC order (1 > 0)
    EXPECT_TRUE(std::ranges::next(people.begin(), 0)->is_active);
}

TYPED_TEST(OrderByTest, ChainedWithMultipleClauses) {
    // Complex query: WHERE + ORDER BY + LIMIT + OFFSET (23 match age >= 25)
    auto result = (SelectStatement<Person, TypeParam>{})
                          .where(fields::Person.age >= 25)
                          .template order_by<fields::Person.age, fields::Person.name>()
                          .limit(5)
                          .offset(1)
                          .execute();
    ASSERT_TRUE(result.has_value());

    auto people = result.value();
    ASSERT_EQ(people.size(), 5);

    // age >= 25 ordered by (age, name): Alice, Grace, Karen (25), Tina (27), Diana, Mia (28), ...
    // OFFSET 1 skips Alice; LIMIT 5 takes the next five.
    this->verify_order(people, {{25, "Grace"}, {25, "Karen"}, {27, "Tina"}, {28, "Diana"}, {28, "Mia"}});
}

// ============================================================================
// Nullable Field ORDER BY Tests (NULL ordering)
// ============================================================================

template <typename ConnType> class OrderByNullableTest : public StormTestFixture<Person, ConnType> {
  protected:
    auto on_after_setup(const std::shared_ptr<ConnType>&) -> void override {
        // Insert test data with mix of NULL and non-NULL values
        std::vector<Person> const test_data = {
                {.id = 1, .name = "Alice", .score = std::optional<int>(100)},
                {.id = 2, .name = "Bob", .score = std::nullopt},
                {.id = 3, .name = "Charlie", .score = std::optional<int>(50)},
                {.id = 4, .name = "David", .score = std::nullopt},
                {.id = 5, .name = "Eve", .score = std::optional<int>(75)},
                {.id = 6, .name = "Frank", .score = std::nullopt},
                {.id = 7, .name = "Grace", .score = std::optional<int>(25)},
                {.id = 8, .name = "Henry", .score = std::optional<int>(100)},
        };

        insert_test_data<ConnType>(test_data);
    }
};

TYPED_TEST_SUITE(OrderByNullableTest, DatabaseTypes);

TYPED_TEST(OrderByNullableTest, NullableFieldAsc) {
    // Order by nullable score ASC
    // In SQLite, NULL values sort first in ASC order by default
    auto result = (SelectStatement<Person, TypeParam>{}).all().template order_by<fields::Person.score>().execute();
    ASSERT_TRUE(result.has_value());

    auto items = result.value();
    ASSERT_EQ(items.size(), 8);

    // SQLite default: NULL values come first in ASC order
    // First 3 should be NULL (Bob, David, Frank - sorted by insert order within NULLs)
    auto it = items.begin();
    EXPECT_FALSE(it->score.has_value()); // NULL
    ++it;
    EXPECT_FALSE(it->score.has_value()); // NULL
    ++it;
    EXPECT_FALSE(it->score.has_value()); // NULL

    // Then non-NULL values in ascending order: 25, 50, 75, 100, 100
    ++it;
    EXPECT_TRUE(it->score.has_value());
    EXPECT_EQ(it->score.value(), 25); // Grace
    ++it;
    EXPECT_TRUE(it->score.has_value());
    EXPECT_EQ(it->score.value(), 50); // Charlie
    ++it;
    EXPECT_TRUE(it->score.has_value());
    EXPECT_EQ(it->score.value(), 75); // Eve
    ++it;
    EXPECT_TRUE(it->score.has_value());
    EXPECT_EQ(it->score.value(), 100); // Alice or Henry
    ++it;
    EXPECT_TRUE(it->score.has_value());
    EXPECT_EQ(it->score.value(), 100); // Alice or Henry
}

TYPED_TEST(OrderByNullableTest, NullableFieldDesc) {
    // Order by nullable score DESC
    // In SQLite, NULL values sort last in DESC order by default
    auto result =
            (SelectStatement<Person, TypeParam>{}).all().template order_by<fields::Person.score, false>().execute();
    ASSERT_TRUE(result.has_value());

    auto items = result.value();
    ASSERT_EQ(items.size(), 8);

    // Non-NULL values first in descending order: 100, 100, 75, 50, 25
    auto it = items.begin();
    EXPECT_TRUE(it->score.has_value());
    EXPECT_EQ(it->score.value(), 100);
    ++it;
    EXPECT_TRUE(it->score.has_value());
    EXPECT_EQ(it->score.value(), 100);
    ++it;
    EXPECT_TRUE(it->score.has_value());
    EXPECT_EQ(it->score.value(), 75);
    ++it;
    EXPECT_TRUE(it->score.has_value());
    EXPECT_EQ(it->score.value(), 50);
    ++it;
    EXPECT_TRUE(it->score.has_value());
    EXPECT_EQ(it->score.value(), 25);

    // Then NULL values at the end
    ++it;
    EXPECT_FALSE(it->score.has_value());
    ++it;
    EXPECT_FALSE(it->score.has_value());
    ++it;
    EXPECT_FALSE(it->score.has_value());
}

TYPED_TEST(OrderByNullableTest, NullableFieldWithSecondarySort) {
    // Order by score ASC, then name ASC (to have deterministic ordering within same scores)
    auto result = (SelectStatement<Person, TypeParam>{})
                          .all()
                          .template order_by<fields::Person.score, true, fields::Person.name, true>()
                          .execute();
    ASSERT_TRUE(result.has_value());

    auto items = result.value();
    ASSERT_EQ(items.size(), 8);

    // NULLs first, sorted by name: Bob, David, Frank
    auto it = items.begin();
    EXPECT_FALSE(it->score.has_value());
    EXPECT_EQ(it->name, "Bob");
    ++it;
    EXPECT_FALSE(it->score.has_value());
    EXPECT_EQ(it->name, "David");
    ++it;
    EXPECT_FALSE(it->score.has_value());
    EXPECT_EQ(it->name, "Frank");

    // Non-NULL values sorted by score, then name
    ++it;
    EXPECT_EQ(it->score.value(), 25);
    EXPECT_EQ(it->name, "Grace");
    ++it;
    EXPECT_EQ(it->score.value(), 50);
    EXPECT_EQ(it->name, "Charlie");
    ++it;
    EXPECT_EQ(it->score.value(), 75);
    EXPECT_EQ(it->name, "Eve");
    ++it;
    EXPECT_EQ(it->score.value(), 100);
    EXPECT_EQ(it->name, "Alice"); // Alice before Henry alphabetically
    ++it;
    EXPECT_EQ(it->score.value(), 100);
    EXPECT_EQ(it->name, "Henry");
}

TYPED_TEST(OrderByNullableTest, AllNullValues) {
    // Create a new table with only NULL values
    (void)(EraseStatement<Person, TypeParam>{}).query_all().execute();

    std::vector<Person> const all_nulls = {
            {.id = 1, .name = "First", .score = std::nullopt},
            {.id = 2, .name = "Second", .score = std::nullopt},
            {.id = 3, .name = "Third", .score = std::nullopt},
    };
    auto insert_result = (InsertStatement<Person, TypeParam>{}).query(all_nulls).execute();
    ASSERT_TRUE(insert_result.has_value());

    // Order by nullable field when all values are NULL
    auto result = (SelectStatement<Person, TypeParam>{}).all().template order_by<fields::Person.score>().execute();
    ASSERT_TRUE(result.has_value());

    auto items = result.value();
    ASSERT_EQ(items.size(), 3);

    // All should be NULL
    for (const auto& item : items) {
        EXPECT_FALSE(item.score.has_value());
    }
}

// ============================================================================
// BLOB Field ORDER BY Tests
// ============================================================================

template <typename ConnType> class OrderByBlobTest : public StormTestFixture<Person, ConnType> {
  protected:
    auto on_after_setup(const std::shared_ptr<ConnType>&) -> void override {
        // Insert test data with various BLOB values
        // SQLite compares BLOBs byte-by-byte in memcmp order
        insert_test_data<ConnType>({
                {.id = 1, .name = "C", .avatar = {0x03, 0x00}},
                {.id = 2, .name = "A", .avatar = {0x01, 0x00}},
                {.id = 3, .name = "B", .avatar = {0x02, 0x00}},
                {.id = 4, .name = "A2", .avatar = {0x01, 0x01}},
                {.id = 5, .name = "Empty", .avatar = {}},
                {.id = 6, .name = "A_short", .avatar = {0x01}},
        });
    }
};

TYPED_TEST_SUITE(OrderByBlobTest, DatabaseTypes);

TYPED_TEST(OrderByBlobTest, BlobFieldAsc) {
    // Order by BLOB field ASC
    // SQLite sorts BLOBs by memcmp order (byte-by-byte comparison)
    auto result = (SelectStatement<Person, TypeParam>{}).all().template order_by<fields::Person.avatar>().execute();
    ASSERT_TRUE(result.has_value());

    auto items = result.value();
    ASSERT_EQ(items.size(), 6);

    // Expected order:
    // 1. Empty BLOB (sorts first - zero-length)
    // 2. {0x01} - shortest starting with 0x01
    // 3. {0x01, 0x00} - 0x01 prefix, then 0x00
    // 4. {0x01, 0x01} - 0x01 prefix, then 0x01
    // 5. {0x02, 0x00} - starts with 0x02
    // 6. {0x03, 0x00} - starts with 0x03

    auto it = items.begin();
    EXPECT_EQ(it->name, "Empty");
    EXPECT_TRUE(it->avatar.empty());
    ++it;
    EXPECT_EQ(it->name, "A_short");
    EXPECT_EQ(it->avatar, (std::vector<std::uint8_t>{0x01}));
    ++it;
    EXPECT_EQ(it->name, "A");
    EXPECT_EQ(it->avatar, (std::vector<std::uint8_t>{0x01, 0x00}));
    ++it;
    EXPECT_EQ(it->name, "A2");
    EXPECT_EQ(it->avatar, (std::vector<std::uint8_t>{0x01, 0x01}));
    ++it;
    EXPECT_EQ(it->name, "B");
    EXPECT_EQ(it->avatar, (std::vector<std::uint8_t>{0x02, 0x00}));
    ++it;
    EXPECT_EQ(it->name, "C");
    EXPECT_EQ(it->avatar, (std::vector<std::uint8_t>{0x03, 0x00}));
}

TYPED_TEST(OrderByBlobTest, BlobFieldDesc) {
    // Order by BLOB field DESC
    auto result =
            (SelectStatement<Person, TypeParam>{}).all().template order_by<fields::Person.avatar, false>().execute();
    ASSERT_TRUE(result.has_value());

    auto items = result.value();
    ASSERT_EQ(items.size(), 6);

    // Expected order (reverse of ASC):
    // 1. {0x03, 0x00}
    // 2. {0x02, 0x00}
    // 3. {0x01, 0x01}
    // 4. {0x01, 0x00}
    // 5. {0x01}
    // 6. Empty

    auto it = items.begin();
    EXPECT_EQ(it->name, "C");
    ++it;
    EXPECT_EQ(it->name, "B");
    ++it;
    EXPECT_EQ(it->name, "A2");
    ++it;
    EXPECT_EQ(it->name, "A");
    ++it;
    EXPECT_EQ(it->name, "A_short");
    ++it;
    EXPECT_EQ(it->name, "Empty");
}

TYPED_TEST(OrderByBlobTest, BlobWithSecondarySort) {
    // Order by BLOB ASC, then name ASC
    insert_test_data<TypeParam>({{.id = 7, .name = "0tie", .avatar = {0x01, 0x00}}});

    auto result = (SelectStatement<Person, TypeParam>{})
                          .all()
                          .template order_by<fields::Person.avatar, true, fields::Person.name, true>()
                          .execute();
    ASSERT_TRUE(result.has_value());

    auto items = result.value();
    ASSERT_EQ(items.size(), 7);

    // "0tie" shares the BLOB {0x01, 0x00} with "A" but was inserted AFTER it and sorts BEFORE it by
    // name, so only a working secondary key puts it first (insertion order would put "A" first).
    std::vector<std::string> names;
    for (const auto& item : items) {
        names.push_back(item.name);
    }
    EXPECT_EQ(names, (std::vector<std::string>{"Empty", "A_short", "0tie", "A", "A2", "B", "C"}));
}

TYPED_TEST(OrderByBlobTest, EmptyBlobsOnly) {
    // Test with only empty BLOBs
    (void)(EraseStatement<Person, TypeParam>{}).query_all().execute();

    std::vector<Person> const empty_blobs = {
            {.id = 1, .name = "First", .avatar = {}},
            {.id = 2, .name = "Second", .avatar = {}},
            {.id = 3, .name = "Third", .avatar = {}},
    };
    auto insert_result = (InsertStatement<Person, TypeParam>{}).query(empty_blobs).execute();
    ASSERT_TRUE(insert_result.has_value());

    auto result = (SelectStatement<Person, TypeParam>{}).all().template order_by<fields::Person.avatar>().execute();
    ASSERT_TRUE(result.has_value());

    auto items = result.value();
    ASSERT_EQ(items.size(), 3);

    // All empty BLOBs should be present
    for (const auto& item : items) {
        EXPECT_TRUE(item.avatar.empty());
    }
}

// ============================================================================
// ORDER BY with Empty Result Set (Additional scenarios)
// ============================================================================

TYPED_TEST(OrderByTest, EmptyResultWithMultipleOrderBy) {
    // Complex ORDER BY with no matching results
    auto result = (SelectStatement<Person, TypeParam>{})
                          .where(fields::Person.age > 100)
                          .template order_by<fields::Person.age, false, fields::Person.name, true>()
                          .execute();
    ASSERT_TRUE(result.has_value());

    const auto& people = result.value();
    EXPECT_EQ(people.size(), 0);
}

// EmptyTableOrderBy: migrated to tests/test_cases/*.yaml (order_by_empty_table)

// NOLINTEND(misc-const-correctness,performance-unnecessary-copy-initialization)
