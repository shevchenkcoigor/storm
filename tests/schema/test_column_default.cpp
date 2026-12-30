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

// ============================================================================
// #1094: a floating DEFAULT is the member's own value, not one cut to 6 fractional digits
// ============================================================================
namespace {

    using DoubleLimits = std::numeric_limits<double>;
    using FloatLimits  = std::numeric_limits<float>;

    struct FloatingDefaultModel {
        [[= primary]] int             id{};
        double                        tiny{2.5e-7};
        double                        negative_tiny{-2.5e-7};
        double                        third{1.0 / 3.0};
        double                        sum{0.1 + 0.2};
        double                        negative_third{-1.0 / 3.0};
        double                        seven_digits{0.1234567};
        double                        near_one{0.9999999};
        double                        below_power_of_two{0x1.fffffffffffffp-1};
        double                        above_power_of_two{0x1.0000000000001p-20};
        double                        power_of_two{0x1p-30};
        double                        below_limit{0x1.000000000000bp32}; // under 2^33, 6 digits are not enough
        double                        smallest_normal{DoubleLimits::min()};
        double                        largest_subnormal{0x0.fffffffffffffp-1022};
        double                        smallest_subnormal{DoubleLimits::denorm_min()};
        float                         float_tiny{2.5e-7F};
        float                         float_third{1.0F / 3.0F};
        float                         float_smallest_normal{FloatLimits::min()};
        float                         float_smallest_subnormal{FloatLimits::denorm_min()};
        std::chrono::duration<double> tick{2.5e-7};
        std::chrono::duration<float>  float_tick{-2.5e-7F};
    };

    // From 2^64 on, where the DEFAULT used to be a compile error.
    struct LargeFloatingDefaultModel {
        [[= primary]] int            id{};
        double                       two_to_64{0x1p64};
        double                       ten_to_20{1e20};
        double                       huge{1e300};
        double                       negative_huge{-1e300};
        double                       largest{DoubleLimits::max()};
        double                       lowest{DoubleLimits::lowest()};
        float                        float_largest{FloatLimits::max()};
        std::chrono::duration<float> float_tick{1e20F};
    };

    // Defaults whose text with 6 fractional digits already read back as the same value.
    struct UnchangedFloatingDefaultModel {
        [[= primary]] int id{};
        double            zero{0.0};
        double            half{0.5};
        double            pi{3.14};
        double            hundred{100.0};
        double            negative{-2.5};
        double            micro{0.000001};
        double            six_digits{1234567.654321};
        double            integer{1e15};
        double            above_two_to_53{0x1p60};
        double            wide_fraction{0x1.0000000000001p33};
        float             float_tenth{0.1F};
        float             float_hundred{100.1F};
    };

    // SQL has no number for them.
    template <typename T, T Value> struct FloatingDefaultOf {
        [[= primary]] int id{};
        T                 value{Value};
    };
    template <typename Rep, Rep Value> struct DurationDefaultOf {
        [[= primary]] int          id{};
        std::chrono::duration<Rep> value{Value};
    };
    static_assert(HasSchema<FloatingDefaultOf<double, DoubleLimits::max()>>);
    static_assert(!HasSchema<FloatingDefaultOf<double, DoubleLimits::infinity()>>);
    static_assert(!HasSchema<FloatingDefaultOf<double, -DoubleLimits::infinity()>>);
    static_assert(!HasSchema<FloatingDefaultOf<double, DoubleLimits::quiet_NaN()>>);
    static_assert(!HasSchema<FloatingDefaultOf<float, FloatLimits::infinity()>>);
    static_assert(!HasSchema<FloatingDefaultOf<float, FloatLimits::quiet_NaN()>>);
    static_assert(HasSchema<DurationDefaultOf<double, 2.5e-7>>);
    static_assert(!HasSchema<DurationDefaultOf<double, DoubleLimits::infinity()>>);
    static_assert(!HasSchema<DurationDefaultOf<float, FloatLimits::quiet_NaN()>>);

