// #1065: a std::chrono::duration with a floating rep is stored as a floating count, in the unit of
// the column. It used to be cut to an integer on every write: 1.5s was read back as 1s.

#include <gtest/gtest.h>
#include <meta>

#include "test_db_helpers.h"

import storm;
import storm_orm_statements_base; // BaseStatement: not re-exported by `storm`
import std;

#include "test_fixture.h" // NOSONAR cpp:S954

namespace {

    using Seconds      = std::chrono::duration<double>;
    using FloatSeconds = std::chrono::duration<float>;
    using Millis       = std::chrono::duration<double, std::milli>;
    using DoubleLimits = std::numeric_limits<double>;

    struct DurationRow {
        [[= storm::primary]] int        id{};
        [[= storm::unique]] std::string name;
        Seconds                         length;
        std::optional<Seconds>          pause;
        FloatSeconds                    brief;
        std::optional<Millis>           precise;
    };

} // namespace

namespace fields {

    inline constexpr auto DurationRow = storm::fields_of<::DurationRow>;

} // namespace fields

template <typename ConnType> class DurationStorageTest : public StormTestFixture<DurationRow, ConnType> {
  public:
    using QuerySet = storm::QuerySet<DurationRow, ConnType>;

    static auto rows() -> std::vector<DurationRow> {
        return {
                {.name = "ann", .length = Seconds{1.5}, .pause = Seconds{0.25}, .brief = FloatSeconds{0.1F}},
                {.name = "bob", .length = Seconds{1.75}, .pause = std::nullopt, .brief = FloatSeconds{0.5F}},
                {.name    = "cid",
                 .length  = Seconds{-2.5},
                 .pause   = Seconds{-0.5},
                 .brief   = FloatSeconds{2.5F},
                 .precise = Millis{0.125}},
        };
    }

    static auto insert_rows() -> void {
        const auto inserted = QuerySet{}.insert(rows()).execute();
        ASSERT_TRUE(inserted.has_value()) << inserted.error().message();
    }

    static auto load(std::string_view name) -> DurationRow {
        const auto found = QuerySet{}.where(fields::DurationRow.name == name).select().execute();
        EXPECT_TRUE(found.has_value()) << found.error().message();
        if (!found.has_value() || found.value().size() != 1U) {
            ADD_FAILURE() << "expected one row named " << name;
            return {};
        }
        return *found.value().begin();
    }

    static auto names(auto expr) -> std::vector<std::string> {
        const auto found = QuerySet{}.where(expr).select().execute();
        EXPECT_TRUE(found.has_value()) << found.error().message();
        std::vector<std::string> result;
        if (found.has_value()) {
            for (const auto& row : found.value()) {
                result.push_back(row.name);
            }
        }
        std::ranges::sort(result);
        return result;
    }
};

TYPED_TEST_SUITE(DurationStorageTest, DatabaseTypes);

using DurationNames = std::vector<std::string>;

// ── Column types ───────────────────────────────────────────────────────────────────────────────
using storm::orm::schema::Dialect;

TEST(DurationColumnTypeTest, SqliteStoresAFloatingRepAsReal) {
    const std::string& sql = SchemaStatement<DurationRow>::create_table_sql<Dialect::SQLite>();
    EXPECT_TRUE(sql.contains(R"("length" REAL NOT NULL)")) << sql;
    EXPECT_TRUE(sql.contains(R"("pause" REAL,)")) << sql;
    EXPECT_TRUE(sql.contains(R"("brief" REAL NOT NULL)")) << sql;
}

TEST(DurationColumnTypeTest, PostgresqlUsesTheColumnTypeOfTheRep) {
    const std::string& sql = SchemaStatement<DurationRow>::create_table_sql<Dialect::PostgreSQL>();
    EXPECT_TRUE(sql.contains(R"("length" DOUBLE PRECISION NOT NULL)")) << sql;
    EXPECT_TRUE(sql.contains(R"("pause" DOUBLE PRECISION,)")) << sql;
    EXPECT_TRUE(sql.contains(R"("brief" REAL NOT NULL)")) << sql;
}

