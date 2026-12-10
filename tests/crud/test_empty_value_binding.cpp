#include <gtest/gtest.h>
#include <meta>

#include "test_db_helpers.h"

import storm;
import std;

#include "test_fixture.h" // NOSONAR cpp:S954 — StormTestFixture
using storm::primary;
using storm::QuerySet;

// ============================================================================
// #881: an EMPTY value is a value, not a NULL.
//
// sqlite3_bind_blob / sqlite3_bind_text treat a NULL data pointer as SQL NULL,
// whatever the length. An empty std::vector has no storage (data() may be
// nullptr) and a default-constructed std::string_view has data() == nullptr, so
// both used to reach SQLite as NULL: a NOT NULL column rejected the write and a
// nullable one read back as std::nullopt. PostgreSQL never had the bug (its
// statement layer stores an empty, non-NULL parameter), so every case runs on
// both backends to keep the two in agreement.
// ============================================================================

// NOLINTBEGIN(readability-implicit-bool-conversion)

namespace {

    // `label` is emitted NOT NULL, so binding it as NULL fails the write. Storm
    // emits every BLOB column nullable, so a NULL `payload` is only visible by
    // asking the database (count_null_blobs), not by reading the row back.
    struct EmptyValueRec {
        [[= primary]] int                        id{};
        std::string                              label;
        std::vector<std::uint8_t>                payload;
        std::optional<std::vector<std::uint8_t>> opt_payload;
    };

} // namespace

namespace fields {
    inline constexpr auto EmptyValueRec = storm::fields_of<::EmptyValueRec>;
} // namespace fields

namespace {

    template <typename ConnType> class EmptyValueBindingTest : public StormTestFixture<EmptyValueRec, ConnType> {
      public:
        static auto select_all() -> std::vector<EmptyValueRec> {
            auto rows = QuerySet<EmptyValueRec, ConnType>().select().execute();
            if (!rows.has_value()) {
                ADD_FAILURE() << "select failed: " << rows.error().message();
                return {};
            }
            return {rows->begin(), rows->end()};
        }

        static auto expect_empty_not_null(const EmptyValueRec& got) -> void {
            EXPECT_TRUE(got.payload.empty());
            ASSERT_TRUE(got.opt_payload.has_value()) << "an empty BLOB is a value, not a NULL";
            EXPECT_TRUE(got.opt_payload->empty());
        }

        // Runs a single-value COUNT(*) query; -1 on failure.
        static auto count(std::string_view sql) -> std::int64_t {
            auto stmt = storm::db::DefaultConnection<ConnType>::get()->prepare(sql);
            if (!stmt.has_value()) {
                ADD_FAILURE() << "prepare failed: " << stmt.error().message();
                return -1;
            }
            auto row = stmt->step();
            if (!row.has_value() || !*row) {
                ADD_FAILURE() << "COUNT(*) returned no row";
                return -1;
            }
            return stmt->extract_int64(0);
        }

        static auto count_null_blobs() -> std::int64_t {
            return count(R"(SELECT COUNT(*) FROM "emptyvaluerec" WHERE "payload" IS NULL OR "opt_payload" IS NULL)");
        }

        // The table holds exactly one row, with empty (not NULL) text and blobs.
        static auto expect_single_empty_row() -> void {
            EXPECT_EQ(count_null_blobs(), 0) << "an empty BLOB was stored as NULL";
            const auto rows = select_all();
            ASSERT_EQ(rows.size(), 1U);
            EXPECT_EQ(rows.front().label, "");
            expect_empty_not_null(rows.front());
        }

        static auto empty_row(int id = 0) -> EmptyValueRec {
            return EmptyValueRec{.id = id, .label = "", .payload = {}, .opt_payload = std::vector<std::uint8_t>{}};
        }

        // Seed one row whose blobs are NOT empty, so an update has something to clear.
        static auto insert_non_empty() -> int {
            auto inserted =
                    QuerySet<EmptyValueRec, ConnType>()
                            .insert(EmptyValueRec{.payload = {1, 2}, .opt_payload = std::vector<std::uint8_t>{3}})
                            .execute();
            if (!inserted.has_value()) {
                ADD_FAILURE() << "seed insert failed: " << inserted.error().message();
                return 0;
            }
            return static_cast<int>(*inserted);
        }
    };

    TYPED_TEST_SUITE(EmptyValueBindingTest, DatabaseTypes);

    TYPED_TEST(EmptyValueBindingTest, SingleInsertRoundTripsEmptyBlob) {
        QuerySet<EmptyValueRec, TypeParam> qs;
        auto                               inserted = qs.insert(TestFixture::empty_row()).execute();
        ASSERT_TRUE(inserted.has_value()) << inserted.error().message();
        TestFixture::expect_single_empty_row();
    }