    // A nullable column has no DEFAULT clause, so any initializer is accepted.
    struct OptionalFloatingDefaultModel {
        [[= primary]] int     id{};
        std::optional<double> tiny{2.5e-7};
        std::optional<double> infinite{DoubleLimits::infinity()};
    };
    static_assert(HasSchema<OptionalFloatingDefaultModel>);

    // The value of every floating column.
    template <typename T> auto floating_values(const T& row) -> std::vector<double> {
        std::vector<double> values;
        const auto          add = [&values](const auto& value) {
            if constexpr (requires { value.count(); }) {
                values.push_back(value.count());
            } else if constexpr (std::is_floating_point_v<std::remove_cvref_t<decltype(value)>>) {
                values.push_back(value);
            }
        };
        const auto& [... members] = row;
        (add(members), ...);
        return values;
    }

} // namespace

template <typename ConnType> class FloatingDefaultTest : public ColumnDefaultAlterTest<ConnType> {
  public:
    // The columns a row gets when raw SQL inserts nothing but its key.
    template <typename T> static auto expect_defaults_stored(std::string_view table) -> void {
        const auto& conn    = DefaultConnection<ConnType>::get();
        const auto  created = SchemaStatement<T>::create_table_if_not_exists(conn);
        ASSERT_TRUE(created.has_value()) << created.error().message();
        std::string insert = "INSERT INTO \"";
        insert += table;
        insert += "\" (\"id\") VALUES (1)";
        const auto inserted = conn->execute(insert);
        ASSERT_TRUE(inserted.has_value()) << inserted.error().message();

        const auto rows = storm::orm::statements::SelectStatement<T, ConnType>(conn).all().execute();
        ASSERT_TRUE(rows.has_value()) << rows.error().message();
        ASSERT_EQ(rows->size(), 1U);
        EXPECT_EQ(floating_values(*rows->begin()), floating_values(T{}));
    }
};
TYPED_TEST_SUITE(FloatingDefaultTest, DatabaseTypes);

TYPED_TEST(FloatingDefaultTest, RowInsertedWithoutColumnsGetsTheExactValues) {
    this->template expect_defaults_stored<FloatingDefaultModel>("floatingdefaultmodel");
}

TYPED_TEST(FloatingDefaultTest, LargeValuesAreStoredExactly) {
    this->template expect_defaults_stored<LargeFloatingDefaultModel>("largefloatingdefaultmodel");
}

// ADD COLUMN fills the existing rows from the DEFAULT, on SQLite not through the INSERT path.
TYPED_TEST(FloatingDefaultTest, AddedColumnsGetTheExactValuesInExistingRows) {
    const auto& conn = DefaultConnection<TypeParam>::get();
    const auto& sql  = SchemaStatement<FloatingDefaultModel>::create_table_sql<
             storm::test::is_postgresql<TypeParam>() ? Dialect::PostgreSQL : Dialect::SQLite>();
    std::string_view added = sql;
    ASSERT_TRUE(conn->execute(R"(CREATE TABLE "floatingdefaultmodel" ("id" INTEGER PRIMARY KEY))").has_value());
    ASSERT_TRUE(conn->execute(R"(INSERT INTO "floatingdefaultmodel" ("id") VALUES (1))").has_value());
    added.remove_prefix(added.find(R"("tiny")"));
    added = added.substr(0, added.rfind(')'));
    for (const auto column : std::views::split(added, ',')) {
        std::string alter = R"(ALTER TABLE "floatingdefaultmodel" ADD COLUMN )";
        alter += std::string_view{column};
        const auto altered = conn->execute(alter);
        ASSERT_TRUE(altered.has_value()) << alter << ": " << altered.error().message();
    }
    const auto rows = storm::orm::statements::SelectStatement<FloatingDefaultModel, TypeParam>(conn).all().execute();
    ASSERT_TRUE(rows.has_value()) << rows.error().message();
    ASSERT_EQ(rows->size(), 1U);
    EXPECT_EQ(floating_values(*rows->begin()), floating_values(FloatingDefaultModel{}));
}

