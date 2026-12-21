#include <gtest/gtest.h>
#include "test_db_helpers.h"

// NOLINTBEGIN(misc-const-correctness)

import storm;
import std;

using storm::QuerySet;

#include "../../shared/models/message.h" // NOSONAR cpp:S954
#include "../../shared/models/person.h"
#include "../../shared/models/simple_record.h"
#include "test_fixture.h"
using storm::orm::statements::ReturnId;

// ============================================================================
// Helpers
// ============================================================================

// Returns "ASC" or "ASC NULLS FIRST" depending on backend
template <typename ConnType> constexpr auto order_asc() -> std::string_view {
    if constexpr (storm::test::is_postgresql<ConnType>()) {
        return "ASC NULLS FIRST";
    } else {
        return "ASC";
    }
}

template <typename ConnType> constexpr auto order_desc() -> std::string_view {
    if constexpr (storm::test::is_postgresql<ConnType>()) {
        return "DESC NULLS LAST";
    } else {
        return "DESC";
    }
}

// Returns "LIMIT ALL" for PostgreSQL, "LIMIT -1" for SQLite (unlimited with offset)
template <typename ConnType> constexpr auto limit_all() -> std::string_view {
    if constexpr (storm::test::is_postgresql<ConnType>()) {
        return "LIMIT ALL";
    } else {
        return "LIMIT -1";
    }
}

// " RETURNING \"id\"" on PostgreSQL; nothing on SQLite, whose single-row INSERT
// reads the id with sqlite3_last_insert_rowid (#968)
template <typename ConnType> constexpr auto returning_id() -> std::string_view {
    if constexpr (storm::test::is_postgresql<ConnType>()) {
        return R"( RETURNING "id")";
    } else {
        return "";
    }
}

// ============================================================================
// Fixture — no data needed, SQL verification is structural only
// ============================================================================

template <typename ConnType> class SqlVerifyTest : public StormTestFixture<Person, ConnType, Message> {};

TYPED_TEST_SUITE(SqlVerifyTest, DatabaseTypes);

// ============================================================================
// SELECT sql()
// ============================================================================

TYPED_TEST(SqlVerifyTest, SelectSimple) {
    QuerySet<Person, TypeParam> qs;
    auto                        sql = qs.select().sql();
    EXPECT_EQ(
            sql,
            R"(SELECT "id", "name", "age", "salary", "is_active", "years_experience", "department", "score", "nickname", "avatar" FROM "person")"
    );
}

TYPED_TEST(SqlVerifyTest, SelectWithWhere) {
    QuerySet<Person, TypeParam> qs;
    auto                        sql = qs.where(fields::Person.age > 30).select().sql();
    EXPECT_EQ(
            sql,
            R"(SELECT "id", "name", "age", "salary", "is_active", "years_experience", "department", "score", "nickname", "avatar")"
            R"( FROM "person" WHERE "age" > ?)"
    );
}

TYPED_TEST(SqlVerifyTest, SelectWithJoin) {
    QuerySet<Message, TypeParam> qs;
    auto                         sql = qs.template join<fields::Message.sender>().select().sql();
    EXPECT_EQ(
            sql,
            R"(SELECT t1."id", t1."content", t1."value", t2."id", t2."name", t2."age", t2."salary",)"
            R"( t2."is_active", t2."years_experience", t2."department", t2."score", t2."nickname", t2."avatar")"
            R"( FROM "message" t1 INNER JOIN "person" t2 ON t2."id" = t1."sender_id")"
    );
}

TYPED_TEST(SqlVerifyTest, SelectWithJoinAndWhere) {
    QuerySet<Message, TypeParam> qs;
    auto sql = qs.template join<fields::Message.sender>().where(fields::Message.value > 10).select().sql();
    EXPECT_EQ(
            sql,
            R"(SELECT t1."id", t1."content", t1."value", t2."id", t2."name", t2."age", t2."salary",)"
            R"( t2."is_active", t2."years_experience", t2."department", t2."score", t2."nickname", t2."avatar")"
            R"( FROM "message" t1 INNER JOIN "person" t2 ON t2."id" = t1."sender_id" WHERE t1."value" > ?)"
    );
}

