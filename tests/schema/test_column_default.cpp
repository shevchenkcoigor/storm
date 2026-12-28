// Tests for issue #413: generalize the schema DEFAULT clause beyond bool. A
// non-nullable int/int64/double/float/string column that carries a C++ default
// member initializer must emit a SQL DEFAULT clause, so that
// `ALTER TABLE ... ADD COLUMN <x> NOT NULL DEFAULT <v>` is valid on a populated
// table (SQLite rejects `ADD COLUMN ... NOT NULL` with no default when rows
// already exist). Follow-up to #344 (which covered only bool).

#include <gtest/gtest.h>
#include <meta>

#include "test_db_helpers.h"

import storm_defaults;
import storm_db_default_connection;
import storm_db_postgresql;
import storm_db_sqlite;
import storm_model;
import storm_orm_indexes;
import storm_orm_schema;
import storm_orm_statements_select;
import std;

#include "../../shared/models/person.h" // NOSONAR cpp:S954
#include "test_fixture.h"
using storm::primary;
using storm::db::DefaultConnection;

using storm::orm::schema::Dialect;
using storm::orm::schema::SchemaStatement;

// Local model exercising every covered scalar/text default. Defined after
// `import storm;` so the storm:: annotation binds to the imported object.
struct ColumnDefaultModel {
    [[= primary]] int id{};
    int               priority{1};
    std::int64_t      big{1000000000000};
    int               neg{-5};
    double            rate{0.0};
    double            pi{3.14};
    float             ratio{2.5F};
    std::string       status{"new"};
    std::string       tricky{"O'Brien"};
};

// A model whose non-bool columns carry NO default initializer at all (not even
// `{}`) — must keep the no-DEFAULT shape. Reflection cannot distinguish `int x{};`
// from `int x = 0;`, so the "no DEFAULT" guarantee only holds for members with no
// initializer token whatsoever.
struct NoDefaultModel {
    [[= primary]] int id{};
    int               count;
    std::string       label;
};

// #1051: the DDL holds the default as a signed number. One above INT64_MAX does not fit a
// signed_storage column (it was emitted as DEFAULT -1), so the model has no schema; raw_bits stores
// the bits by contract and keeps the clause.
struct SignedStorageDefaultModel {
    [[= primary]] int                         id{};
    [[= storm::signed_storage]] std::uint64_t amount{std::numeric_limits<std::uint64_t>::max()};
};
struct SignedStorageLargestDefaultModel {
    [[= primary]] int                         id{};
    [[= storm::signed_storage]] std::uint64_t amount{std::numeric_limits<std::int64_t>::max()};
};
struct RawBitsDefaultModel {
    [[= primary]] int                   id{};
    [[= storm::raw_bits]] std::uint64_t bits{std::numeric_limits<std::uint64_t>::max()};
};
// #1103: an enum with an unsigned 64-bit underlying type follows the signed_storage rule.
enum class DefaultFlag : std::uint64_t { Largest = 0x7FFF'FFFF'FFFF'FFFF, Above = 0x8000'0000'0000'0000 };
struct EnumAboveDefaultModel {
    [[= primary]] int id{};
    DefaultFlag       flag{DefaultFlag::Above};
};
struct EnumLargestDefaultModel {
    [[= primary]] int id{};
    DefaultFlag       flag{DefaultFlag::Largest};
};
// A nullable column has no DEFAULT clause.
struct EnumOptionalDefaultModel {
    [[= primary]] int          id{};
    std::optional<DefaultFlag> flag{DefaultFlag::Above};
};
template <typename T>
concept HasSchema = requires { typename SchemaStatement<T>; };
static_assert(!HasSchema<SignedStorageDefaultModel>, "a default above INT64_MAX must be rejected");
static_assert(HasSchema<SignedStorageLargestDefaultModel>, "INT64_MAX itself fits");
static_assert(HasSchema<RawBitsDefaultModel>, "raw_bits takes any default");
static_assert(!HasSchema<EnumAboveDefaultModel>, "an enum default above INT64_MAX must be rejected");
static_assert(HasSchema<EnumLargestDefaultModel>, "INT64_MAX itself fits");
static_assert(HasSchema<EnumOptionalDefaultModel>, "no DEFAULT clause, nothing to reject");

// #730: a default longer than std::string's inline (SSO) buffer lives on the heap.
constexpr std::string_view kLongDefault = "it's a default longer than any inline string buffer";

struct LongTextDefaultModel {
    [[= primary]] int                        id{};
    int                                      before{7};
    std::string                              note{kLongDefault};
    [[= storm::max_length<100>]] std::string bounded{kLongDefault};
    std::string                              after{"new"};
};