    TYPED_TEST(EmptyValueBindingTest, BatchInsertRoundTripsEmptyBlobs) {
        QuerySet<EmptyValueRec, TypeParam> qs;
        const std::vector<EmptyValueRec>   batch{
                TestFixture::empty_row(), TestFixture::empty_row(), TestFixture::empty_row()
        };
        auto inserted = qs.insert(std::span<const EmptyValueRec>(batch)).execute();
        ASSERT_TRUE(inserted.has_value()) << inserted.error().message();

        EXPECT_EQ(TestFixture::count_null_blobs(), 0) << "an empty BLOB was stored as NULL";
        const auto rows = TestFixture::select_all();
        ASSERT_EQ(rows.size(), 3U);
        for (const auto& row : rows) {
            TestFixture::expect_empty_not_null(row);
        }
    }

    TYPED_TEST(EmptyValueBindingTest, UpdateToEmptyBlobRoundTrips) {
        const int id = TestFixture::insert_non_empty();
        ASSERT_NE(id, 0);

        auto updated = QuerySet<EmptyValueRec, TypeParam>().update(TestFixture::empty_row(id)).execute();
        ASSERT_TRUE(updated.has_value()) << updated.error().message();
        TestFixture::expect_single_empty_row();
    }

    TYPED_TEST(EmptyValueBindingTest, ConditionalUpdateToEmptyBlobRoundTrips) {
        ASSERT_NE(TestFixture::insert_non_empty(), 0);

        auto updated = QuerySet<EmptyValueRec, TypeParam>()
                               .where(fields::EmptyValueRec.label == "")
                               .template update<fields::EmptyValueRec.payload, fields::EmptyValueRec.opt_payload>(
                                       TestFixture::empty_row()
                               )
                               .execute();
        ASSERT_TRUE(updated.has_value()) << updated.error().message();
        TestFixture::expect_single_empty_row();
    }

    // Non-regression only: a WHERE operand is normalised to an owning std::string
    // (non-null data), so this passed before #881's fix too. It pins that an empty
    // string_view operand keeps matching '' rather than NULL.
    TYPED_TEST(EmptyValueBindingTest, WhereEqualsEmptyStringViewMatchesEmptyText) {
        QuerySet<EmptyValueRec, TypeParam> qs;
        ASSERT_TRUE(qs.insert(EmptyValueRec{.label = "", .payload = {7}}).execute().has_value());
        ASSERT_TRUE(qs.insert(EmptyValueRec{.label = "other", .payload = {8}}).execute().has_value());

        auto rows = qs.where(fields::EmptyValueRec.label == std::string_view{}).select().execute();
        ASSERT_TRUE(rows.has_value()) << rows.error().message();
        ASSERT_EQ(rows->size(), 1U);
        EXPECT_EQ(rows->begin()->label, "");
    }

    // The statement layer itself: a null-data string_view and a (nullptr, 0) blob
    // must both bind an empty value. Bound by hand into the model's own table and
    // read back through the ORM.
    TYPED_TEST(EmptyValueBindingTest, StatementBindsNullDataAsEmptyNotNull) {
        const auto        conn = storm::db::DefaultConnection<TypeParam>::get();
        const std::string sql =
                storm::test::is_postgresql<TypeParam>()
                        ? R"(INSERT INTO "emptyvaluerec" ("label", "payload", "opt_payload") VALUES ($1, $2, $3))"
                        : R"(INSERT INTO "emptyvaluerec" ("label", "payload", "opt_payload") VALUES (?, ?, ?))";
        auto stmt = conn->prepare(sql);
        ASSERT_TRUE(stmt.has_value()) << stmt.error().message();

        ASSERT_TRUE(stmt->bind_text(1, std::string_view{}).has_value());
        ASSERT_TRUE(stmt->bind_blob(2, nullptr, 0).has_value());
        ASSERT_TRUE(stmt->bind_blob(3, nullptr, 0).has_value());
        auto executed = stmt->execute();
        ASSERT_TRUE(executed.has_value()) << executed.error().message();
        TestFixture::expect_single_empty_row();
    }

    // A hand-written NOT NULL BLOB column: the (nullptr, 0) bind must satisfy it.
    TYPED_TEST(EmptyValueBindingTest, StatementBindsNullBlobIntoNotNullColumn) {
        constexpr bool    pg   = storm::test::is_postgresql<TypeParam>();
        const auto        conn = storm::db::DefaultConnection<TypeParam>::get();
        const std::string ddl =
                pg ? R"(CREATE TABLE "nn_blob" ("b" BYTEA NOT NULL))" : R"(CREATE TABLE "nn_blob" ("b" BLOB NOT NULL))";
        ASSERT_TRUE(conn->execute(ddl).has_value());

        auto stmt = conn->prepare(
                pg ? R"(INSERT INTO "nn_blob" ("b") VALUES ($1))" : R"(INSERT INTO "nn_blob" ("b") VALUES (?))"
        );
        ASSERT_TRUE(stmt.has_value()) << stmt.error().message();
        ASSERT_TRUE(stmt->bind_blob(1, nullptr, 0).has_value());
        auto executed = stmt->execute();
        ASSERT_TRUE(executed.has_value()) << executed.error().message();
        EXPECT_EQ(TestFixture::count(R"(SELECT COUNT(*) FROM "nn_blob" WHERE length("b") = 0)"), 1);
    }

} // namespace

// NOLINTEND(readability-implicit-bool-conversion)