TYPED_TEST(SqlVerifyTest, SelectWithOrderBy) {
    QuerySet<Person, TypeParam> qs;
    auto                        sql = qs.template order_by<fields::Person.name>().select().sql();
    EXPECT_EQ(
            sql,
            std::format(
                    R"(SELECT "id", "name", "age", "salary", "is_active", "years_experience", "department", "score", "nickname", "avatar")"
                    R"( FROM "person" ORDER BY "name" {})",
                    order_asc<TypeParam>()
            )
    );
}

TYPED_TEST(SqlVerifyTest, SelectWithOrderByDesc) {
    QuerySet<Person, TypeParam> qs;
    auto                        sql = qs.template order_by<fields::Person.age, false>().select().sql();
    EXPECT_EQ(
            sql,
            std::format(
                    R"(SELECT "id", "name", "age", "salary", "is_active", "years_experience", "department", "score", "nickname", "avatar")"
                    R"( FROM "person" ORDER BY "age" {})",
                    order_desc<TypeParam>()
            )
    );
}

TYPED_TEST(SqlVerifyTest, SelectWithLimitOffset) {
    QuerySet<Person, TypeParam> qs;
    auto                        sql = qs.limit(10).offset(5).select().sql();
    EXPECT_EQ(
            sql,
            R"(SELECT "id", "name", "age", "salary", "is_active", "years_experience", "department", "score", "nickname", "avatar")"
            R"( FROM "person" LIMIT 10 OFFSET 5)"
    );
}

TYPED_TEST(SqlVerifyTest, SelectWithOffsetOnly) {
    QuerySet<Person, TypeParam> qs;
    auto                        sql = qs.offset(5).select().sql();
    EXPECT_EQ(
            sql,
            std::format(
                    R"(SELECT "id", "name", "age", "salary", "is_active", "years_experience", "department", "score", "nickname", "avatar")"
                    R"( FROM "person" {} OFFSET 5)",
                    limit_all<TypeParam>()
            )
    );
}

TYPED_TEST(SqlVerifyTest, SelectFullCombo) {
    QuerySet<Message, TypeParam> qs;
    auto                         sql = qs.template join<fields::Message.sender>()
                       .where(fields::Message.value > 10)
                       .template order_by<fields::Message.content>()
                       .limit(5)
                       .offset(2)
                       .select()
                       .sql();
    EXPECT_EQ(
            sql,
            std::format(
                    R"(SELECT t1."id", t1."content", t1."value", t2."id", t2."name", t2."age", t2."salary",)"
                    R"( t2."is_active", t2."years_experience", t2."department", t2."score", t2."nickname", t2."avatar")"
                    R"( FROM "message" t1 INNER JOIN "person" t2 ON t2."id" = t1."sender_id")"
                    R"( WHERE t1."value" > ? ORDER BY t1."content" {} LIMIT 5 OFFSET 2)",
                    order_asc<TypeParam>()
            )
    );
}

// ============================================================================
// first().sql() and get().sql()
// ============================================================================

TYPED_TEST(SqlVerifyTest, FirstSimple) {
    QuerySet<Person, TypeParam> qs;
    auto                        sql = qs.first().sql();
    EXPECT_EQ(
            sql,
            R"(SELECT "id", "name", "age", "salary", "is_active", "years_experience", "department", "score", "nickname", "avatar")"
            R"( FROM "person" LIMIT 1)"
    );
}

TYPED_TEST(SqlVerifyTest, FirstWithWhere) {
    QuerySet<Person, TypeParam> qs;
    auto                        sql = qs.where(fields::Person.age > 30).first().sql();
    EXPECT_EQ(
            sql,
            R"(SELECT "id", "name", "age", "salary", "is_active", "years_experience", "department", "score", "nickname", "avatar")"
            R"( FROM "person" WHERE "age" > ? LIMIT 1)"
    );
}

TYPED_TEST(SqlVerifyTest, GetSimple) {
    QuerySet<Person, TypeParam> qs;
    auto                        sql = qs.get().sql();
    EXPECT_EQ(
            sql,
            R"(SELECT "id", "name", "age", "salary", "is_active", "years_experience", "department", "score", "nickname", "avatar")"
            R"( FROM "person" LIMIT 2)"
    );
}

TYPED_TEST(SqlVerifyTest, GetWithWhere) {
    QuerySet<Person, TypeParam> qs;
    auto                        sql = qs.where(fields::Person.id == 1).get().sql();
    EXPECT_EQ(
            sql,
            R"(SELECT "id", "name", "age", "salary", "is_active", "years_experience", "department", "score", "nickname", "avatar")"
            R"( FROM "person" WHERE "id" = ? LIMIT 2)"
    );
}

