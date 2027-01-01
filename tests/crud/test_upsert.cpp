#include <gtest/gtest.h>
#include <meta>
#include "test_db_helpers.h"
#include <sqlite3.h>

import storm;
import storm_orm_statements_upsert_grammar; // UpsertGrammar / ConflictTargetUnique / UpsertSettable — not re-exported by `storm`
import std;

#include "../../shared/models/person.h" // NOSONAR cpp:S954
#include "test_fixture.h"
#include "test_seed_helpers.h"
using storm::auto_update;
using storm::field_specs_for;
using storm::primary;
using storm::QuerySet;
using storm::UUID;
using storm::orm::statements::ConflictTargetUnique;
using storm::orm::statements::ReturnId;
using storm::orm::statements::UpsertSettable;

struct CompositeUpsertRecord {
    [[= primary]] int id{};
    std::string       name;
    std::string       department;
    int               age{};
};

// fields:: selector proxies (#518).
namespace fields {

    inline constexpr auto CompositeUpsertRecord = storm::fields_of<::CompositeUpsertRecord>;

} // namespace fields

template <> struct storm::Indexes<CompositeUpsertRecord> {
    using type = std::tuple<storm::UniqueIndex<^^CompositeUpsertRecord::name, ^^CompositeUpsertRecord::department>>;
};

struct TimestampedUpsertRecord {
    [[= primary]] int                                              id{};
    [[= storm::unique]] std::string                                name;
    [[= storm::auto_create]] std::chrono::system_clock::time_point created_at{};
    [[= auto_update]] std::chrono::system_clock::time_point        updated_at{};
};

// fields:: selector proxies (#518).
namespace fields {
    inline constexpr auto TimestampedUpsertRecord = storm::fields_of<::TimestampedUpsertRecord>;
} // namespace fields

// The UUID-PK mirror of TimestampedUpsertRecord. A UUID key is caller data, so it
// occupies a VALUES placeholder like any other column (#565) — which moves where the
// DO UPDATE auto_update tail starts binding. Any count that re-derives the placeholder
// total arithmetically instead of sharing the iterator that WRITES the placeholders
// goes stale here, binding now() over the last VALUES parameter and leaving the tail
// one unbound: PG rejects it, SQLite silently writes updated_at = NULL.
// No auto_create field: only the auto_update TAIL drives the offset under test, and
// the extra column would merely pad the VALUES list.
struct UuidTimestampedUpsertRecord {
    [[= primary]] UUID                                      id{};
    [[= storm::unique]] std::string                         label;
    [[= auto_update]] std::chrono::system_clock::time_point updated_at{};
};

// fields:: selector proxies (#518).
namespace fields {
    inline constexpr auto UuidTimestampedUpsertRecord = storm::fields_of<::UuidTimestampedUpsertRecord>;
} // namespace fields

struct UniqueOwnerRecord {
    [[= primary]] int                           id{};
    [[= storm::unique]][[= storm::fk<>]] Person owner;
    std::string                                 label;
};

// #898 — the nullable twin: UNIQUE allows any number of NULLs on both backends.
struct NullableUniqueOwnerRecord {
    [[= primary]] int                                          id{};
    [[= storm::unique]][[= storm::fk<>]] std::optional<Person> owner;
    std::string                                                label;
};

// fields:: selector proxies (#518).
namespace fields {
    inline constexpr auto UniqueOwnerRecord         = storm::fields_of<::UniqueOwnerRecord>;
    inline constexpr auto NullableUniqueOwnerRecord = storm::fields_of<::NullableUniqueOwnerRecord>;
} // namespace fields

namespace {
    using storm::orm::statements::UpsertGrammar;
}

// Grammar emits a single-column conflict target via the FK-aware writer.
TEST(UpsertGrammarTest, ConflictTargetSingleColumn) {
    constexpr auto    target = UpsertGrammar<Person>::build_conflict_target<^^Person::name>();
    const std::string s(target);
    EXPECT_EQ(s, R"(("name"))");
}

// Grammar emits col=excluded.col for each listed SET column.
TEST(UpsertGrammarTest, ExcludedSetClauseMultipleColumns) {
    constexpr auto    set = UpsertGrammar<Person>::build_excluded_set_clause<^^Person::age, ^^Person::salary>();
    const std::string s(set);
    EXPECT_EQ(s, R"("age"=excluded."age", "salary"=excluded."salary")");
}

