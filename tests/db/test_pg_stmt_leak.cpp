#include <gtest/gtest.h>
#include <meta>
#include "test_db_helpers.h"

// NOLINTBEGIN(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes,readability-identifier-length)

import storm_db_postgresql;
import storm_db_sqlite;
import std;

// ============================================================================
// Issue #417 — server-side prepared-statement leak on cache eviction
//
// The bounded L3 statement cache (#273) evicts entries via CLOCK once it is
// full. SQLite finalizes the evicted statement through its unique_ptr deleter;
// PostgreSQL must symmetrically DEALLOCATE the server-side `_storm_N` prepared
// statement, or it accumulates on the backend for the connection's lifetime.
//
// The leak test runs ONLY against a real PostgreSQL server (auto-skips when it is off
// or unreachable). It churns far more distinct SQL than the cache holds, then
// reads pg_prepared_statements to assert the server-side count stays bounded by
// the cache capacity rather than growing with the churn count.
// ============================================================================

namespace {

    using PgConnection = storm::db::postgresql::Connection;

    // Read the number of live server-side prepared statements on this connection.
    auto count_server_prepared(PgConnection& conn) -> std::int64_t {
        auto stmt = conn.prepare("SELECT count(*) FROM pg_prepared_statements");
        EXPECT_TRUE(stmt.has_value());
        auto step = stmt->step();
        EXPECT_TRUE(step.has_value());
        EXPECT_TRUE(step.value());
        return stmt->extract_int64(0);
    }

    // Issue #892: every cache miss consumes one statement number, so a signed int could
    // overflow (UB) on a long-lived connection. The overflow is out of a test's reach;
    // check the type of the counter instead.
    consteval auto stmt_counter_is_uint64() -> bool {
        for (const auto member : std::meta::nonstatic_data_members_of(
                     ^^storm::db::postgresql::BasicConnection<storm::db::postgresql::RealApi>,
                     std::meta::access_context::unchecked()
             )) {
            if (std::meta::has_identifier(member) && std::meta::identifier_of(member) == "stmt_counter_") {
                const auto type = std::meta::type_of(member);
                return std::meta::is_unsigned_type(type) && std::meta::size_of(type) == sizeof(std::uint64_t);
            }
        }
        return false;
    }

    TEST(PgStatementName, CounterIsUnsigned64Bit) {
        EXPECT_TRUE(stmt_counter_is_uint64());
    }

    TEST(PgStatementLeak, CacheEvictionDeallocatesServerSide) {
        if (!storm::test::backend_available<PgConnection>()) {
            GTEST_SKIP() << "PostgreSQL not available (STORM_PG_CONNSTR=off or server unreachable)";
        }

        constexpr std::size_t kCapacity = 8;
        constexpr int         kChurn    = 200; // >> kCapacity → forces many evictions

        PgConnection::Config config;
        config.statement_cache_capacity = kCapacity;

        auto conn_result = PgConnection::open(storm::test::get_connection_string<PgConnection>(), config);
        ASSERT_TRUE(conn_result.has_value());
        PgConnection& conn = conn_result.value();

        // Churn many distinct SELECTs through prepare_cached(). Each unique SQL is
        // a fresh server-side prepared statement; once the cache is full, every
        // new one evicts (and must DEALLOCATE) an old one.
        for (int i = 0; i < kChurn; ++i) {
            auto stmt = conn.prepare_cached(std::format("SELECT {}", i));
            ASSERT_TRUE(stmt.has_value()) << "iteration " << i;
        }

        // The pg_prepared_statements probe itself uses prepare() (unnamed lifetime
        // here is a fresh `_storm_N`), so allow a small slack above capacity.
        const std::int64_t live = count_server_prepared(conn);
        EXPECT_LE(live, static_cast<std::int64_t>(kCapacity) + 4)
                << "server-side prepared statements grew without bound: " << live << " after churning " << kChurn
                << " distinct SQL through a cache of capacity " << kCapacity;
    }

} // namespace

// NOLINTEND(cppcoreguidelines-non-private-member-variables-in-classes,misc-non-private-member-variables-in-classes,readability-identifier-length)