// ============================================================================
// INSERT sql()
// ============================================================================

// The id-returning single-row INSERT: RETURNING on PostgreSQL, none on SQLite,
// which reads the id with sqlite3_last_insert_rowid (#968).
TYPED_TEST(SqlVerifyTest, InsertSingleReturning) {
    QuerySet<Person, TypeParam> qs;
    Person const                p{};
    auto                        sql = qs.insert(p).sql();
    EXPECT_EQ(
            sql,
            std::string{
                    R"(INSERT INTO "person" ("name", "age", "salary", "is_active", "years_experience", "department", "score", "nickname", "avatar"))"
                    " VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)"
            } + returning_id<TypeParam>()
    );
}

TYPED_TEST(SqlVerifyTest, InsertSingleNoReturning) {
    QuerySet<Person, TypeParam> qs;
    Person const                p{};
    auto                        sql = qs.template insert<ReturnId::No>(p).sql();
    EXPECT_EQ(
            sql,
            R"(INSERT INTO "person" ("name", "age", "salary", "is_active", "years_experience", "department", "score", "nickname", "avatar"))"
            " VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)"
    );
}

TYPED_TEST(SqlVerifyTest, InsertBulk) {
    QuerySet<Person, TypeParam>   qs;
    std::array<Person, 3> const   people{};
    std::span<const Person> const span{people};
    auto                          sql = qs.insert(span).sql();
    EXPECT_EQ(
            sql,
            R"(INSERT INTO "person" ("name", "age", "salary", "is_active", "years_experience", "department", "score", "nickname", "avatar"))"
            " VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?), (?, ?, ?, ?, ?, ?, ?, ?, ?), (?, ?, ?, ?, ?, ?, ?, ?, ?)"
    );
}

TYPED_TEST(SqlVerifyTest, InsertBulkReturning) {
    QuerySet<Person, TypeParam>   qs;
    std::array<Person, 2> const   people{};
    std::span<const Person> const span{people};
    auto                          sql = qs.template insert<ReturnId::Yes>(span).sql();
    EXPECT_EQ(
            sql,
            R"(INSERT INTO "person" ("name", "age", "salary", "is_active", "years_experience", "department", "score", "nickname", "avatar"))"
            R"( VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?), (?, ?, ?, ?, ?, ?, ?, ?, ?) RETURNING "id")"
    );
}

// ============================================================================
// INSERT sql() with SimpleRecord (fewer fields)
// ============================================================================

TYPED_TEST(SqlVerifyTest, InsertSimpleRecord) {
    QuerySet<SimpleRecord, TypeParam> qs;
    SimpleRecord const                r{};
    auto                              sql = qs.insert(r).sql();
    EXPECT_EQ(
            sql,
            std::string{R"(INSERT INTO "simplerecord" ("name", "value") VALUES (?, ?))"} + returning_id<TypeParam>()
    );
}

// ============================================================================
// INSERT sql() with FK model
// ============================================================================

TYPED_TEST(SqlVerifyTest, InsertMessageWithFK) {
    QuerySet<Message, TypeParam> qs;
    Message const                m{};
    auto                         sql = qs.insert(m).sql();
    EXPECT_EQ(
            sql,
            std::string{R"(INSERT INTO "message" ("content", "value", "sender_id") VALUES (?, ?, ?))"} +
                    returning_id<TypeParam>()
    );
}

// ============================================================================
// UPDATE sql()
// ============================================================================

TYPED_TEST(SqlVerifyTest, UpdateSingle) {
    QuerySet<Person, TypeParam> qs;
    Person const                p{};
    auto                        sql = qs.update(p).sql();
    EXPECT_EQ(
            sql,
            R"(UPDATE "person" SET "name"=?, "age"=?, "salary"=?, "is_active"=?, "years_experience"=?,)"
            R"( "department"=?, "score"=?, "nickname"=?, "avatar"=? WHERE "id" = ?)"
    );
}