TEST(UpsertGrammarTest, ForeignKeyColumnsUseIdSuffix) {
    constexpr auto target = UpsertGrammar<UniqueOwnerRecord>::build_conflict_target<^^UniqueOwnerRecord::owner>();
    constexpr auto set    = UpsertGrammar<UniqueOwnerRecord>::build_excluded_set_clause<^^UniqueOwnerRecord::owner>();
    EXPECT_EQ(std::string(target), R"(("owner_id"))");
    EXPECT_EQ(std::string(set), R"("owner_id"=excluded."owner_id")");
}

// Full DO NOTHING statement for Person conflicting on name.
TEST(UpsertGrammarTest, FullSqlDoNothing) {
    const std::string& sql = UpsertGrammar<Person>::nothing_sql<^^Person::name>();
    EXPECT_TRUE(sql.starts_with(R"(INSERT INTO "person" )")) << sql;
    EXPECT_NE(sql.find(R"(ON CONFLICT ("name") DO NOTHING)"), std::string::npos) << sql;
    EXPECT_TRUE(sql.ends_with(R"(RETURNING "id")")) << sql;
}

// Full DO UPDATE statement, conflict on name, set age.
TEST(UpsertGrammarTest, FullSqlDoUpdate) {
    const std::string sql = UpsertGrammar<Person>::update_sql<^^Person::name>(
            UpsertGrammar<Person>::build_excluded_set_clause<^^Person::age>()
    );
    EXPECT_NE(sql.find(R"(ON CONFLICT ("name") DO UPDATE SET "age"=excluded."age")"), std::string::npos) << sql;
    EXPECT_TRUE(sql.ends_with(R"(RETURNING "id")")) << sql;
}

// Positive: a single unique field IS a valid conflict target.
static_assert(ConflictTargetUnique<Person, ^^Person::name>);
// Positive: the UniqueIndex<name, department> column set IS valid.
static_assert(ConflictTargetUnique<Person, ^^Person::name, ^^Person::department>);
// Negative: a non-unique column is NOT a valid conflict target.
static_assert(!ConflictTargetUnique<Person, ^^Person::age>);
// Negative: inserts omit the PK, so it cannot be a conflict target.
static_assert(!ConflictTargetUnique<Person, ^^Person::id>);
// Negative: the PK is NOT settable.
static_assert(!UpsertSettable<Person, ^^Person::id>);
// Positive: a normal column IS settable.
static_assert(UpsertSettable<Person, ^^Person::age>);
// Negative: an empty SET list would emit "DO UPDATE SET " (#902).
static_assert(!UpsertSettable<Person>);

TEST(UpsertGrammarTest, ConstraintsCompile) {
    SUCCEED();
}

template <typename ConnType> class UpsertTest : public StormTestFixture<Person, ConnType> {};
TYPED_TEST_SUITE(UpsertTest, DatabaseTypes);

template <typename ConnType> class CompositeUpsertTest : public StormTestFixture<CompositeUpsertRecord, ConnType> {};
TYPED_TEST_SUITE(CompositeUpsertTest, DatabaseTypes);

// Seeds the initial "Zed" row via the DO NOTHING proxy and returns its id.
// Used by DoNothingSkipsOnConflict so it only adds its own conflicting insert.
template <typename ConnType> auto seed_zed(QuerySet<Person, ConnType>& qs) -> std::int64_t {
    Person const first{.name = "Zed", .age = 1, .department = "X"};
    auto         first_id = qs.insert(first).template on_conflict<fields::Person.name>().nothing().execute();
    EXPECT_TRUE(first_id.has_value());
    EXPECT_TRUE(first_id.value().has_value());
    return first_id.value().value();
}

template <typename ConnType> constexpr bool on_conflict_is_rvalue_only() {
    using Proxy = decltype(std::declval<storm::QuerySet<Person, ConnType>&>().insert(std::declval<const Person&>()));
    return !requires(Proxy& p) { p.template on_conflict<fields::Person.name>(); }&&
        requires(Proxy && p)
    {
        std::move(p).template on_conflict<fields::Person.name>();
    };
}

