// #952: a finished scalar aggregate must not keep its read transaction open.
// SQLite only: the lock is only observable between two connections on one file.

#include <gtest/gtest.h>

#include <cstdint>
#include <meta>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

import std;
import storm;

#include "../../shared/models/person.h" // NOSONAR cpp:S954

namespace {

    using Default = storm::db::DefaultConnection<>;
    using storm::orm::statements::ReturnId;

    // Two QuerySets, each on its own connection to the same file database. A
    // writer that finds the file locked fails at once instead of waiting.
    class AggregateReleasesReadTest : public ::testing::Test {
      public:
        std::string                            path;
        std::optional<storm::QuerySet<Person>> reader;
        std::optional<storm::QuerySet<Person>> writer;

        auto open(bool wal) -> void {
            const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
            path             = std::filesystem::temp_directory_path().string();
            path += "/storm_952_";
            path += std::to_string(stamp);
            path += ".db";

            ASSERT_TRUE(Default::set(path).has_value());
            if (wal) {
                ASSERT_TRUE(Default::get()->execute("PRAGMA journal_mode=WAL").has_value());
            }
            ASSERT_TRUE(Default::get()->execute("PRAGMA busy_timeout=0").has_value());
            ASSERT_TRUE(storm::orm::schema::SchemaStatement<Person>::create_table_if_not_exists(Default::get()));
            reader.emplace();

            ASSERT_TRUE(Default::set(path).has_value());
            ASSERT_TRUE(Default::get()->execute("PRAGMA busy_timeout=0").has_value());
            writer.emplace();
        }

        void TearDown() override {
            reader.reset();
            writer.reset();
            Default::clear();
            for (const char* suffix : {"", "-wal", "-shm", "-journal"}) {
                std::error_code ignored;
                std::filesystem::remove(path + suffix, ignored);
            }
        }

        static auto insert(storm::QuerySet<Person>& qs, std::string_view name, int age) -> bool {
            Person person;
            person.name = name;
            person.age  = age;
            return qs.insert<ReturnId::No>(person).execute().has_value();
        }

        // A filtered count, which has always released its read.
        auto visible_rows() -> std::int64_t {
            auto count = reader->where(fields::Person.age >= 0).count().execute();
            return count ? *count : -1;
        }
    };

    TEST_F(AggregateReleasesReadTest, OtherConnectionCanWriteAfterEveryScalarAggregate) {
        ASSERT_NO_FATAL_FAILURE(open(false));
        ASSERT_TRUE(insert(*writer, "seed", 30));

        ASSERT_TRUE(reader->count().execute().has_value());
        EXPECT_TRUE(insert(*writer, "after_count", 1));
        ASSERT_TRUE(reader->sum<fields::Person.age>().execute().has_value());
        EXPECT_TRUE(insert(*writer, "after_sum", 2));
        ASSERT_TRUE(reader->avg<fields::Person.age>().execute().has_value());
        EXPECT_TRUE(insert(*writer, "after_avg", 3));
        ASSERT_TRUE(reader->min<fields::Person.age>().execute().has_value());
        EXPECT_TRUE(insert(*writer, "after_min", 4));
        ASSERT_TRUE(reader->max<fields::Person.age>().execute().has_value());
        EXPECT_TRUE(insert(*writer, "after_max", 5));
    }

    TEST_F(AggregateReleasesReadTest, OtherConnectionCanWriteAfterCountOfEmptyTable) {
        ASSERT_NO_FATAL_FAILURE(open(false));

        auto count = reader->count().execute();
        ASSERT_TRUE(count.has_value());
        EXPECT_EQ(*count, 0);
        EXPECT_TRUE(insert(*writer, "first", 1));
    }

    TEST_F(AggregateReleasesReadTest, WalReaderSeesLaterCommitsAndCanWrite) {
        ASSERT_NO_FATAL_FAILURE(open(true));

        ASSERT_TRUE(reader->count().execute().has_value());
        ASSERT_TRUE(insert(*writer, "from_writer", 1));

        EXPECT_EQ(visible_rows(), 1);
        EXPECT_TRUE(insert(*reader, "from_reader", 2));
    }

    TEST_F(AggregateReleasesReadTest, RepeatedCountReturnsCurrentValue) {
        ASSERT_NO_FATAL_FAILURE(open(false));

        for (int expected = 0; expected < 3; ++expected) {
            auto count = reader->count().execute();
            ASSERT_TRUE(count.has_value());
            EXPECT_EQ(*count, expected);
            std::string name = "row";
            name += std::to_string(expected);
            EXPECT_TRUE(insert(*writer, name, expected));
        }
    }

} // namespace