// Members that hold heap memory but emit no DEFAULT themselves (BLOB, nullable
// text): they must not cost their neighbours the clause.
struct HeapDefaultNeighboursModel {
    [[= primary]] int          id{};
    int                        before{7};
    std::vector<std::uint8_t>  payload{1, 2, 3};
    std::optional<std::string> nickname{"a nullable default longer than the inline buffer"};
    std::string                after{"new"};
};

// ============================================================================
// SQLite dialect — integer / int64 / double / float / text DEFAULTs
// ============================================================================

TEST(ColumnDefaultSchema, SqliteIntDefault) {
    const std::string& sql = SchemaStatement<ColumnDefaultModel>::create_table_sql<Dialect::SQLite>();
    EXPECT_NE(sql.find(R"("priority" INTEGER NOT NULL DEFAULT 1)"), std::string::npos) << sql;
}

TEST(ColumnDefaultSchema, SqliteInt64Default) {
    const std::string& sql = SchemaStatement<ColumnDefaultModel>::create_table_sql<Dialect::SQLite>();
    EXPECT_NE(sql.find(R"("big" INTEGER NOT NULL DEFAULT 1000000000000)"), std::string::npos) << sql;
}

TEST(ColumnDefaultSchema, SqliteNegativeIntDefault) {
    const std::string& sql = SchemaStatement<ColumnDefaultModel>::create_table_sql<Dialect::SQLite>();
    EXPECT_NE(sql.find(R"("neg" INTEGER NOT NULL DEFAULT -5)"), std::string::npos) << sql;
}

TEST(ColumnDefaultSchema, SqliteZeroDoubleDefault) {
    const std::string& sql = SchemaStatement<ColumnDefaultModel>::create_table_sql<Dialect::SQLite>();
    EXPECT_NE(sql.find(R"("rate" REAL NOT NULL DEFAULT 0.0)"), std::string::npos) << sql;
}

TEST(ColumnDefaultSchema, SqliteDoubleDefault) {
    const std::string& sql = SchemaStatement<ColumnDefaultModel>::create_table_sql<Dialect::SQLite>();
    EXPECT_NE(sql.find(R"("pi" REAL NOT NULL DEFAULT 3.14)"), std::string::npos) << sql;
}

TEST(ColumnDefaultSchema, SqliteFloatDefault) {
    const std::string& sql = SchemaStatement<ColumnDefaultModel>::create_table_sql<Dialect::SQLite>();
    EXPECT_NE(sql.find(R"("ratio" REAL NOT NULL DEFAULT 2.5)"), std::string::npos) << sql;
}

TEST(ColumnDefaultSchema, SqliteTextDefault) {
    const std::string& sql = SchemaStatement<ColumnDefaultModel>::create_table_sql<Dialect::SQLite>();
    EXPECT_NE(sql.find(R"("status" TEXT NOT NULL DEFAULT 'new')"), std::string::npos) << sql;
}

TEST(ColumnDefaultSchema, SqliteTextDefaultEscapesQuote) {
    const std::string& sql = SchemaStatement<ColumnDefaultModel>::create_table_sql<Dialect::SQLite>();
    EXPECT_NE(sql.find(R"("tricky" TEXT NOT NULL DEFAULT 'O''Brien')"), std::string::npos) << sql;
}

// ============================================================================
// PostgreSQL dialect — same values, dialect-specific column types
// ============================================================================

TEST(ColumnDefaultSchema, PgIntDefault) {
    const std::string& sql = SchemaStatement<ColumnDefaultModel>::create_table_sql<Dialect::PostgreSQL>();
    EXPECT_NE(sql.find(R"("priority" INTEGER NOT NULL DEFAULT 1)"), std::string::npos) << sql;
}

TEST(ColumnDefaultSchema, PgDoubleDefault) {
    const std::string& sql = SchemaStatement<ColumnDefaultModel>::create_table_sql<Dialect::PostgreSQL>();
    EXPECT_NE(sql.find(R"("pi" DOUBLE PRECISION NOT NULL DEFAULT 3.14)"), std::string::npos) << sql;
}

TEST(ColumnDefaultSchema, PgTextDefaultEscapesQuote) {
    const std::string& sql = SchemaStatement<ColumnDefaultModel>::create_table_sql<Dialect::PostgreSQL>();
    EXPECT_NE(sql.find(R"("tricky" TEXT NOT NULL DEFAULT 'O''Brien')"), std::string::npos) << sql;
}

// ============================================================================
// Columns WITHOUT a default initializer keep the no-DEFAULT shape (scope guard)
// ============================================================================