// ── Every write keeps the fraction ─────────────────────────────────────────────────────────────
TYPED_TEST(DurationStorageTest, SingleInsertKeepsTheFraction) {
    const auto rows = this->rows();
    for (const auto& row : rows) {
        const auto inserted = typename TestFixture::QuerySet{}.insert(row).execute();
        ASSERT_TRUE(inserted.has_value()) << inserted.error().message();
    }
    for (const auto& row : rows) {
        const auto stored = this->load(row.name);
        EXPECT_EQ(stored.length, row.length);
        EXPECT_EQ(stored.pause, row.pause);
        EXPECT_EQ(stored.brief, row.brief);
        EXPECT_EQ(stored.precise, row.precise);
    }
}

// 400 rows of 5 columns do not fit one statement of 999 parameters.
TYPED_TEST(DurationStorageTest, ChunkedInsertKeepsTheFraction) {
    std::vector<DurationRow> rows;
    for (int i = 0; i < 400; ++i) {
        rows.push_back({.name = storm::test::numbered("row", i), .length = Seconds{i + 0.5}});
    }
    const auto inserted = typename TestFixture::QuerySet{}.insert(rows).execute();
    ASSERT_TRUE(inserted.has_value()) << inserted.error().message();
    EXPECT_EQ(this->load("row0").length, Seconds{0.5});
    EXPECT_EQ(this->load("row399").length, Seconds{399.5});
}

TYPED_TEST(DurationStorageTest, UpdateKeepsTheFraction) {
    this->insert_rows();
    auto ann   = this->load("ann");
    ann.length = Seconds{3.25};
    ann.pause  = Seconds{4.5};
    auto bob   = this->load("bob");
    bob.length = Seconds{5.75};

    typename TestFixture::QuerySet qs;
    ASSERT_TRUE(qs.update(ann).execute().has_value());
    ASSERT_TRUE(qs.update(std::vector{bob}).execute().has_value());
    EXPECT_EQ(this->load("ann").length, Seconds{3.25});
    EXPECT_EQ(this->load("ann").pause, Seconds{4.5});
    EXPECT_EQ(this->load("bob").length, Seconds{5.75});
}

TYPED_TEST(DurationStorageTest, ConditionalUpdateKeepsTheFraction) {
    this->insert_rows();
    const auto updated = typename TestFixture::QuerySet{}
                                 .where(fields::DurationRow.length > Seconds{1.6})
                                 .template update<fields::DurationRow.length, fields::DurationRow.pause>(
                                         DurationRow{.length = Seconds{0.75}, .pause = Seconds{0.125}}
                                 )
                                 .execute();
    ASSERT_TRUE(updated.has_value()) << updated.error().message();
    EXPECT_EQ(this->load("bob").length, Seconds{0.75});
    EXPECT_EQ(this->load("bob").pause, Seconds{0.125});
    EXPECT_EQ(this->load("ann").length, Seconds{1.5}) << "1.5 is not above 1.6";
}

TYPED_TEST(DurationStorageTest, UpsertKeepsTheFraction) {
    this->insert_rows();
    const DurationRow row{.name = "ann", .length = Seconds{8.5}};
    const auto        upserted = typename TestFixture::QuerySet{}
                                  .insert(row)
                                  .template on_conflict<fields::DurationRow.name>()
                                  .template update<fields::DurationRow.length>()
                                  .execute();
    ASSERT_TRUE(upserted.has_value()) << upserted.error().message();
    EXPECT_EQ(this->load("ann").length, Seconds{8.5});
}