TYPED_TEST(SqlVerifyTest, UpdateBulk) {
    QuerySet<Person, TypeParam>   qs;
    std::array<Person, 3> const   people{};
    std::span<const Person> const span{people};
    auto                          sql = qs.update(span).sql();
    EXPECT_EQ(
            sql,
            R"(UPDATE "person" SET "name"=?, "age"=?, "salary"=?, "is_active"=?, "years_experience"=?,)"
            R"( "department"=?, "score"=?, "nickname"=?, "avatar"=? WHERE "id" = ?)"
    );
}

TYPED_TEST(SqlVerifyTest, UpdateMessageWithFK) {
    QuerySet<Message, TypeParam> qs;
    Message const                m{};
    auto                         sql = qs.update(m).sql();
    EXPECT_EQ(sql, R"(UPDATE "message" SET "content"=?, "value"=?, "sender_id"=? WHERE "id" = ?)");
}

// ============================================================================
// DELETE sql()
// ============================================================================

TYPED_TEST(SqlVerifyTest, DeleteSingle) {
    QuerySet<Person, TypeParam> qs;
    Person const                p{};
    auto                        sql = qs.erase(p).sql();
    EXPECT_EQ(sql, R"(DELETE FROM "person" WHERE "id" = ?)");
}

TYPED_TEST(SqlVerifyTest, DeleteBulk) {
    QuerySet<Person, TypeParam>   qs;
    std::array<Person, 3> const   people{};
    std::span<const Person> const span{people};
    auto                          sql = qs.erase(span).sql();
    EXPECT_EQ(sql, R"(DELETE FROM "person" WHERE "id" IN (?,?,?))");
}

TYPED_TEST(SqlVerifyTest, DeleteAll) {
    QuerySet<Person, TypeParam> qs;
    auto                        sql = qs.erase_all().sql();
    EXPECT_EQ(sql, R"(DELETE FROM "person")");
}

TYPED_TEST(SqlVerifyTest, DeleteSimpleRecord) {
    QuerySet<SimpleRecord, TypeParam> qs;
    SimpleRecord const                r{};
    auto                              sql = qs.erase(r).sql();
    EXPECT_EQ(sql, R"(DELETE FROM "simplerecord" WHERE "id" = ?)");
}

// ============================================================================
// AGGREGATE sql()
// ============================================================================

TYPED_TEST(SqlVerifyTest, AggregateCountSimple) {
    QuerySet<Person, TypeParam> qs;
    auto                        sql = qs.count().sql();
    EXPECT_EQ(sql, R"(SELECT COUNT(*) FROM "person")");
}

TYPED_TEST(SqlVerifyTest, AggregateCountWithWhere) {
    QuerySet<Person, TypeParam> qs;
    auto                        sql = qs.where(fields::Person.age > 30).count().sql();
    EXPECT_EQ(sql, R"(SELECT COUNT(*) FROM "person" WHERE "age" > ?)");
}

TYPED_TEST(SqlVerifyTest, AggregateSumField) {
    QuerySet<Person, TypeParam> qs;
    auto                        sql = qs.template sum<fields::Person.salary>().sql();
    EXPECT_EQ(sql, R"(SELECT SUM("salary") FROM "person")");
}

TYPED_TEST(SqlVerifyTest, AggregateAvgField) {
    QuerySet<Person, TypeParam> qs;
    auto                        sql = qs.template avg<fields::Person.age>().sql();
    EXPECT_EQ(sql, R"(SELECT AVG("age") FROM "person")");
}

TYPED_TEST(SqlVerifyTest, AggregateMinField) {
    QuerySet<Person, TypeParam> qs;
    auto                        sql = qs.template min<fields::Person.age>().sql();
    EXPECT_EQ(sql, R"(SELECT MIN("age") FROM "person")");
}

TYPED_TEST(SqlVerifyTest, AggregateMaxField) {
    QuerySet<Person, TypeParam> qs;
    auto                        sql = qs.template max<fields::Person.salary>().sql();
    EXPECT_EQ(sql, R"(SELECT MAX("salary") FROM "person")");
}

TYPED_TEST(SqlVerifyTest, AggregateChainedOps) {
    QuerySet<Person, TypeParam> qs;
    auto                        sql = qs.template sum<fields::Person.age>().template count<>().sql();
    EXPECT_EQ(sql, R"(SELECT SUM("age"), COUNT(*) FROM "person")");
}