static_assert(on_conflict_is_rvalue_only<storm::db::sqlite::Connection>());

// update<>() with no member is refused (#902), with or without an auto_update field; nothing() is the no-op.
template <typename Model, auto Target> constexpr bool on_conflict_refuses_empty_update() {
    using Proxy = decltype(std::declval<storm::QuerySet<Model>&>()
                                   .insert(std::declval<const Model&>())
                                   .template on_conflict<Target>());
    return !requires(Proxy&& p) { std::move(p).template update<>(); }&&
        requires(Proxy && p)
    {
        std::move(p).nothing();
    };
}

static_assert(on_conflict_refuses_empty_update<Person, fields::Person.name>());
static_assert(on_conflict_refuses_empty_update<TimestampedUpsertRecord, fields::TimestampedUpsertRecord.name>());

// DO NOTHING via the fluent proxy: first insert lands, the conflicting second
// insert is skipped (no row touched), leaving the original row untouched.
TYPED_TEST(UpsertTest, DoNothingSkipsOnConflict) {
    QuerySet<Person, TypeParam> qs;
    seed_zed(qs);

    Person const conflicting{.name = "Zed", .age = 99, .department = "Y"};
    auto         second = qs.insert(conflicting).template on_conflict<fields::Person.name>().nothing().execute();
    ASSERT_TRUE(second.has_value());
    EXPECT_FALSE(second.value().has_value()); // skipped — no row touched

    auto rows = qs.where(fields::Person.name == "Zed").select().execute();
    ASSERT_TRUE(rows.has_value());
    ASSERT_EQ(rows.value().size(), 1U);
    EXPECT_EQ(rows.value().begin()->age, 1); // untouched by the conflicting insert
}

// .sql() golden — DO NOTHING shape via the fluent proxy.
TYPED_TEST(UpsertTest, SqlGoldenNothing) {
    QuerySet<Person, TypeParam> qs;
    Person const                row{.name = "Q", .age = 1, .department = "X"};
    const std::string           sql = qs.insert(row).template on_conflict<fields::Person.name>().nothing().sql();
    EXPECT_NE(sql.find(R"(ON CONFLICT ("name") DO NOTHING)"), std::string::npos) << sql;
}

// Composite conflict target via UniqueIndex<name, department>.
TYPED_TEST(CompositeUpsertTest, CompositeConflictTarget) {
    QuerySet<CompositeUpsertRecord, TypeParam> qs;
    CompositeUpsertRecord const                rec{.name = "Cara", .department = "Eng", .age = 20};
    auto                                       first = qs.insert(rec)
                         .template on_conflict<
                                 fields::CompositeUpsertRecord.name,
                                 fields::CompositeUpsertRecord.department>()
                         .template update<fields::CompositeUpsertRecord.age>()
                         .execute();
    ASSERT_TRUE(first.has_value()) << first.error().message();
    CompositeUpsertRecord const upd{.name = "Cara", .department = "Eng", .age = 21};
    auto                        second = qs.insert(upd)
                          .template on_conflict<
                                  fields::CompositeUpsertRecord.name,
                                  fields::CompositeUpsertRecord.department>()
                          .template update<fields::CompositeUpsertRecord.age>()
                          .execute();
    ASSERT_TRUE(second.has_value()) << second.error().message();
    EXPECT_EQ(second.value(), first.value());

    // The composite (name, department) target collided: one row remains, carrying the new age.
    auto rows = qs.select().execute();
    ASSERT_TRUE(rows.has_value()) << rows.error().message();
    ASSERT_EQ(rows->size(), 1U);
    EXPECT_EQ(rows->begin()->age, 21);
}

