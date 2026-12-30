#include <gtest/gtest-spi.h>
#include <gtest/gtest.h>
#include <tuple>
#include "test_db_helpers.h"
#include "test_scoped_env.h"

import storm;
import std;

// ============================================================================
// Issue #1133 — STORM_REQUIRE_PG (set by commit.sh and CI) turns "PostgreSQL is not
// available" from a skip into a failure. The failure must be FATAL: gtest does not
// count a test with a recorded failure as skipped, so after a non-fatal one in SetUp()
// it would run the test body without a connection.
// ============================================================================

namespace {

    using PgConn = storm::db::postgresql::Connection;
    using storm::test::EnvName;
    using storm::test::ScopedEnv;

    constexpr const char* kUnreachable = "host=/nonexistent dbname=storm_db";

    auto pg_available() -> bool {
        return storm::test::backend_available<PgConn>();
    }

    // Issue #1145 — the helper owns the default, so no caller has to pass a string.
    TEST(PgConnstr, UnsetMeansTheDefaultDatabase) {
        const ScopedEnv connstr(EnvName{"STORM_PG_CONNSTR"}, nullptr);
        EXPECT_EQ(storm::test::get_connection_string<PgConn>(), "dbname=storm_db");
    }

    TEST(PgConnstr, AnExportedValueSelectsAnotherServer) {
        const ScopedEnv connstr(EnvName{"STORM_PG_CONNSTR"}, kUnreachable);
        EXPECT_EQ(storm::test::get_connection_string<PgConn>(), kUnreachable);
    }

    // libpq reads "" as "use the PG* defaults"; it is neither unset nor off.
    TEST(PgConnstr, AnEmptyValueIsPassedToLibpq) {
        const ScopedEnv connstr(EnvName{"STORM_PG_CONNSTR"}, "");
        EXPECT_EQ(storm::test::get_connection_string<PgConn>(), "");
    }

    TEST(PgConnstr, OffTurnsPostgresqlOffWithoutAFailure) {
        const ScopedEnv require(EnvName{"STORM_REQUIRE_PG"}, nullptr);
        const ScopedEnv connstr(EnvName{"STORM_PG_CONNSTR"}, "off");
        EXPECT_FALSE(pg_available());
    }

    TEST(RequirePg, OffFailsTheTest) {
        const ScopedEnv require(EnvName{"STORM_REQUIRE_PG"}, "1");
        const ScopedEnv connstr(EnvName{"STORM_PG_CONNSTR"}, "off");
        EXPECT_FATAL_FAILURE(std::ignore = pg_available(), "STORM_PG_CONNSTR=off");
    }

    TEST(RequirePg, UnreachableServerFailsTheTestWithTheLibpqError) {
        const ScopedEnv require(EnvName{"STORM_REQUIRE_PG"}, "1");
        const ScopedEnv connstr(EnvName{"STORM_PG_CONNSTR"}, kUnreachable);
        EXPECT_FATAL_FAILURE(std::ignore = pg_available(), "STORM_PG_CONNSTR");
        EXPECT_FATAL_FAILURE(std::ignore = pg_available(), "/nonexistent");
    }

    // Unset and empty both mean "not required": unavailable, and nothing recorded.
    TEST(RequirePg, WithoutTheVariableUnavailableIsNotAFailure) {
        for (const char* value : {static_cast<const char*>(nullptr), ""}) {
            const ScopedEnv require(EnvName{"STORM_REQUIRE_PG"}, value);
            const ScopedEnv unreachable(EnvName{"STORM_PG_CONNSTR"}, kUnreachable);
            EXPECT_FALSE(pg_available());
            const ScopedEnv off(EnvName{"STORM_PG_CONNSTR"}, "off");
            EXPECT_FALSE(pg_available());
        }
    }

    TEST(RequirePg, SqliteIsNotAffected) {
        const ScopedEnv require(EnvName{"STORM_REQUIRE_PG"}, "1");
        const ScopedEnv connstr(EnvName{"STORM_PG_CONNSTR"}, "off");
        EXPECT_TRUE(storm::test::backend_available<storm::db::sqlite::Connection>());
    }

    // An aborted transaction refuses every command, so the schema setup fails and touches nothing.
    // A free function: EXPECT_FATAL_FAILURE runs its statement in a static member function.
    auto init_schema_in_aborted_transaction() -> void {
        auto opened = PgConn::open(storm::test::get_connection_string<PgConn>());
        ASSERT_TRUE(opened.has_value()) << opened.error().message();
        const auto conn = std::make_shared<PgConn>(std::move(*opened));
        ASSERT_TRUE(conn->execute("BEGIN").has_value());
        ASSERT_FALSE(conn->execute("SELECT 1/0").has_value());
        storm::test::pg_schema_init<PgConn>(conn);
    }

    // A connected server that refuses the schema setup is an error with or without STORM_REQUIRE_PG.
    // The name must be cleared, or the next test would skip CREATE SCHEMA.
    TEST(PgSchemaInit, RefusedSetupFailsTheTestWithTheLibpqError) {
        if (!pg_available()) {
            GTEST_SKIP() << "PostgreSQL not available (STORM_PG_CONNSTR=off or server unreachable)";
        }
        const ScopedEnv   require(EnvName{"STORM_REQUIRE_PG"}, nullptr);
        auto&             schema = storm::test::detail::current_test_schema;
        const std::string saved  = schema;
        // Empty: DROP/CREATE SCHEMA is refused. Set: only SET search_path runs, and is refused.
        for (const char* initial : {"", "test_already_created"}) {
            schema = initial;
            EXPECT_FATAL_FAILURE(init_schema_in_aborted_transaction(), "current transaction is aborted");
            EXPECT_EQ(schema, "");
        }
        schema = saved; // the schema the other tests of this process use
    }

} // namespace