TYPED_TEST(SqlVerifyTest, AggregateCountWithJoin) {
    QuerySet<Message, TypeParam> qs;
    auto                         sql = qs.template join<fields::Message.sender>().count().sql();
    EXPECT_EQ(sql, R"(SELECT COUNT(*) FROM "message" t1 INNER JOIN "person" t2 ON t2."id" = t1."sender_id")");
}

TYPED_TEST(SqlVerifyTest, AggregateCountWithJoinAndWhere) {
    QuerySet<Message, TypeParam> qs;
    auto sql = qs.template join<fields::Message.sender>().where(fields::Message.value > 10).count().sql();
    EXPECT_EQ(
            sql,
            R"(SELECT COUNT(*) FROM "message" t1 INNER JOIN "person" t2 ON t2."id" = t1."sender_id" WHERE t1."value" > ?)"
    );
}

// ============================================================================
// GROUP BY sql()
// ============================================================================

TYPED_TEST(SqlVerifyTest, GroupByCount) {
    QuerySet<Person, TypeParam> qs;
    auto                        sql = qs.template group_by<fields::Person.department>().template count<>().sql();
    EXPECT_EQ(sql, R"(SELECT "department", COUNT(*) FROM "person" GROUP BY "department")");
}

TYPED_TEST(SqlVerifyTest, GroupBySum) {
    QuerySet<Person, TypeParam> qs;
    auto sql = qs.template group_by<fields::Person.department>().template sum<fields::Person.salary>().sql();
    EXPECT_EQ(sql, R"(SELECT "department", SUM("salary") FROM "person" GROUP BY "department")");
}

TYPED_TEST(SqlVerifyTest, GroupByWithWhere) {
    QuerySet<Person, TypeParam> qs;
    auto                        sql = qs.where(fields::Person.is_active == true)
                       .template group_by<fields::Person.department>()
                       .template count<>()
                       .sql();
    EXPECT_EQ(sql, R"(SELECT "department", COUNT(*) FROM "person" WHERE "is_active" = ? GROUP BY "department")");
}

TYPED_TEST(SqlVerifyTest, GroupByWithHaving) {
    QuerySet<Person, TypeParam> qs;
    auto                        sql = qs.template group_by<fields::Person.department>()
                       .template count<>()
                       .having(fields::Person.department == "Engineering")
                       .sql();
    EXPECT_EQ(sql, R"(SELECT "department", COUNT(*) FROM "person" GROUP BY "department" HAVING "department" = ?)");
}

TYPED_TEST(SqlVerifyTest, GroupByWithWhereAndHaving) {
    QuerySet<Person, TypeParam> qs;
    auto                        sql = qs.where(fields::Person.age > 25)
                       .template group_by<fields::Person.department>()
                       .template count<>()
                       .having(fields::Person.department == "Engineering")
                       .sql();
    EXPECT_EQ(
            sql,
            R"(SELECT "department", COUNT(*) FROM "person" WHERE "age" > ? GROUP BY "department" HAVING "department" = ?)"
    );
}

TYPED_TEST(SqlVerifyTest, GroupByWithOrderBy) {
    QuerySet<Person, TypeParam> qs;
    auto                        sql = qs.template order_by<fields::Person.department>()
                       .template group_by<fields::Person.department>()
                       .template count<>()
                       .sql();
    EXPECT_EQ(
            sql,
            std::format(
                    R"(SELECT "department", COUNT(*) FROM "person" GROUP BY "department" ORDER BY "department" {})",
                    order_asc<TypeParam>()
            )
    );
}

TYPED_TEST(SqlVerifyTest, GroupByWithLimitOffset) {
    QuerySet<Person, TypeParam> qs;
    auto sql = qs.limit(3).offset(1).template group_by<fields::Person.department>().template count<>().sql();
    EXPECT_EQ(sql, R"(SELECT "department", COUNT(*) FROM "person" GROUP BY "department" LIMIT 3 OFFSET 1)");
}

TYPED_TEST(SqlVerifyTest, GroupByMultiField) {
    QuerySet<Person, TypeParam> qs;
    auto sql = qs.template group_by<fields::Person.department, fields::Person.is_active>().template count<>().sql();
    EXPECT_EQ(sql, R"(SELECT "department", "is_active", COUNT(*) FROM "person" GROUP BY "department", "is_active")");
}