TYPED_TEST(FloatingDefaultTest, UnchangedTextGivesTheExactValues) {
    this->template expect_defaults_stored<UnchangedFloatingDefaultModel>("unchangedfloatingdefaultmodel");
}

TEST(ColumnDefaultSchema, FloatingDefaultsThatRoundTrippedKeepTheirText) {
    const std::string& sql = SchemaStatement<UnchangedFloatingDefaultModel>::create_table_sql<Dialect::SQLite>();
    EXPECT_TRUE(sql.contains(R"("zero" REAL NOT NULL DEFAULT 0.0,)")) << sql;
    EXPECT_TRUE(sql.contains(R"("half" REAL NOT NULL DEFAULT 0.5,)")) << sql;
    EXPECT_TRUE(sql.contains(R"("pi" REAL NOT NULL DEFAULT 3.14,)")) << sql;
    EXPECT_TRUE(sql.contains(R"("hundred" REAL NOT NULL DEFAULT 100.0,)")) << sql;
    EXPECT_TRUE(sql.contains(R"("negative" REAL NOT NULL DEFAULT -2.5,)")) << sql;
    EXPECT_TRUE(sql.contains(R"("micro" REAL NOT NULL DEFAULT 0.000001,)")) << sql;
    EXPECT_TRUE(sql.contains(R"("six_digits" REAL NOT NULL DEFAULT 1234567.654321,)")) << sql;
    EXPECT_TRUE(sql.contains(R"("integer" REAL NOT NULL DEFAULT 1000000000000000.0,)")) << sql;
    EXPECT_TRUE(sql.contains(R"("above_two_to_53" REAL NOT NULL DEFAULT 1152921504606846976.0,)")) << sql;
    EXPECT_TRUE(sql.contains(R"("wide_fraction" REAL NOT NULL DEFAULT 8589934592.000002,)")) << sql;
    EXPECT_TRUE(sql.contains(R"("float_tenth" REAL NOT NULL DEFAULT 0.1,)")) << sql;
    EXPECT_TRUE(sql.contains(R"("float_hundred" REAL NOT NULL DEFAULT 100.099998)")) << sql;
}

TEST(ColumnDefaultSchema, OtherFloatingDefaultsAreTheShortestExactNumber) {
    const std::string& sql = SchemaStatement<FloatingDefaultModel>::create_table_sql<Dialect::SQLite>();
    EXPECT_TRUE(sql.contains(R"("tiny" REAL NOT NULL DEFAULT 2.5e-07,)")) << sql;
    EXPECT_TRUE(sql.contains(R"("negative_tiny" REAL NOT NULL DEFAULT -2.5e-07,)")) << sql;
    EXPECT_TRUE(sql.contains(R"("third" REAL NOT NULL DEFAULT 0.3333333333333333,)")) << sql;
    EXPECT_TRUE(sql.contains(R"("sum" REAL NOT NULL DEFAULT 0.30000000000000004,)")) << sql;
    EXPECT_TRUE(sql.contains(R"("power_of_two" REAL NOT NULL DEFAULT 9.313225746154785e-10,)")) << sql;
    EXPECT_TRUE(sql.contains(R"("smallest_subnormal" REAL NOT NULL DEFAULT 5e-324,)")) << sql;
    const std::string& large = SchemaStatement<LargeFloatingDefaultModel>::create_table_sql<Dialect::SQLite>();
    EXPECT_TRUE(large.contains(R"("ten_to_20" REAL NOT NULL DEFAULT 1e+20,)")) << large;
    EXPECT_TRUE(large.contains(R"("largest" REAL NOT NULL DEFAULT 1.7976931348623157e+308,)")) << large;
}

TEST(ColumnDefaultSchema, OptionalFloatingColumnHasNoDefault) {
    const std::string& sql = SchemaStatement<OptionalFloatingDefaultModel>::create_table_sql<Dialect::SQLite>();
    EXPECT_FALSE(sql.contains("DEFAULT")) << sql;
}