// DO UPDATE with multiple SET columns.
TYPED_TEST(UpsertTest, DoUpdateMultipleColumns) {
    QuerySet<Person, TypeParam> qs;
    Person const                rec{.name = "Dan", .age = 10, .salary = 100.0, .department = "Eng"};
    auto                        first = qs.insert(rec)
                         .template on_conflict<fields::Person.name>()
                         .template update<fields::Person.age, fields::Person.salary>()
                         .execute();
    ASSERT_TRUE(first.has_value()) << first.error().message();
    Person const upd{.name = "Dan", .age = 11, .salary = 200.0, .department = "Eng"};
    auto         r = qs.insert(upd)
                     .template on_conflict<fields::Person.name>()
                     .template update<fields::Person.age, fields::Person.salary>()
                     .execute();
    ASSERT_TRUE(r.has_value()) << r.error().message();
    EXPECT_EQ(r.value(), first.value());
    auto row = qs.where(fields::Person.name == std::string("Dan")).select().execute();
    ASSERT_TRUE(row.has_value());
    EXPECT_EQ(row.value().begin()->age, 11);
    EXPECT_DOUBLE_EQ(row.value().begin()->salary, 200.0);
}

// to_sql() inlines the bound params (debug helper).
TYPED_TEST(UpsertTest, ToSqlInlinesParams) {
    QuerySet<Person, TypeParam> qs;
    Person const                rec{.name = "Eve", .age = 5, .department = "X"};
    auto                        r = qs.insert(rec).template on_conflict<fields::Person.name>().nothing().to_sql();
    ASSERT_TRUE(r.has_value());
    EXPECT_NE(r.value().find(R"(ON CONFLICT ("name") DO NOTHING)"), std::string::npos) << r.value();
    // The bound text values are rendered inline (name and department of the record), not as `?` / `$n`.
    EXPECT_NE(r.value().find("'Eve'"), std::string::npos) << r.value();
    EXPECT_NE(r.value().find("'X'"), std::string::npos) << r.value();
}

// auto_update (#209) is re-stamped on a DO UPDATE upsert. The unique name
// forces the second insert to hit the existing row; the auto_update updated_at
// column is bound now() afresh, so the stored value advances. Timestamps are
// bind-time-only (no write-back), so re-SELECT to read.
template <typename ConnType> class UpsertTimestampTest : public StormTestFixture<TimestampedUpsertRecord, ConnType> {};
TYPED_TEST_SUITE(UpsertTimestampTest, DatabaseTypes);

TYPED_TEST(UpsertTimestampTest, DoUpdateRefreshesAutoUpdateTimestamp) {
    QuerySet<TimestampedUpsertRecord, TypeParam> qs;
    const auto started = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());

    TimestampedUpsertRecord const seed{.name = "record"};
    auto                          inserted = qs.insert(seed)
                            .template on_conflict<fields::TimestampedUpsertRecord.name>()
                            .template update<fields::TimestampedUpsertRecord.name>()
                            .execute();
    ASSERT_TRUE(inserted.has_value());

    // Backdate the row: the stored format has 1s resolution (tp_to_string), so two
    // stamps taken back to back would be equal and falsely fail the advance check.
    ASSERT_TRUE(
            DefaultConnection<TypeParam>::get()
                    ->execute(R"(UPDATE "timestampedupsertrecord" SET "updated_at" = '2000-01-01 00:00:00')")
                    .has_value()
    );

    auto before = qs.where(fields::TimestampedUpsertRecord.name == "record").select().execute();
    ASSERT_TRUE(before.has_value());
    ASSERT_EQ(before.value().size(), 1U);
    const auto first_stamp = before.value().begin()->updated_at;

    TimestampedUpsertRecord const conflicting{.name = "record"};
    auto                          updated = qs.insert(conflicting)
                           .template on_conflict<fields::TimestampedUpsertRecord.name>()
                           .template update<fields::TimestampedUpsertRecord.name>()
                           .execute();
    ASSERT_TRUE(updated.has_value());

    auto after = qs.where(fields::TimestampedUpsertRecord.name == "record").select().execute();
    ASSERT_TRUE(after.has_value());
    ASSERT_EQ(after.value().size(), 1U);
    EXPECT_GT(after.value().begin()->updated_at, first_stamp); // updated_at advanced
    EXPECT_GE(after.value().begin()->updated_at, started);     // ... to now(), not just past the backdated value
}