TYPED_TEST(SqlVerifyTest, GroupByWithJoin) {
    QuerySet<Message, TypeParam> qs;
    auto                         sql = qs.template join<fields::Message.sender>()
                       .template group_by<fields::Message.content>()
                       .template count<>()
                       .sql();
    EXPECT_EQ(
            sql,
            R"(SELECT t1."content", COUNT(*) FROM "message" t1 INNER JOIN "person" t2 ON t2."id" = t1."sender_id")"
            R"( GROUP BY t1."content")"
    );
}

// ============================================================================
// SET OPERATION sql()
// ============================================================================

TYPED_TEST(SqlVerifyTest, UnionSimple) {
    QuerySet<Person, TypeParam> qs1;
    QuerySet<Person, TypeParam> qs2;
    auto sql = qs1.where(fields::Person.age > 40).union_(qs2.where(fields::Person.age < 25)).sql();
    EXPECT_EQ(
            sql,
            R"(SELECT "id", "name", "age", "salary", "is_active", "years_experience", "department", "score", "nickname", "avatar")"
            R"( FROM "person" WHERE "age" > ? UNION )"
            R"(SELECT "id", "name", "age", "salary", "is_active", "years_experience", "department", "score", "nickname", "avatar")"
            R"( FROM "person" WHERE "age" < ?)"
    );
}

TYPED_TEST(SqlVerifyTest, UnionAllSimple) {
    QuerySet<Person, TypeParam> qs1;
    QuerySet<Person, TypeParam> qs2;
    auto sql = qs1.where(fields::Person.age > 40).union_all(qs2.where(fields::Person.age < 25)).sql();
    EXPECT_EQ(
            sql,
            R"(SELECT "id", "name", "age", "salary", "is_active", "years_experience", "department", "score", "nickname", "avatar")"
            R"( FROM "person" WHERE "age" > ? UNION ALL )"
            R"(SELECT "id", "name", "age", "salary", "is_active", "years_experience", "department", "score", "nickname", "avatar")"
            R"( FROM "person" WHERE "age" < ?)"
    );
}

TYPED_TEST(SqlVerifyTest, ExceptSimple) {
    QuerySet<Person, TypeParam> qs1;
    QuerySet<Person, TypeParam> qs2;
    auto                        sql = qs1.except_(qs2.where(fields::Person.age < 25)).sql();
    EXPECT_EQ(
            sql,
            R"(SELECT "id", "name", "age", "salary", "is_active", "years_experience", "department", "score", "nickname", "avatar")"
            R"( FROM "person" EXCEPT )"
            R"(SELECT "id", "name", "age", "salary", "is_active", "years_experience", "department", "score", "nickname", "avatar")"
            R"( FROM "person" WHERE "age" < ?)"
    );
}

TYPED_TEST(SqlVerifyTest, IntersectSimple) {
    QuerySet<Person, TypeParam> qs1;
    QuerySet<Person, TypeParam> qs2;
    auto sql = qs1.where(fields::Person.age > 30).intersect_(qs2.where(fields::Person.is_active == true)).sql();
    EXPECT_EQ(
            sql,
            R"(SELECT "id", "name", "age", "salary", "is_active", "years_experience", "department", "score", "nickname", "avatar")"
            R"( FROM "person" WHERE "age" > ? INTERSECT )"
            R"(SELECT "id", "name", "age", "salary", "is_active", "years_experience", "department", "score", "nickname", "avatar")"
            R"( FROM "person" WHERE "is_active" = ?)"
    );
}

TYPED_TEST(SqlVerifyTest, SetOpWithOrderByAndLimit) {
    QuerySet<Person, TypeParam> qs1;
    QuerySet<Person, TypeParam> qs2;
    auto                        sql = qs1.where(fields::Person.age > 40)
                       .union_(qs2.where(fields::Person.age < 25))
                       .template order_by<fields::Person.name>()
                       .limit(10)
                       .sql();
    EXPECT_EQ(
            sql,
            std::format(
                    R"(SELECT "id", "name", "age", "salary", "is_active", "years_experience", "department", "score", "nickname", "avatar")"
                    R"( FROM "person" WHERE "age" > ? UNION )"
                    R"(SELECT "id", "name", "age", "salary", "is_active", "years_experience", "department", "score", "nickname", "avatar")"
                    R"( FROM "person" WHERE "age" < ? ORDER BY "name" {} LIMIT 10)",
                    order_asc<TypeParam>()
            )
    );
}

// NOLINTEND(misc-const-correctness)