// ── Readers of one column ──────────────────────────────────────────────────────────────────────
TYPED_TEST(DurationStorageTest, ValuesDistinctAndGroupByReadTheFraction) {
    this->insert_rows();
    typename TestFixture::QuerySet qs;

    const auto values =
            qs.template order_by<fields::DurationRow.length>().template values<fields::DurationRow.length>().execute();
    ASSERT_TRUE(values.has_value()) << values.error().message();
    EXPECT_TRUE(std::ranges::equal(values.value(), std::vector{Seconds{-2.5}, Seconds{1.5}, Seconds{1.75}}));

    const auto distinct = qs.template distinct<fields::DurationRow.length>().execute();
    ASSERT_TRUE(distinct.has_value()) << distinct.error().message();
    EXPECT_EQ(distinct.value().size(), 3U);
    EXPECT_TRUE(std::ranges::contains(distinct.value(), Seconds{1.75}));

    const auto groups = qs.template group_by<fields::DurationRow.length>()
                                .having(fields::DurationRow.length > Seconds{1.6})
                                .count()
                                .execute();
    ASSERT_TRUE(groups.has_value()) << groups.error().message();
    ASSERT_EQ(groups.value().size(), 1U);
    EXPECT_EQ(std::get<0>(*groups.value().begin()), Seconds{1.75});
}

// ── where() compares the floating count ────────────────────────────────────────────────────────
TYPED_TEST(DurationStorageTest, WhereComparesTheFraction) {
    using namespace std::chrono_literals;
    this->insert_rows();
    const auto length = fields::DurationRow.length;
    EXPECT_EQ(this->names(length == Seconds{1.5}), (DurationNames{"ann"}));
    EXPECT_EQ(this->names(length == 1500ms), (DurationNames{"ann"}));
    EXPECT_EQ(this->names(length == 1s), DurationNames{});
    EXPECT_EQ(this->names(length != Seconds{1.5}), (DurationNames{"bob", "cid"}));
    EXPECT_EQ(this->names(length > Seconds{1.5}), (DurationNames{"bob"}));
    EXPECT_EQ(this->names(length >= Seconds{1.5}), (DurationNames{"ann", "bob"}));
    EXPECT_EQ(this->names(length < Seconds{1.5}), (DurationNames{"cid"}));
    EXPECT_EQ(this->names(length <= Seconds{1.5}), (DurationNames{"ann", "cid"}));
    EXPECT_EQ(this->names(length.between(1600ms, 1800ms)), (DurationNames{"bob"}));
}

TYPED_TEST(DurationStorageTest, WhereOnAnOptionalColumnComparesTheFraction) {
    using namespace std::chrono_literals;
    this->insert_rows();
    EXPECT_EQ(this->names(fields::DurationRow.pause == 250ms), (DurationNames{"ann"}));
    EXPECT_EQ(this->names(fields::DurationRow.pause < 0s), (DurationNames{"cid"}));
    EXPECT_EQ(this->names(fields::DurationRow.pause == std::nullopt), (DurationNames{"bob"}));
    EXPECT_EQ(this->names(fields::DurationRow.precise == 125us), (DurationNames{"cid"}));
}

// 0.1F and 0.1 are different numbers: an integer operand is converted to the rep of the column, as
// chrono compares the two.
TYPED_TEST(DurationStorageTest, WhereOnAFloatColumnConvertsAnIntegerOperandToFloat) {
    using namespace std::chrono_literals;
    this->insert_rows();
    EXPECT_EQ(this->names(fields::DurationRow.brief == FloatSeconds{0.1F}), (DurationNames{"ann"}));
    EXPECT_EQ(this->names(fields::DurationRow.brief == 100ms), (DurationNames{"ann"}));
    EXPECT_EQ(this->names(fields::DurationRow.brief > 1s), (DurationNames{"cid"}));
}

// ── Values that have no int64_t count ──────────────────────────────────────────────────────────
TYPED_TEST(DurationStorageTest, CountsOutsideInt64AreStored) {
    const std::vector<DurationRow> rows = {
            {.name = "huge", .length = Seconds{1e300}},
            {.name = "inf", .length = Seconds{DoubleLimits::infinity()}},
            {.name = "minus_inf", .length = Seconds{-DoubleLimits::infinity()}},
    };
    const auto inserted = typename TestFixture::QuerySet{}.insert(rows).execute();
    ASSERT_TRUE(inserted.has_value()) << inserted.error().message();
    for (const auto& row : rows) {
        EXPECT_EQ(this->load(row.name).length, row.length);
    }
    EXPECT_EQ(this->names(fields::DurationRow.length >= Seconds{1e300}), (DurationNames{"huge", "inf"}));
    EXPECT_EQ(this->names(fields::DurationRow.length < std::chrono::seconds::min()), (DurationNames{"minus_inf"}));
}