TEST(ColumnDefaultSchema, SqliteNoInitializerHasNoDefault) {
    const std::string& sql       = SchemaStatement<NoDefaultModel>::create_table_sql<Dialect::SQLite>();
    const std::size_t  count_pos = sql.find(R"("count" INTEGER NOT NULL)");
    ASSERT_NE(count_pos, std::string::npos) << sql;
    EXPECT_EQ(sql.substr(count_pos, 32).find("DEFAULT"), std::string::npos) << sql.substr(count_pos, 32);
}

TEST(ColumnDefaultSchema, SqliteNoInitializerTextHasNoDefault) {
    const std::string& sql       = SchemaStatement<NoDefaultModel>::create_table_sql<Dialect::SQLite>();
    const std::size_t  label_pos = sql.find(R"("label" TEXT NOT NULL)");
    ASSERT_NE(label_pos, std::string::npos) << sql;
    EXPECT_EQ(sql.substr(label_pos, 32).find("DEFAULT"), std::string::npos) << sql.substr(label_pos, 32);
}

// ============================================================================
// The actual break: ADD COLUMN <non-bool> NOT NULL on a populated table must
// succeed because the generator now emits a DEFAULT. Runs on both backends.
// ============================================================================

template <typename ConnType> class ColumnDefaultAlterTest : public StormTestFixture<Person, ConnType> {
  public:
    // Skip Person table creation — this fixture builds its own bare table.
    auto on_setup(const std::shared_ptr<ConnType>& /*conn*/) -> void override {}
};

TYPED_TEST_SUITE(ColumnDefaultAlterTest, DatabaseTypes);

TYPED_TEST(ColumnDefaultAlterTest, AddIntNotNullColumnOnPopulatedTableSucceeds) {
    const auto& conn = DefaultConnection<TypeParam>::get();

    ASSERT_TRUE(conn->execute("CREATE TABLE t (id INTEGER PRIMARY KEY)").has_value());
    ASSERT_TRUE(conn->execute("INSERT INTO t (id) VALUES (1)").has_value());

    const std::string alter = storm::test::is_postgresql<TypeParam>()
                                      ? "ALTER TABLE t ADD COLUMN priority INTEGER NOT NULL DEFAULT 1"
                                      : "ALTER TABLE t ADD COLUMN priority INTEGER NOT NULL DEFAULT 1";

    auto result = conn->execute(alter);
    ASSERT_TRUE(result.has_value()) << "ADD COLUMN int NOT NULL DEFAULT on populated table failed: "
                                    << result.error().message();
}

TYPED_TEST(ColumnDefaultAlterTest, AddTextNotNullColumnOnPopulatedTableSucceeds) {
    const auto& conn = DefaultConnection<TypeParam>::get();

    ASSERT_TRUE(conn->execute("CREATE TABLE t2 (id INTEGER PRIMARY KEY)").has_value());
    ASSERT_TRUE(conn->execute("INSERT INTO t2 (id) VALUES (1)").has_value());

    auto result = conn->execute("ALTER TABLE t2 ADD COLUMN status TEXT NOT NULL DEFAULT 'new'");
    ASSERT_TRUE(result.has_value()) << "ADD COLUMN text NOT NULL DEFAULT on populated table failed: "
                                    << result.error().message();
}

// The DEFAULT clause tests above assert generated SQL text only. This exercises
// the same ColumnDefaultModel's CREATE TABLE through a live connection on both
// backends, so a DEFAULT value the dialect's parser actually rejects (#568 class)
// would fail here instead of shipping behind a passing text assertion.
TYPED_TEST(ColumnDefaultAlterTest, CreateTableWithDefaultsSucceeds) {
    const auto& conn   = DefaultConnection<TypeParam>::get();
    auto        result = SchemaStatement<ColumnDefaultModel>::create_table_if_not_exists(conn);
    ASSERT_TRUE(result.has_value()) << "ColumnDefaultModel DDL failed: " << result.error().message();
}

// ============================================================================
// #730: heap-allocated default member initializers
// ============================================================================

TEST(ColumnDefaultSchema, SqliteLongTextDefaultIsEmittedInFull) {
    const std::string& sql = SchemaStatement<LongTextDefaultModel>::create_table_sql<Dialect::SQLite>();
    EXPECT_TRUE(sql.contains(R"("before" INTEGER NOT NULL DEFAULT 7)")) << sql;
    EXPECT_TRUE(sql.contains(R"("note" TEXT NOT NULL DEFAULT 'it''s a default longer than any inline string buffer')"))
            << sql;
    EXPECT_TRUE(sql.contains(
            R"("bounded" TEXT NOT NULL DEFAULT 'it''s a default longer than any inline string buffer' CHECK(length("bounded") <= 100))"
    )) << sql;
    EXPECT_TRUE(sql.contains(R"("after" TEXT NOT NULL DEFAULT 'new')")) << sql;
}

