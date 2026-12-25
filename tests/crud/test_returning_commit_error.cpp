// #953: a single-row write that reads its id back through RETURNING must report a
// failed commit. SQLite commits such a write when the statement is reset, not at the
// step that produced the row, so the reset's result is the commit's result.
// SQLite only: the failure needs a second connection holding a read on one file.

#include <gtest/gtest.h>

#include <cstdint>
#include <meta>
#include <optional>
#include <sqlite3.h>
#include <string>
#include <tuple>
#include <vector>

import std;
import storm;

#include "../../shared/models/person.h" // NOSONAR cpp:S954

namespace {

    using Default = storm::db::DefaultConnection<>;

    // A reader connection and a writer QuerySet on the same file database. While the
    // reader holds its read transaction, the writer can stage a row but not commit it
    // (rollback journal); busy_timeout=0 makes that commit fail at once.
    class ReturningCommitErrorTest : public ::testing::Test {
      public:
        std::string                                    path;
        std::shared_ptr<storm::db::sqlite::Connection> reader;
        std::optional<storm::QuerySet<Person>>         writer;

        void SetUp() override {
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            path             = std::filesystem::temp_directory_path().string();
            path += "/storm_953_";
            path += std::to_string(stamp);
            path += ".db";

            ASSERT_TRUE(Default::set(path).has_value());
            reader = Default::get();
            ASSERT_TRUE(reader->execute("PRAGMA busy_timeout=0").has_value());
            ASSERT_TRUE(storm::orm::schema::SchemaStatement<Person>::create_table_if_not_exists(reader));

            ASSERT_TRUE(Default::set(path).has_value());
            ASSERT_TRUE(Default::get()->execute("PRAGMA busy_timeout=0").has_value());
            writer.emplace();
        }

        void TearDown() override {
            writer.reset();
            reader.reset();
            Default::clear();
            for (const char* suffix : {"", "-journal"}) {
                std::error_code ignored;
                std::filesystem::remove(path + suffix, ignored);
            }
        }

        auto hold_read() -> void {
            ASSERT_TRUE(reader->execute("BEGIN").has_value());
            ASSERT_TRUE(reader->execute(R"(SELECT count(*) FROM "person")").has_value());
        }

        auto release_read() -> void {
            ASSERT_TRUE(reader->execute("COMMIT").has_value());
        }

        static auto make_person(std::string_view name, int age) -> Person {
            Person person;
            person.name = name;
            person.age  = age;
            return person;
        }

        auto row_count() -> std::int64_t {
            auto count = writer->count().execute();
            return count ? *count : -1;
        }

        auto age_of(std::string_view name) -> std::optional<int> {
            auto rows = writer->where(fields::Person.name == std::string{name}).select().execute();
            if (!rows || rows->empty()) {
                return std::nullopt;
            }
            return rows->begin()->age;
        }
    };

    // Since #968 a plain insert() on SQLite has no RETURNING: it steps to DONE, so the
    // failed commit surfaces from the step itself. Kept as the regression anchor for
    // "no id for a row that was not committed" on that path.
    TEST_F(ReturningCommitErrorTest, InsertIdReportsFailedCommit) {
        const Person person = make_person("alice", 30);
        ASSERT_NO_FATAL_FAILURE(hold_read());

        auto failed = writer->insert(person).execute();
        ASSERT_FALSE(failed.has_value()) << "got id " << *failed << " for a row that was not committed";
        EXPECT_EQ(failed.error().code(), SQLITE_BUSY);
        EXPECT_TRUE(std::string_view{failed.error().message()}.contains("locked")) << failed.error().message();

        ASSERT_NO_FATAL_FAILURE(release_read());
        EXPECT_EQ(row_count(), 0);

        // Same SQL, same cached statement: the connection is usable again.
        auto retried = writer->insert(person).execute();
        ASSERT_TRUE(retried.has_value()) << retried.error().message();
        EXPECT_GT(*retried, 0);
        EXPECT_EQ(row_count(), 1);
        auto stored = writer->where(fields::Person.id == *retried).select().execute();
        ASSERT_TRUE(stored.has_value()) << stored.error().message();
        ASSERT_EQ(stored->size(), 1U);
        EXPECT_EQ(stored->begin()->name, "alice");
    }