// NaN behaves as in a double column: SQLite has no NaN and binds NULL, PostgreSQL stores it.
TYPED_TEST(DurationStorageTest, NanIsNullOnSqliteAndStoredOnPostgresql) {
    const Seconds     nan{DoubleLimits::quiet_NaN()};
    const DurationRow in_optional{.name = "optional", .length = Seconds{1.0}, .pause = nan};
    const DurationRow in_required{.name = "required", .length = nan};

    ASSERT_TRUE(typename TestFixture::QuerySet{}.insert(in_optional).execute().has_value());
    const auto pause = this->load("optional").pause;
    if constexpr (storm::test::is_postgresql<TypeParam>()) {
        ASSERT_TRUE(pause.has_value());
        EXPECT_TRUE(std::isnan(pause->count()));
        ASSERT_TRUE(typename TestFixture::QuerySet{}.insert(in_required).execute().has_value());
        EXPECT_TRUE(std::isnan(this->load("required").length.count()));
        EXPECT_EQ(this->names(fields::DurationRow.length == nan), (DurationNames{"required"}));
    } else {
        EXPECT_FALSE(pause.has_value());
        EXPECT_FALSE(typename TestFixture::QuerySet{}.insert(in_required).execute().has_value()) << "NOT NULL";
        EXPECT_EQ(this->names(fields::DurationRow.length == nan), DurationNames{});
        EXPECT_EQ(this->names(fields::DurationRow.length != nan), DurationNames{}) << "a comparison with NULL";
    }
}

// ── DEFAULT clause ─────────────────────────────────────────────────────────────────────────────
// A model whose members are all constexpr gets DEFAULT clauses, and a duration member in one used
// to be a compile error whatever its rep.
namespace {

    struct DurationDefaults {
        [[= storm::primary]] int  id{};
        Seconds                   length{1.5};
        std::chrono::milliseconds elapsed{-90};
    };

    // The reps that would need an unchecked cast on INSERT or UPDATE: no statement accepts them.
    template <typename Rep> struct DurationRepModel {
        [[= storm::primary]] int   id{};
        std::chrono::duration<Rep> length;
    };
    template <typename T>
    concept StatementAccepts = requires { typename storm::orm::statements::BaseStatement<T>; };
    static_assert(StatementAccepts<DurationRepModel<double>>);
    static_assert(!StatementAccepts<DurationRepModel<long double>>);
    static_assert(!StatementAccepts<DurationRepModel<std::uint64_t>>);

} // namespace

template <typename ConnType> class DurationDefaultTest : public StormTestFixture<DurationDefaults, ConnType> {};
TYPED_TEST_SUITE(DurationDefaultTest, DatabaseTypes);

TYPED_TEST(DurationDefaultTest, ColumnDefaultIsTheCount) {
    const std::string& sql = SchemaStatement<DurationDefaults>::create_table_sql<Dialect::PostgreSQL>();
    EXPECT_TRUE(sql.contains(R"("length" DOUBLE PRECISION NOT NULL DEFAULT 1.5)")) << sql;
    EXPECT_TRUE(sql.contains(R"("elapsed" BIGINT NOT NULL DEFAULT -90)")) << sql;

    const auto conn = storm::db::DefaultConnection<TypeParam>::get();
    ASSERT_TRUE(conn->execute(R"(INSERT INTO "durationdefaults" ("id") VALUES (1))").has_value());
    const auto rows = storm::QuerySet<DurationDefaults, TypeParam>{}.select().execute();
    ASSERT_TRUE(rows.has_value()) << rows.error().message();
    ASSERT_EQ(rows.value().size(), 1U);
    EXPECT_EQ(rows.value().begin()->length, Seconds{1.5});
    EXPECT_EQ(rows.value().begin()->elapsed, std::chrono::milliseconds{-90});
}
