#include <gtest/gtest.h>
#include <meta>

#include "test_db_helpers.h"

// NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)

import storm_defaults;
import storm_db_concept;
import storm_db_default_connection;
import storm_db_postgresql;
import storm_db_sqlite;
import storm_model;
import storm_orm_indexes;
import storm_orm_schema;
import storm_orm_fields;
import storm_orm_statements_insert;
import storm_orm_utilities;
import std;

#include "../../shared/models/person.h"        // NOSONAR cpp:S954
#include "../../shared/models/uuid_pk_model.h" // NOSONAR cpp:S954
#include "test_fixture.h"

using storm::db::HashedSql;
using storm::db::string_equal;
using storm::db::string_hash;
using storm::orm::statements::InsertStatement;
using storm::orm::statements::ReturnId;

// ============================================================================
// Precomputed-hash statement-cache lookup (#964)
//
// Static SQL is looked up through a HashedSql key: its std::hash is computed
// once, when the key is built, instead of on every prepare_cached() call. The
// key goes into the SAME map as plain std::string_view lookups, so a hashed
// lookup must find an entry an unhashed one inserted and vice versa, and
// eviction, clearing and the hit/miss counters must behave exactly as before.
// ============================================================================

namespace {

    // ---------------------------------------------------------- key invariants
    // The key's hash must equal what the map computes for the stored std::string,
    // or a hashed lookup lands in the wrong bucket and never finds the entry.
    TEST(HashedSqlKey, HashMatchesStoredStringHash) {
        const std::string stored = "SELECT 1";
        const HashedSql   key{stored};
        EXPECT_EQ(string_hash{}(key), string_hash{}(stored));
        EXPECT_EQ(key.hash(), std::hash<std::string_view>{}(stored));
        EXPECT_EQ(key.text(), std::string_view{stored});
    }

    // Equality compares the TEXT, in both argument orders: a matching hash is
    // never taken as a match on its own.
    TEST(HashedSqlKey, EqualityComparesText) {
        const HashedSql   key{"SELECT 1"};
        const std::string same  = "SELECT 1";
        const std::string other = "SELECT 2";
        EXPECT_TRUE(string_equal{}(key, same));
        EXPECT_TRUE(string_equal{}(same, key));
        EXPECT_FALSE(string_equal{}(key, other));
        EXPECT_FALSE(string_equal{}(other, key));
    }

    // Hits, misses and size of a stats snapshot (evictions are checked where they matter).
    auto expect_stats(const storm::db::CacheStats& actual, const storm::db::CacheStats& expected) -> void {
        EXPECT_EQ(actual.hits, expected.hits);
        EXPECT_EQ(actual.misses, expected.misses);
        EXPECT_EQ(actual.current_size, expected.current_size);
    }

    // ---------------------------------------------------- both backends, raw cache
    template <typename ConnType> class HashedSqlCacheTest : public ::testing::Test {
      public:
        auto SetUp() -> void override {
            if (!storm::test::backend_available<ConnType>()) {
                GTEST_SKIP() << "Backend unavailable";
            }
        }

        static auto open(std::size_t capacity = 512) -> ConnType {
            auto conn = ConnType::open(
                    storm::test::get_connection_string<ConnType>(), {.statement_cache_capacity = capacity}
            );
            EXPECT_TRUE(conn.has_value());
            return std::move(*conn);
        }
    };

    TYPED_TEST_SUITE(HashedSqlCacheTest, DatabaseTypes);

    // A hashed lookup finds the entry an unhashed lookup inserted (a hit, same pointer).
    TYPED_TEST(HashedSqlCacheTest, HashedLookupFindsUnhashedEntry) {
        auto conn  = TestFixture::open();
        auto plain = conn.prepare_cached("SELECT 1");
        ASSERT_TRUE(plain.has_value());

        auto hashed = conn.prepare_cached(HashedSql{"SELECT 1"});
        ASSERT_TRUE(hashed.has_value());
        EXPECT_EQ(*hashed, *plain);
        expect_stats(conn.cache_stats(), {.hits = 1, .misses = 1, .current_size = 1});
    }

    // An unhashed lookup finds the entry a hashed lookup inserted.
    TYPED_TEST(HashedSqlCacheTest, UnhashedLookupFindsHashedEntry) {
        auto conn   = TestFixture::open();
        auto hashed = conn.prepare_cached(HashedSql{"SELECT 1"});
        ASSERT_TRUE(hashed.has_value());

        auto plain = conn.prepare_cached("SELECT 1");
        ASSERT_TRUE(plain.has_value());
        EXPECT_EQ(*plain, *hashed);
        expect_stats(conn.cache_stats(), {.hits = 1, .misses = 1, .current_size = 1});
    }