    // #742: the guard's COMMIT is a statement the connection keeps. After SQLITE_BUSY it
    // must be reset, the transaction rolled back, and the next transaction must work.
    TEST_F(ReturningCommitErrorTest, GuardReportsFailedCommitAndConnectionStaysUsable) {
        auto conn = Default::get();
        ASSERT_NO_FATAL_FAILURE(hold_read());
        {
            auto txn = storm::begin(conn);
            ASSERT_TRUE(txn.has_value());
            ASSERT_TRUE(writer->insert(make_person("alice", 30)).execute().has_value());

            auto failed = txn->commit();
            ASSERT_FALSE(failed.has_value());
            EXPECT_EQ(failed.error().code(), SQLITE_BUSY);
            EXPECT_EQ(failed.error().message(), "database is locked");
        }
        for (sqlite3_stmt* stmt = sqlite3_next_stmt(conn->get(), nullptr); stmt != nullptr;
             stmt               = sqlite3_next_stmt(conn->get(), stmt)) {
            EXPECT_EQ(sqlite3_stmt_busy(stmt), 0) << sqlite3_sql(stmt);
        }

        ASSERT_NO_FATAL_FAILURE(release_read());
        EXPECT_EQ(row_count(), 0);

        auto retry = storm::begin(conn);
        ASSERT_TRUE(retry.has_value()) << retry.error().message();
        ASSERT_TRUE(writer->insert(make_person("alice", 30)).execute().has_value());
        ASSERT_TRUE(retry->commit().has_value());
        EXPECT_EQ(row_count(), 1);
    }

    TEST_F(ReturningCommitErrorTest, UpsertDoUpdateReportsFailedCommit) {
        ASSERT_TRUE(writer->insert(make_person("alice", 30)).execute().has_value());
        const Person changed = make_person("alice", 99);
        ASSERT_NO_FATAL_FAILURE(hold_read());

        auto failed = writer->insert(changed).on_conflict<fields::Person.name>().update<fields::Person.age>().execute();
        ASSERT_FALSE(failed.has_value()) << "got id " << *failed << " for an update that was not committed";
        EXPECT_EQ(failed.error().code(), SQLITE_BUSY);

        ASSERT_NO_FATAL_FAILURE(release_read());
        EXPECT_EQ(age_of("alice"), 30);

        auto retried =
                writer->insert(changed).on_conflict<fields::Person.name>().update<fields::Person.age>().execute();
        ASSERT_TRUE(retried.has_value());
        EXPECT_EQ(age_of("alice"), 99);
        EXPECT_EQ(row_count(), 1);
    }

    TEST_F(ReturningCommitErrorTest, UpsertDoNothingReportsFailedCommit) {
        const Person person = make_person("bob", 41);
        ASSERT_NO_FATAL_FAILURE(hold_read());

        auto failed = writer->insert(person).on_conflict<fields::Person.name>().nothing().execute();
        ASSERT_FALSE(failed.has_value()) << "reported success for a row that was not committed";
        EXPECT_EQ(failed.error().code(), SQLITE_BUSY);

        ASSERT_NO_FATAL_FAILURE(release_read());
        EXPECT_EQ(row_count(), 0);

        auto retried = writer->insert(person).on_conflict<fields::Person.name>().nothing().execute();
        ASSERT_TRUE(retried.has_value());
        EXPECT_TRUE(retried->has_value()) << "the row was inserted, so its id is returned";
        EXPECT_EQ(age_of("bob"), 41);
    }

} // namespace