TEST(ColumnDefaultSchema, PgLongTextDefaultIsEmittedInFull) {
    const std::string& sql = SchemaStatement<LongTextDefaultModel>::create_table_sql<Dialect::PostgreSQL>();
    EXPECT_TRUE(sql.contains(R"("before" INTEGER NOT NULL DEFAULT 7)")) << sql;
    EXPECT_TRUE(sql.contains(R"("note" TEXT NOT NULL DEFAULT 'it''s a default longer than any inline string buffer')"))
            << sql;
    EXPECT_TRUE(sql.contains(
            R"("bounded" VARCHAR(100) NOT NULL DEFAULT 'it''s a default longer than any inline string buffer')"
    )) << sql;
    EXPECT_TRUE(sql.contains(R"("after" TEXT NOT NULL DEFAULT 'new')")) << sql;
}

TEST(ColumnDefaultSchema, SqliteHeapMembersKeepNeighbourDefaults) {
    const std::string& sql = SchemaStatement<HeapDefaultNeighboursModel>::create_table_sql<Dialect::SQLite>();
    EXPECT_TRUE(sql.contains(R"("before" INTEGER NOT NULL DEFAULT 7)")) << sql;
    EXPECT_TRUE(sql.contains(R"("payload" BLOB,)")) << sql;
    EXPECT_TRUE(sql.contains(R"("nickname" TEXT,)")) << sql;
    EXPECT_TRUE(sql.contains(R"("after" TEXT NOT NULL DEFAULT 'new')")) << sql;
}

TEST(ColumnDefaultSchema, PgHeapMembersKeepNeighbourDefaults) {
    const std::string& sql = SchemaStatement<HeapDefaultNeighboursModel>::create_table_sql<Dialect::PostgreSQL>();
    EXPECT_TRUE(sql.contains(R"("before" INTEGER NOT NULL DEFAULT 7)")) << sql;
    EXPECT_TRUE(sql.contains(R"("payload" BYTEA,)")) << sql;
    EXPECT_TRUE(sql.contains(R"("nickname" TEXT,)")) << sql;
    EXPECT_TRUE(sql.contains(R"("after" TEXT NOT NULL DEFAULT 'new')")) << sql;
}

TYPED_TEST(ColumnDefaultAlterTest, CreateTableWithHeapMemberDefaultsSucceeds) {
    const auto& conn   = DefaultConnection<TypeParam>::get();
    auto        result = SchemaStatement<HeapDefaultNeighboursModel>::create_table_if_not_exists(conn);
    ASSERT_TRUE(result.has_value()) << result.error().message();
}

TYPED_TEST(ColumnDefaultAlterTest, RowInsertedWithoutColumnGetsLongTextDefault) {
    const auto& conn    = DefaultConnection<TypeParam>::get();
    auto        created = SchemaStatement<LongTextDefaultModel>::create_table_if_not_exists(conn);
    ASSERT_TRUE(created.has_value()) << created.error().message();
    auto inserted = conn->execute(R"(INSERT INTO "longtextdefaultmodel" ("id") VALUES (1))");
    ASSERT_TRUE(inserted.has_value()) << inserted.error().message();

    auto rows = storm::orm::statements::SelectStatement<LongTextDefaultModel, TypeParam>(conn).all().execute();
    ASSERT_TRUE(rows.has_value()) << rows.error().message();
    ASSERT_EQ(rows->size(), 1U);
    EXPECT_EQ(rows->begin()->note, kLongDefault);
    EXPECT_EQ(rows->begin()->bounded, kLongDefault);
    EXPECT_EQ(rows->begin()->before, 7);
    EXPECT_EQ(rows->begin()->after, "new");
}

TEST(ColumnDefaultSchema, Unsigned64Defaults) {
    const std::string& largest = SchemaStatement<SignedStorageLargestDefaultModel>::create_table_sql();
    EXPECT_NE(largest.find(R"("amount" INTEGER NOT NULL DEFAULT 9223372036854775807)"), std::string::npos) << largest;
    const std::string& flag = SchemaStatement<EnumLargestDefaultModel>::create_table_sql();
    EXPECT_NE(flag.find(R"("flag" INTEGER NOT NULL DEFAULT 9223372036854775807)"), std::string::npos) << flag;
    const std::string& optional = SchemaStatement<EnumOptionalDefaultModel>::create_table_sql();
    EXPECT_EQ(optional.find("DEFAULT"), std::string::npos) << optional;
    const std::string& raw = SchemaStatement<RawBitsDefaultModel>::create_table_sql();
    EXPECT_NE(raw.find(R"("bits" INTEGER NOT NULL DEFAULT -1)"), std::string::npos) << raw;
}