// .sql() golden — the auto_update tail inside the FULL assembled statement (#542).
// The clause is asserted in isolation by AutoUpdateSetTail in test_composite_pk_sql.cpp;
// this pins that it lands correctly in the complete INSERT ... ON CONFLICT text.
TYPED_TEST(UpsertTimestampTest, AutoUpdateTailInFullUpsertSql) {
    QuerySet<TimestampedUpsertRecord, TypeParam> qs;
    TimestampedUpsertRecord const                row{.name = "record"};
    const std::string                            sql = qs.insert(row)
                                    .template on_conflict<fields::TimestampedUpsertRecord.name>()
                                    .template update<fields::TimestampedUpsertRecord.name>()
                                    .sql();
    EXPECT_NE(sql.find(R"(DO UPDATE SET "name"=excluded."name", "updated_at"=?)"), std::string::npos) << sql;
}

// updated_at listed next to another SET column (#937): assigned once, from excluded (which INSERT
// stamped now()), so the caller's value is ignored here too.
TYPED_TEST(UpsertTimestampTest, ListedAutoUpdateIsStampedOnce) {
    using namespace std::chrono;
    const auto                                   started = floor<seconds>(system_clock::now());
    QuerySet<TimestampedUpsertRecord, TypeParam> qs;
    ASSERT_TRUE(qs.insert(TimestampedUpsertRecord{.name = "listed"}).execute().has_value());
    // INSERT stamps now() too, so without this an unwritten column would look right.
    ASSERT_TRUE(
            DefaultConnection<TypeParam>::get()
                    ->execute(R"(UPDATE "timestampedupsertrecord" SET "updated_at" = '2000-01-01 00:00:00')")
                    .has_value()
    );

    const TimestampedUpsertRecord row{.name = "listed", .updated_at = sys_days{2001y / January / 1}};
    auto                          upsert = qs.insert(row)
                          .template on_conflict<fields::TimestampedUpsertRecord.name>()
                          .template update<
                                  fields::TimestampedUpsertRecord.name,
                                  fields::TimestampedUpsertRecord.updated_at>();
    const std::string sql = upsert.sql();
    EXPECT_TRUE(
            sql.contains(R"(DO UPDATE SET "name"=excluded."name", "updated_at"=excluded."updated_at" RETURNING "id")")
    ) << sql;

    const auto upserted = upsert.execute();
    ASSERT_TRUE(upserted.has_value()) << upserted.error().message();
    const auto rows = qs.select().execute();
    ASSERT_TRUE(rows.has_value()) << rows.error().message();
    ASSERT_EQ(rows->size(), 1U);
    EXPECT_GE(rows->begin()->updated_at, started) << "the caller's value (or the old one) was stored";
}

// A UUID PK occupies a VALUES placeholder (#565), so the DO UPDATE auto_update tail
// starts one slot later than on an int-PK model. The failure is asymmetric and neither
// half is a thrown error: PG rejects the unbound trailing parameter, while SQLite binds
// it NULL and silently writes updated_at = NULL — so this asserts the stamp ADVANCED
// rather than merely that the statement succeeded.
template <typename ConnType>
class UuidUpsertTimestampTest : public StormTestFixture<UuidTimestampedUpsertRecord, ConnType> {};
TYPED_TEST_SUITE(UuidUpsertTimestampTest, DatabaseTypes);