    // Repeated hashed lookups: one miss, then hits on the same statement.
    TYPED_TEST(HashedSqlCacheTest, HashedMissThenHits) {
        auto            conn = TestFixture::open();
        const HashedSql key{"SELECT 1"};
        auto            first = conn.prepare_cached(key);
        ASSERT_TRUE(first.has_value());
        auto second = conn.prepare_cached(key);
        auto third  = conn.prepare_cached(key);
        ASSERT_TRUE(second.has_value());
        ASSERT_TRUE(third.has_value());
        EXPECT_EQ(*second, *first);
        EXPECT_EQ(*third, *first);
        expect_stats(conn.cache_stats(), {.hits = 2, .misses = 1, .current_size = 1});
    }

    // A hashed key for other text is a miss: a new statement, not the cached one.
    TYPED_TEST(HashedSqlCacheTest, HashedLookupOfOtherTextMisses) {
        auto conn  = TestFixture::open();
        auto plain = conn.prepare_cached("SELECT 1");
        ASSERT_TRUE(plain.has_value());

        auto other = conn.prepare_cached(HashedSql{"SELECT 2"});
        ASSERT_TRUE(other.has_value());
        EXPECT_NE(*other, *plain);
        expect_stats(conn.cache_stats(), {.hits = 0, .misses = 2, .current_size = 2});
    }

    // A prepare error through a hashed key is reported and caches nothing.
    TYPED_TEST(HashedSqlCacheTest, HashedPrepareErrorCachesNothing) {
        auto conn   = TestFixture::open();
        auto result = conn.prepare_cached(HashedSql{"NOT VALID SQL"});
        EXPECT_FALSE(result.has_value());
        EXPECT_EQ(conn.cache_stats().current_size, 0U);
    }

    // Eviction is shared: hashed and unhashed inserts count against one capacity,
    // and a hashed re-hit sets the CLOCK bit that keeps the hot entry alive.
    TYPED_TEST(HashedSqlCacheTest, EvictionCountsMixedLookups) {
        auto            conn = TestFixture::open(2);
        const HashedSql hot{"SELECT 100"};
        ASSERT_TRUE(conn.prepare_cached(hot).has_value()); // miss

        constexpr int kColdRounds = 6;
        for (int i = 0; i < kColdRounds; ++i) {
            ASSERT_TRUE(conn.prepare_cached(hot).has_value()); // hashed re-hit sets the ref bit
            std::string cold = "SELECT ";
            cold += std::to_string(i);
            if (i % 2 == 0) {
                ASSERT_TRUE(conn.prepare_cached(HashedSql{cold}).has_value());
            } else {
                ASSERT_TRUE(conn.prepare_cached(cold).has_value());
            }
        }
        auto stats = conn.cache_stats();
        EXPECT_EQ(stats.current_size, 2U);
        EXPECT_EQ(stats.evictions, static_cast<std::uint64_t>(kColdRounds) - 1U);

        // The hot entry survived: an unhashed lookup of it is a hit.
        const auto before = conn.cache_stats();
        ASSERT_TRUE(conn.prepare_cached("SELECT 100").has_value());
        const auto after = conn.cache_stats();
        EXPECT_EQ(after.misses, before.misses) << "hot entry was evicted despite hashed re-hits";
        EXPECT_EQ(after.hits, before.hits + 1);
    }

    // clear_statement_cache() drops entries inserted by either kind of lookup;
    // the next hashed lookup is a miss that prepares again.
    TYPED_TEST(HashedSqlCacheTest, ClearAllDropsHashedEntries) {
        auto            conn = TestFixture::open();
        const HashedSql key{"SELECT 1"};
        ASSERT_TRUE(conn.prepare_cached(key).has_value());
        ASSERT_TRUE(conn.prepare_cached("SELECT 2").has_value());
        ASSERT_EQ(conn.cached_statement_count(), 2U);

        conn.clear_statement_cache();
        EXPECT_EQ(conn.cached_statement_count(), 0U);

        const auto before = conn.cache_stats();
        ASSERT_TRUE(conn.prepare_cached(key).has_value());
        const auto after = conn.cache_stats();
        EXPECT_EQ(after.misses, before.misses + 1);
        EXPECT_EQ(after.hits, before.hits);
        EXPECT_EQ(after.current_size, 1U);
    }

    // clear_statement_cache(table) drops a hashed entry that references the
    // table and keeps the others; hashed lookups then miss / hit accordingly.
    TYPED_TEST(HashedSqlCacheTest, ClearTableDropsMatchingHashedEntry) {
        auto            conn = TestFixture::open();
        const HashedSql persons{"SELECT 1 AS persons"};
        const HashedSql messages{"SELECT 1 AS messages"};
        ASSERT_TRUE(conn.prepare_cached(persons).has_value());
        ASSERT_TRUE(conn.prepare_cached(messages).has_value());

        conn.clear_statement_cache(std::string_view{"persons"});
        EXPECT_EQ(conn.cached_statement_count(), 1U);

        auto before = conn.cache_stats();
        ASSERT_TRUE(conn.prepare_cached(messages).has_value());
        auto after = conn.cache_stats();
        EXPECT_EQ(after.hits, before.hits + 1) << "unrelated hashed entry must survive";

        before = after;
        ASSERT_TRUE(conn.prepare_cached(persons).has_value());
        after = conn.cache_stats();
        EXPECT_EQ(after.misses, before.misses + 1) << "cleared hashed entry must be prepared again";
    }

    // ------------------------------------------------ insert hot path (wiring)
    // The single-row insert looks its static SQL up through a HashedSql key, while
    // to_sql() still uses the plain text. Both must land on ONE cache entry.
    template <typename ConnType> class HashedInsertPathTest : public StormTestFixture<Person, ConnType, UuidPkModel> {};

    TYPED_TEST_SUITE(HashedInsertPathTest, DatabaseTypes);

    TYPED_TEST(HashedInsertPathTest, SingleInsertSharesEntryWithToSql) {
        using ConnType  = TypeParam;
        using Insert    = InsertStatement<Person, ConnType>;
        const auto conn = storm::db::DefaultConnection<ConnType>::get();

        const Person alice{.name = "Alice", .age = 30};
        const Person bob{.name = "Bob", .age = 31};
        const Person carol{.name = "Carol", .age = 32};

        ASSERT_TRUE(Insert().template query<ReturnId::No>(alice).to_sql().has_value());
        const auto after_to_sql = conn->cache_stats();

        ASSERT_TRUE(Insert().template query<ReturnId::No>(alice).execute().has_value());
        ASSERT_TRUE(Insert().template query<ReturnId::No>(bob).execute().has_value());
        const auto after_inserts = conn->cache_stats();
        EXPECT_EQ(after_inserts.current_size, after_to_sql.current_size);
        EXPECT_EQ(after_inserts.misses, after_to_sql.misses);
        EXPECT_EQ(after_inserts.hits, after_to_sql.hits + 2);

        // RETURNING variant: its own entry, shared the same way.
        ASSERT_TRUE(Insert().template query<ReturnId::Yes>(carol).to_sql().has_value());
        const auto after_returning_to_sql = conn->cache_stats();
        EXPECT_EQ(after_returning_to_sql.current_size, after_inserts.current_size + 1);
        EXPECT_EQ(after_returning_to_sql.misses, after_inserts.misses + 1);

        auto id = Insert().template query<ReturnId::Yes>(carol).execute();
        ASSERT_TRUE(id.has_value());
        EXPECT_GT(*id, 0);
        const auto after_returning = conn->cache_stats();
        EXPECT_EQ(after_returning.current_size, after_returning_to_sql.current_size);
        EXPECT_EQ(after_returning.misses, after_returning_to_sql.misses);
        EXPECT_EQ(after_returning.hits, after_returning_to_sql.hits + 1);
    }

    // A caller-supplied key (UUID PK, never DB-generated) takes the same hashed
    // path with its own INSERT text: one entry shared with to_sql().
    TYPED_TEST(HashedInsertPathTest, CallerKeyInsertSharesEntryWithToSql) {
        using ConnType  = TypeParam;
        using Insert    = InsertStatement<UuidPkModel, ConnType>;
        const auto conn = storm::db::DefaultConnection<ConnType>::get();

        const UuidPkModel first{.name = "first"};
        const UuidPkModel second{.name = "second"};

        ASSERT_TRUE(Insert().query(first).to_sql().has_value());
        const auto after_to_sql = conn->cache_stats();

        ASSERT_TRUE(Insert().query(first).execute().has_value());
        ASSERT_TRUE(Insert().query(second).execute().has_value());
        const auto after_inserts = conn->cache_stats();
        EXPECT_EQ(after_inserts.current_size, after_to_sql.current_size);
        EXPECT_EQ(after_inserts.misses, after_to_sql.misses);
        EXPECT_EQ(after_inserts.hits, after_to_sql.hits + 2);
    }

} // namespace

// NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes)