TYPED_TEST(UuidUpsertTimestampTest, DoUpdateRefreshesAutoUpdateTimestampWithUuidPk) {
    QuerySet<UuidTimestampedUpsertRecord, TypeParam> qs;
    // A UUID key is caller-supplied, so nothing is RETURNed on any of these paths (#572) —
    // ReturnId::No is now what plain insert() resolves to, spelled out here to keep this
    // test's subject (the auto_update bind offset) independent of that default.
    using storm::orm::statements::ReturnId;
    const UUID key{"44444444-4444-4444-8444-444444444444"};
    const auto started = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());

    auto inserted = qs.template insert<ReturnId::No>(UuidTimestampedUpsertRecord{.id = key, .label = "rec"})
                            .template on_conflict<fields::UuidTimestampedUpsertRecord.label>()
                            .template update<fields::UuidTimestampedUpsertRecord.label>()
                            .execute();
    ASSERT_TRUE(inserted.has_value()) << inserted.error().message();

    // Backdate the row: 1s resolution in the stored format (tp_to_string), so two stamps
    // taken back to back would be equal and falsely fail the advance check.
    ASSERT_TRUE(
            DefaultConnection<TypeParam>::get()
                    ->execute(R"(UPDATE "uuidtimestampedupsertrecord" SET "updated_at" = '2000-01-01 00:00:00')")
                    .has_value()
    );

    auto before = qs.where(fields::UuidTimestampedUpsertRecord.label == "rec").select().execute();
    ASSERT_TRUE(before.has_value()) << before.error().message();
    ASSERT_EQ(before.value().size(), 1U);
    const auto first_stamp = before.value().begin()->updated_at;
    // The key itself must have survived the INSERT — a stale placeholder count also
    // shifts which column each VALUES parameter lands in.
    EXPECT_EQ(before.value().begin()->id.value, key.value);

    auto updated = qs.template insert<ReturnId::No>(UuidTimestampedUpsertRecord{.id = key, .label = "rec"})
                           .template on_conflict<fields::UuidTimestampedUpsertRecord.label>()
                           .template update<fields::UuidTimestampedUpsertRecord.label>()
                           .execute();
    ASSERT_TRUE(updated.has_value()) << updated.error().message();

    auto after = qs.where(fields::UuidTimestampedUpsertRecord.label == "rec").select().execute();
    ASSERT_TRUE(after.has_value()) << after.error().message();
    ASSERT_EQ(after.value().size(), 1U);
    EXPECT_GT(after.value().begin()->updated_at, first_stamp); // updated_at advanced, not NULLed
    EXPECT_GE(after.value().begin()->updated_at, started);     // ... to now(), not just past the backdated value
}

// #922: the second spelling of a key conflicts with the first instead of adding a row.
TYPED_TEST(UuidUpsertTimestampTest, UuidKeyConflictsInAnySpelling) {
    QuerySet<UuidTimestampedUpsertRecord, TypeParam> qs;
    const auto                                       upsert = [&qs](std::string_view key, std::string label) {
        const UuidTimestampedUpsertRecord record{.id = UUID{key}, .label = std::move(label)};
        return qs.insert(record)
                .template on_conflict<fields::UuidTimestampedUpsertRecord.id>()
                .template update<fields::UuidTimestampedUpsertRecord.label>()
                .execute();
    };
    ASSERT_TRUE(upsert("ABCDEFAB-CDEF-4ABC-8DEF-ABCDEFABCDEF", "first").has_value());
    auto second = upsert("{abcdefabcdef4abc8defabcdefabcdef}", "second");
    ASSERT_TRUE(second.has_value()) << second.error().message();

    auto rows = qs.select().execute();
    ASSERT_TRUE(rows.has_value()) << rows.error().message();
    ASSERT_EQ(rows->size(), 1U);
    EXPECT_EQ(rows->begin()->id.value, "abcdefab-cdef-4abc-8def-abcdefabcdef");
    EXPECT_EQ(rows->begin()->label, "second");
}

// ── #898: a field that is both `unique` and `fk<>` ──────────────────────────────────
// Its column is "owner_id". The unique index named the bare "owner" (no such column, so
// CREATE TABLE's index step failed), and the column carried no UNIQUE of its own.

TEST(UpsertGrammarTest, UniqueFkIndexNamesIdColumn) {
    const auto& indexes = SchemaStatement<UniqueOwnerRecord>::create_index_sql();
    ASSERT_EQ(indexes.size(), 1U);
    EXPECT_EQ(
            indexes[0],
            R"(CREATE UNIQUE INDEX IF NOT EXISTS "idx_uniqueownerrecord_owner_id" ON "uniqueownerrecord"("owner_id"))"
    );
}

TEST(UpsertGrammarTest, UniqueFkColumnIsUnique) {
    const std::string& ddl = storm::create_table_sql<UniqueOwnerRecord>();
    EXPECT_TRUE(ddl.contains(R"("owner_id" INTEGER NOT NULL UNIQUE REFERENCES "person"("id"))")) << ddl;
    const std::string& pg_ddl = storm::create_table_sql<UniqueOwnerRecord, storm::orm::schema::Dialect::PostgreSQL>();
    EXPECT_TRUE(pg_ddl.contains(R"("owner_id" BIGINT NOT NULL UNIQUE REFERENCES "person"("id"))")) << pg_ddl;
}

template <typename ConnType> class UniqueFkUpsertTest : public StormTestFixture<Person, ConnType> {};
TYPED_TEST_SUITE(UniqueFkUpsertTest, DatabaseTypes);

TYPED_TEST(UniqueFkUpsertTest, UniqueFkRejectsDuplicateAndUpserts) {
    QuerySet<Person, TypeParam> people;
    auto                        alice = people.insert(Person{.name = "Alice", .age = 1}).execute();
    auto                        bob   = people.insert(Person{.name = "Bob", .age = 2}).execute();
    ASSERT_TRUE(alice.has_value() && bob.has_value());

    auto created = SchemaStatement<UniqueOwnerRecord>::create_table_if_not_exists(
            storm::db::DefaultConnection<TypeParam>::get()
    );
    ASSERT_TRUE(created.has_value()) << created.error().message();

    const Person                           owner{.id = static_cast<int>(alice.value())};
    QuerySet<UniqueOwnerRecord, TypeParam> qs;
    auto                                   first = qs.insert(UniqueOwnerRecord{.owner = owner, .label = "a"}).execute();
    ASSERT_TRUE(first.has_value()) << first.error().message();
    const Person other{.id = static_cast<int>(bob.value())};
    ASSERT_TRUE(qs.insert(UniqueOwnerRecord{.owner = other, .label = "o"}).execute().has_value());

    EXPECT_FALSE(qs.insert(UniqueOwnerRecord{.owner = owner, .label = "dup"}).execute().has_value())
            << "the database accepted a duplicate value of a unique FK";

    auto upserted = qs.insert(UniqueOwnerRecord{.owner = owner, .label = "b"})
                            .template on_conflict<fields::UniqueOwnerRecord.owner>()
                            .template update<fields::UniqueOwnerRecord.label>()
                            .execute();
    ASSERT_TRUE(upserted.has_value()) << upserted.error().message();
    EXPECT_EQ(upserted.value(), first.value());

    auto rows = qs.where(fields::UniqueOwnerRecord.label == "b").select().execute();
    ASSERT_TRUE(rows.has_value()) << rows.error().message();
    ASSERT_EQ(rows->size(), 1U);
    EXPECT_EQ(rows->begin()->owner.id, owner.id);
}

// A nullable unique FK: NULL is never equal to NULL, so several ownerless rows coexist and
// an upsert whose key is NULL never conflicts (it inserts); a repeated non-NULL is rejected.
TYPED_TEST(UniqueFkUpsertTest, NullableUniqueFkAllowsManyNulls) {
    QuerySet<Person, TypeParam> people;
    auto                        alice = people.insert(Person{.name = "Alice", .age = 1}).execute();
    ASSERT_TRUE(alice.has_value());

    auto created = SchemaStatement<NullableUniqueOwnerRecord>::create_table_if_not_exists(
            storm::db::DefaultConnection<TypeParam>::get()
    );
    ASSERT_TRUE(created.has_value()) << created.error().message();

    QuerySet<NullableUniqueOwnerRecord, TypeParam> qs;
    ASSERT_TRUE(qs.insert(NullableUniqueOwnerRecord{.owner = std::nullopt, .label = "n1"}).execute().has_value());
    ASSERT_TRUE(qs.insert(NullableUniqueOwnerRecord{.owner = std::nullopt, .label = "n2"}).execute().has_value());

    const Person owner{.id = static_cast<int>(alice.value())};
    ASSERT_TRUE(qs.insert(NullableUniqueOwnerRecord{.owner = owner, .label = "a"}).execute().has_value());
    EXPECT_FALSE(qs.insert(NullableUniqueOwnerRecord{.owner = owner, .label = "dup"}).execute().has_value())
            << "the database accepted a duplicate non-NULL value of a unique FK";

    auto upserted = qs.insert(NullableUniqueOwnerRecord{.owner = std::nullopt, .label = "n3"})
                            .template on_conflict<fields::NullableUniqueOwnerRecord.owner>()
                            .template update<fields::NullableUniqueOwnerRecord.label>()
                            .execute();
    ASSERT_TRUE(upserted.has_value()) << upserted.error().message();

    auto nulls = qs.select().execute();
    ASSERT_TRUE(nulls.has_value()) << nulls.error().message();
    EXPECT_EQ(nulls->size(), 4U); // n1, n2, a, n3 — the NULL-keyed upsert inserted
}
