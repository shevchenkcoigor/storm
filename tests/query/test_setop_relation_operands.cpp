#include <gtest/gtest.h>
#include <meta>
#include <plf_hive/plf_hive.h> // NOSONAR cpp:S954 — must precede `import std;` (see test_m2m_models.h)

#include "test_db_helpers.h"

// NOLINTBEGIN(misc-const-correctness)

// #1008: a set-operation operand that carries a many-to-many or reverse-FK join. Like an
// FK-join operand (#970), it filters which base entities participate: it selects the base
// model's columns only, one row per base entity. So UNION / INTERSECT / EXCEPT compare base
// entities, UNION ALL counts each entity once per operand, and the operand has the same
// column count as an operand of any other kind. Each check compares the sorted keys of the
// result, so the multiplicity of every base entity is part of it. The last section runs
// count() / distinct() over the same reverse-FK joins (#1041).

import storm;
import storm_orm_statements_join; // JoinableFields — not re-exported by `storm`
import std;

using storm::QuerySet;
using storm::orm::statements::JoinableFields;

#include "test_fixture.h"
#include "test_m2m_models.h"        // NOSONAR cpp:S954 — Student/Course/Member/Club + seeders
#include "test_reverse_fk_models.h" // NOSONAR cpp:S954 — RfPerson/RfTask/RfReporter/RfBug + seed_rf_people

// #1019: base models with two reverse-FK relations. SoTrip repeats the shape with a two-part
// primary key, so the ON clause of every chained relation has one equality per key part.
struct SoPet;
struct SoCar;

struct SoHost {
    [[= storm::primary]] int                            id{};
    std::string                                         name;
    [[= storm::reverse_fk<^^SoPet>]] std::vector<SoPet> pets;
    [[= storm::reverse_fk<^^SoCar>]] std::vector<SoCar> cars;
};

struct SoPet {
    [[= storm::primary]] int id{};
    std::string              nick;
    [[= storm::fk<>]] SoHost host;
};

struct SoCar {
    [[= storm::primary]] int id{};
    std::string              brand;
    [[= storm::fk<>]] SoHost host;
};

struct SoTrip {
    [[= storm::primary_part]] int year{};
    [[= storm::primary_part]] int number{};
};

struct SoStop {
    [[= storm::primary]] int id{};
    [[= storm::fk<>]] SoTrip stop_trip;
};

struct SoTicket {
    [[= storm::primary]] int id{};
    [[= storm::fk<>]] SoTrip ticket_trip;
};

namespace fields {
    inline constexpr auto Course     = storm::fields_of<::Course>;
    inline constexpr auto SoHost     = storm::fields_of<::SoHost>;
    inline constexpr auto SoPet      = storm::fields_of<::SoPet>;
    inline constexpr auto SoCar      = storm::fields_of<::SoCar>;
    inline constexpr auto SoTrip     = storm::fields_of<::SoTrip>;
    inline constexpr auto SoStop     = storm::fields_of<::SoStop>;
    inline constexpr auto SoTicket   = storm::fields_of<::SoTicket>;
    inline constexpr auto RfReporter = storm::fields_of<::RfReporter>;
} // namespace fields

namespace {

    template <typename Query, typename Model>
    auto expect_keys(Query& query, int Model::* key_member, const std::vector<int>& expected) -> void {
        auto result = query.execute();
        ASSERT_TRUE(result.has_value()) << result.error().message() << " SQL: " << query.sql();
        std::vector<int> keys;
        for (const auto& row : *result) {
            keys.emplace_back(row.*key_member);
        }
        std::ranges::sort(keys);
        EXPECT_EQ(keys, expected) << " SQL: " << query.sql();
    }

} // namespace

// ── many-to-many operands ────────────────────────────────────────────────────────────────

// Alice(1)→[Math, Physics], Bob(2)→[Math], Carol(3)→[].
template <typename ConnType>
class SetOpM2MOperandMultiplicityTest : public StormTestFixture<Student, ConnType, Course> {
  public:
    // A query set takes the default connection when it is constructed, so after SetUp.
    static auto qs() -> QuerySet<Student, ConnType> {
        return {};
    }

  protected:
    auto on_after_setup(const std::shared_ptr<ConnType>& /*conn*/) -> void override {
        storm::test::seed_students<ConnType>();
    }
};

TYPED_TEST_SUITE(SetOpM2MOperandMultiplicityTest, DatabaseTypes);

TYPED_TEST(SetOpM2MOperandMultiplicityTest, UnionReturnsEachBaseEntityOnce) {
    auto query = this->qs()
                         .template join<fields::Student.courses>()
                         .where(fields::Student.id > 0)
                         .union_(this->qs().template join<fields::Student.courses>().where(fields::Student.id > 0));
    expect_keys(query, &Student::id, {1, 2});
}

TYPED_TEST(SetOpM2MOperandMultiplicityTest, UnionAllCountsEachBaseEntityOncePerOperand) {
    auto query = this->qs()
                         .template join<fields::Student.courses>()
                         .where(fields::Student.id > 0)
                         .union_all(this->qs().template join<fields::Student.courses>().where(fields::Student.id > 0));
    expect_keys(query, &Student::id, {1, 1, 2, 2});
}

TYPED_TEST(SetOpM2MOperandMultiplicityTest, IntersectComparesBaseEntities) {
    auto query = this->qs()
                         .template join<fields::Student.courses>()
                         .where(fields::Student.id > 0)
                         .intersect_(this->qs().template join<fields::Student.courses>().where(fields::Student.id < 2));
    expect_keys(query, &Student::id, {1});
}

TYPED_TEST(SetOpM2MOperandMultiplicityTest, ExceptComparesBaseEntities) {
    auto query = this->qs()
                         .template join<fields::Student.courses>()
                         .where(fields::Student.id > 0)
                         .except_(this->qs().template join<fields::Student.courses>().where(fields::Student.id == 2));
    expect_keys(query, &Student::id, {1});
}

// The join still filters: an inner operand drops Carol, and a WHERE on the related model's
// column keeps exactly the base entities that have such a related row.
TYPED_TEST(SetOpM2MOperandMultiplicityTest, RelatedColumnFilterStillSelectsBaseEntities) {
    auto query =
            this->qs()
                    .template join<fields::Student.courses>()
                    .where(fields::Course.title == "Physics")
                    .union_all(
                            this->qs().template join<fields::Student.courses>().where(fields::Course.title == "Math")
                    );
    expect_keys(query, &Student::id, {1, 1, 2});
}

TYPED_TEST(SetOpM2MOperandMultiplicityTest, M2MOperandCombinesWithPlainOperand) {
    auto query = this->qs()
                         .template join<fields::Student.courses>()
                         .where(fields::Student.id > 0)
                         .union_(this->qs().where(fields::Student.name == "Carol"));
    expect_keys(query, &Student::id, {1, 2, 3});
}

TYPED_TEST(SetOpM2MOperandMultiplicityTest, PlainOperandCombinesWithLeftM2MOperand) {
    auto query =
            this->qs()
                    .where(fields::Student.id == 3)
                    .union_all(this->qs().template left_join<fields::Student.courses>().where(fields::Student.id > 0));
    expect_keys(query, &Student::id, {1, 2, 3, 3});
}

// The result holds only Student's columns: on PostgreSQL ORDER BY "id" is not ambiguous with
// Course's "id", and on both backends no base entity repeats.
TYPED_TEST(SetOpM2MOperandMultiplicityTest, OrderByIdOverM2MOperands) {
    auto query = this->qs()
                         .template join<fields::Student.courses>()
                         .where(fields::Student.id < 2)
                         .union_(this->qs().template join<fields::Student.courses>().where(fields::Student.id >= 2))
                         .template order_by<fields::Student.id, false>();
    auto result = query.execute();

    ASSERT_TRUE(result.has_value()) << result.error().message() << " SQL: " << query.sql();
    std::vector<int> keys;
    for (const auto& row : *result) {
        keys.emplace_back(row.id);
        EXPECT_TRUE(row.courses.empty()); // a set operation does not load the relation
    }
    EXPECT_EQ(keys, (std::vector<int>{2, 1})) << " SQL: " << query.sql();
}

// The operand selects Student's columns only, under DISTINCT: one row per base entity.
TYPED_TEST(SetOpM2MOperandMultiplicityTest, OperandSelectsDistinctBaseColumns) {
    auto query = this->qs().template join<fields::Student.courses>().union_(this->qs());
    EXPECT_TRUE(query.sql().starts_with(
            R"(SELECT DISTINCT t1."id", t1."name", t1."age" FROM (SELECT "id", "name", "age" FROM "student") t1 )"
    )) << query.sql();
}

// #908: an INTERSECT after another operator reads left to right on both backends, also when
// the chain is led by an m2m operand (t1-aliased, DISTINCT) and ordered, so the ORDER BY follows
// the parenthesized group on PostgreSQL. (m2m {1, 2} UNION ALL {3}) INTERSECT {2, 3} = {2, 3};
// PostgreSQL's own precedence would return {1, 2, 3}.
TYPED_TEST(SetOpM2MOperandMultiplicityTest, IntersectAfterUnionAllWithM2MOperandEvaluatesLeftToRight) {
    auto query = this->qs()
                         .template join<fields::Student.courses>()
                         .union_all(this->qs().where(fields::Student.id == 3))
                         .intersect_(this->qs().where(fields::Student.id >= 2).capture_operand())
                         .template order_by<fields::Student.id, false>();
    expect_keys(query, &Student::id, {2, 3});
}

// Ann(1)→courses[Math, Physics] clubs[Chess], Ben(2)→[Math] [], Cat(3)→[] [Chess, Robotics],
// Dan(4)→[] [].
template <typename ConnType>
class SetOpM2MRelationsMultiplicityTest : public StormTestFixture<Member, ConnType, Course, Club> {
  public:
    // A query set takes the default connection when it is constructed, so after SetUp.
    static auto qs() -> QuerySet<Member, ConnType> {
        return {};
    }

  protected:
    auto on_after_setup(const std::shared_ptr<ConnType>& /*conn*/) -> void override {
        storm::test::seed_members<ConnType>();
    }
};

TYPED_TEST_SUITE(SetOpM2MRelationsMultiplicityTest, DatabaseTypes);

TYPED_TEST(SetOpM2MRelationsMultiplicityTest, OperandsOverDifferentRelationsCombine) {
    auto query = this->qs().template join<fields::Member.courses>().union_all(
            this->qs().template join<fields::Member.clubs>()
    );
    expect_keys(query, &Member::id, {1, 1, 2, 3});
}

// An inner join over several relations keeps the members present in every one of them.
TYPED_TEST(SetOpM2MRelationsMultiplicityTest, MultiRelationOperandCombinesWithPlainOperand) {
    auto query = this->qs().template join<fields::Member.courses, fields::Member.clubs>().union_all(
            this->qs().where(fields::Member.id == 4)
    );
    expect_keys(query, &Member::id, {1, 4});
}

// ── reverse-FK operands ──────────────────────────────────────────────────────────────────

// Alice(1)→[T1, T2], Bob(2)→[T3], Carol(3)→[].
template <typename ConnType>
class SetOpReverseFkOperandMultiplicityTest : public StormTestFixture<RfPerson, ConnType, RfTask> {
  public:
    // A query set takes the default connection when it is constructed, so after SetUp.
    static auto qs() -> QuerySet<RfPerson, ConnType> {
        return {};
    }

  protected:
    auto on_after_setup(const std::shared_ptr<ConnType>& /*conn*/) -> void override {
        storm::test::seed_rf_people<ConnType>();
    }
};

TYPED_TEST_SUITE(SetOpReverseFkOperandMultiplicityTest, DatabaseTypes);

TYPED_TEST(SetOpReverseFkOperandMultiplicityTest, UnionAllCountsEachBaseEntityOncePerOperand) {
    auto query = this->qs()
                         .template join<fields::RfPerson.tasks>()
                         .where(fields::RfPerson.id > 0)
                         .union_all(this->qs().template join<fields::RfPerson.tasks>().where(fields::RfPerson.id > 0));
    expect_keys(query, &RfPerson::id, {1, 1, 2, 2});
}

TYPED_TEST(SetOpReverseFkOperandMultiplicityTest, IntersectComparesBaseEntities) {
    auto query = this->qs()
                         .template join<fields::RfPerson.tasks>()
                         .where(fields::RfPerson.id > 0)
                         .intersect_(this->qs().template join<fields::RfPerson.tasks>().where(fields::RfPerson.id < 2));
    expect_keys(query, &RfPerson::id, {1});
}

TYPED_TEST(SetOpReverseFkOperandMultiplicityTest, UnionReturnsEachBaseEntityOnce) {
    auto query = this->qs()
                         .template join<fields::RfPerson.tasks>()
                         .where(fields::RfPerson.id > 0)
                         .union_(this->qs().template join<fields::RfPerson.tasks>().where(fields::RfPerson.id > 0));
    expect_keys(query, &RfPerson::id, {1, 2});
}

TYPED_TEST(SetOpReverseFkOperandMultiplicityTest, ExceptComparesBaseEntities) {
    auto query = this->qs()
                         .template join<fields::RfPerson.tasks>()
                         .where(fields::RfPerson.id > 0)
                         .except_(this->qs().template join<fields::RfPerson.tasks>().where(fields::RfPerson.id == 2));
    expect_keys(query, &RfPerson::id, {1});
}

TYPED_TEST(SetOpReverseFkOperandMultiplicityTest, ReverseFkOperandCombinesWithPlainOperand) {
    auto query = this->qs()
                         .template join<fields::RfPerson.tasks>()
                         .where(fields::RfPerson.id > 0)
                         .union_(this->qs().where(fields::RfPerson.name == "Carol"));
    expect_keys(query, &RfPerson::id, {1, 2, 3});
}

// A left operand keeps Carol, who has no task, once.
TYPED_TEST(SetOpReverseFkOperandMultiplicityTest, PlainOperandCombinesWithLeftReverseFkOperand) {
    auto query =
            this->qs()
                    .where(fields::RfPerson.id == 3)
                    .union_all(this->qs().template left_join<fields::RfPerson.tasks>().where(fields::RfPerson.id > 0));
    expect_keys(query, &RfPerson::id, {1, 2, 3, 3});
}

// #1047: RfPerson has a container for tasks but none for memos, so the joined set cannot select();
// it is still an operand, on either side. Only Bob(2) has both a task and a memo.
TYPED_TEST(SetOpReverseFkOperandMultiplicityTest, PartialContainerOperandCombinesWithPlainOperand) {
    ASSERT_TRUE((storm::test::ensure_tables<TypeParam, RfMemo>()));
    RfMemo const memo{.body = "M1", .author = {.id = 2}};
    ASSERT_TRUE((QuerySet<RfMemo, TypeParam>{}).insert(memo).execute().has_value());

    auto partial = this->qs().template join<fields::RfPerson.tasks, fields::RfMemo.author>();
    auto plain   = this->qs().where(fields::RfPerson.id == 3);
    auto left    = partial.union_(plain);
    expect_keys(left, &RfPerson::id, {2, 3});
    auto right = plain.union_(partial);
    expect_keys(right, &RfPerson::id, {2, 3});
}

// The operand selects RfPerson's columns only, under DISTINCT: one row per base entity.
TYPED_TEST(SetOpReverseFkOperandMultiplicityTest, OperandSelectsDistinctBaseColumns) {
    auto query = this->qs().template join<fields::RfPerson.tasks>().union_(this->qs());
    EXPECT_TRUE(query.sql().starts_with(R"(SELECT DISTINCT t1."id", t1."name", t1."age" FROM "rfperson" t1 )"))
            << query.sql();
}

// #1019: an operand over several reverse-FK relations chains every one of them, as the
// many-to-many operand does. Ann(1)→pets[Rex, Tom] cars[Audi, BMW], Ben(2)→[Rex] [],
// Cat(3)→[] [Audi], Dan(4)→[] [].
template <typename ConnType>
class SetOpReverseFkRelationsTest : public StormTestFixture<SoHost, ConnType, SoPet, SoCar> {
  public:
    // A query set takes the default connection when it is constructed, so after SetUp.
    static auto qs() -> QuerySet<SoHost, ConnType> {
        return {};
    }

  protected:
    auto on_after_setup(const std::shared_ptr<ConnType>& /*conn*/) -> void override {
        std::vector<SoHost> const hosts = {{.name = "Ann"}, {.name = "Ben"}, {.name = "Cat"}, {.name = "Dan"}};
        std::vector<SoPet> const  pets  = {
                {.nick = "Rex", .host = {.id = 1}},
                {.nick = "Tom", .host = {.id = 1}},
                {.nick = "Rex", .host = {.id = 2}},
        };
        std::vector<SoCar> const cars = {
                {.brand = "Audi", .host = {.id = 1}},
                {.brand = "BMW", .host = {.id = 1}},
                {.brand = "Audi", .host = {.id = 3}},
        };
        ASSERT_TRUE((QuerySet<SoHost, ConnType>{}).insert(std::span<const SoHost>(hosts)).execute().has_value());
        ASSERT_TRUE((QuerySet<SoPet, ConnType>{}).insert(std::span<const SoPet>(pets)).execute().has_value());
        ASSERT_TRUE((QuerySet<SoCar, ConnType>{}).insert(std::span<const SoCar>(cars)).execute().has_value());
    }
};

TYPED_TEST_SUITE(SetOpReverseFkRelationsTest, DatabaseTypes);

// An inner join over several relations keeps the hosts present in every one of them, once.
TYPED_TEST(SetOpReverseFkRelationsTest, InnerOperandDropsEntitiesEmptyInAnyRelation) {
    auto query = this->qs().template join<fields::SoHost.pets, fields::SoHost.cars>().union_all(
            this->qs().where(fields::SoHost.id == 4)
    );
    expect_keys(query, &SoHost::id, {1, 4});
}

// The reference for the operands here: select() over the same joins returns the same hosts.
TYPED_TEST(SetOpReverseFkRelationsTest, SelectReturnsTheEntitiesTheOperandKeeps) {
    auto inner = this->qs().template join<fields::SoHost.pets, fields::SoHost.cars>().select();
    expect_keys(inner, &SoHost::id, {1});
    auto left = this->qs().template left_join<fields::SoHost.pets, fields::SoHost.cars>().select();
    expect_keys(left, &SoHost::id, {1, 2, 3, 4});
}

TYPED_TEST(SetOpReverseFkRelationsTest, LeftOperandKeepsEveryEntityOnce) {
    auto query = this->qs()
                         .where(fields::SoHost.id == 4)
                         .union_all(this->qs().template left_join<fields::SoHost.pets, fields::SoHost.cars>());
    expect_keys(query, &SoHost::id, {1, 2, 3, 4, 4});
}

TYPED_TEST(SetOpReverseFkRelationsTest, WhereOnSecondRelationSelectsBaseEntities) {
    auto query = this->qs()
                         .template join<fields::SoHost.pets, fields::SoHost.cars>()
                         .where(fields::SoCar.brand == "BMW")
                         .union_all(this->qs().where(fields::SoHost.id == 4));
    expect_keys(query, &SoHost::id, {1, 4});
}

TYPED_TEST(SetOpReverseFkRelationsTest, WhereOnSecondRelationOfLeftOperand) {
    auto query = this->qs()
                         .template left_join<fields::SoHost.pets, fields::SoHost.cars>()
                         .where(fields::SoCar.brand == "Audi")
                         .except_(this->qs().where(fields::SoHost.id == 1));
    expect_keys(query, &SoHost::id, {3});
}

// The parameters of both operands bind in text order: first and second relation, then base.
TYPED_TEST(SetOpReverseFkRelationsTest, WhereOnEveryRelationBindsInOrder) {
    auto query = this->qs()
                         .template left_join<fields::SoHost.pets, fields::SoHost.cars>()
                         .where(fields::SoPet.nick == "Tom" && fields::SoCar.brand == "BMW" && fields::SoHost.id < 3)
                         .union_all(this->qs().template left_join<fields::SoHost.cars, fields::SoHost.pets>().where(
                                 fields::SoCar.brand == "Audi" && fields::SoHost.id > 1
                         ));
    expect_keys(query, &SoHost::id, {1, 3});
}

TYPED_TEST(SetOpReverseFkRelationsTest, IntersectComparesBaseEntities) {
    auto query = this->qs()
                         .where(fields::SoHost.id < 4)
                         .intersect_(this->qs().template join<fields::SoHost.pets, fields::SoHost.cars>());
    expect_keys(query, &SoHost::id, {1});
}

TYPED_TEST(SetOpReverseFkRelationsTest, OperandJoinsEveryRelation) {
    auto query = this->qs().template join<fields::SoHost.pets, fields::SoHost.cars>().union_(this->qs());
    EXPECT_TRUE(query.sql().starts_with(
            R"(SELECT DISTINCT t1."id", t1."name" FROM "sohost" t1 )"
            R"(INNER JOIN "sopet" t2 ON t2."host_id" = t1."id" )"
            R"(INNER JOIN "socar" t3 ON t3."host_id" = t1."id" UNION )"
    )) << query.sql();
}

// Cross-model FK selectors need no container on the base model; two FKs of one owner join
// that owner twice. Ann wrote bugs 1 and 2 and reviewed 3, Ben reviewed 1 and 2, Cat wrote 3.
template <typename ConnType> class SetOpReverseFkSelectorsTest : public StormTestFixture<RfReporter, ConnType, RfBug> {
  protected:
    auto on_after_setup(const std::shared_ptr<ConnType>& /*conn*/) -> void override {
        std::vector<RfReporter> const reporters = {{.name = "Ann"}, {.name = "Ben"}, {.name = "Cat"}};
        std::vector<RfBug> const      bugs      = {
                {.summary = "B1", .author = {.id = 1}, .reviewer = {.id = 2}},
                {.summary = "B2", .author = {.id = 1}, .reviewer = {.id = 2}},
                {.summary = "B3", .author = {.id = 3}, .reviewer = {.id = 1}},
        };
        ASSERT_TRUE(
                (QuerySet<RfReporter, ConnType>{}).insert(std::span<const RfReporter>(reporters)).execute().has_value()
        );
        ASSERT_TRUE((QuerySet<RfBug, ConnType>{}).insert(std::span<const RfBug>(bugs)).execute().has_value());
    }
};

TYPED_TEST_SUITE(SetOpReverseFkSelectorsTest, DatabaseTypes);

TYPED_TEST(SetOpReverseFkSelectorsTest, OperandOverTwoForeignKeysOfOneOwner) {
    QuerySet<RfReporter, TypeParam> qs;
    auto                            query = qs.template join<fields::RfBug.author, fields::RfBug.reviewer>().union_all(
            qs.where(fields::RfReporter.id == 2)
    );
    expect_keys(query, &RfReporter::id, {1, 2});
}

// Trips (1, 1) and (1, 2) share a key part. Only (1, 1) has a ticket.
template <typename ConnType>
class SetOpReverseFkCompositeKeyTest : public StormTestFixture<SoTrip, ConnType, SoStop, SoTicket> {
  protected:
    auto on_after_setup(const std::shared_ptr<ConnType>& /*conn*/) -> void override {
        std::vector<SoTrip> const trips = {{.year = 1, .number = 1}, {.year = 1, .number = 2}};
        std::vector<SoStop> const stops =
                {{.stop_trip = {.year = 1, .number = 1}}, {.stop_trip = {.year = 1, .number = 2}}};
        std::vector<SoTicket> const tickets = {{.ticket_trip = {.year = 1, .number = 1}}};
        ASSERT_TRUE((QuerySet<SoTrip, ConnType>{}).insert(std::span<const SoTrip>(trips)).execute().has_value());
        ASSERT_TRUE((QuerySet<SoStop, ConnType>{}).insert(std::span<const SoStop>(stops)).execute().has_value());
        ASSERT_TRUE((QuerySet<SoTicket, ConnType>{}).insert(std::span<const SoTicket>(tickets)).execute().has_value());
    }
};

TYPED_TEST_SUITE(SetOpReverseFkCompositeKeyTest, DatabaseTypes);

TYPED_TEST(SetOpReverseFkCompositeKeyTest, EveryRelationMatchesAllKeyParts) {
    QuerySet<SoTrip, TypeParam> qs;
    auto query = qs.template join<fields::SoStop.stop_trip, fields::SoTicket.ticket_trip>().union_all(
            qs.where(fields::SoTrip.number == 3)
    );
    expect_keys(query, &SoTrip::number, {1});
}

// ── count() / distinct() / values() / group_by() over several reverse-FK relations (#1041) ──
// They run over the same chained join as the operands above, but without DISTINCT: one row per
// (base, related, related) tuple. In the data above Ann has 2 pets x 2 cars = 4 tuples.

namespace {

    // Each relation once: two selectors that name one foreign key would join its owner twice on it.
    static_assert(JoinableFields<SoHost, ^^SoPet::host, ^^SoCar::host>, "same member name, different owners");
    static_assert(!JoinableFields<SoHost, ^^SoPet::host, ^^SoPet::host>);
    static_assert(!JoinableFields<SoHost, ^^SoHost::pets, ^^SoPet::host>, "a container and its own foreign key");

    template <typename Aggregate> auto expect_count(Aggregate aggregate, std::int64_t expected) -> void {
        auto result = aggregate.execute();
        ASSERT_TRUE(result.has_value()) << result.error().message() << " SQL: " << aggregate.sql();
        EXPECT_EQ(*result, expected) << " SQL: " << aggregate.sql();
    }

    template <typename Projection, typename Value>
    auto expect_values(Projection projection, const std::vector<Value>& expected) -> void {
        auto result = projection.execute();
        ASSERT_TRUE(result.has_value()) << result.error().message() << " SQL: " << projection.sql();
        std::vector<Value> values(result->begin(), result->end());
        std::ranges::sort(values);
        EXPECT_EQ(values, expected) << " SQL: " << projection.sql();
    }

} // namespace

template <typename ConnType> class ReverseFkRelationsAggregateTest : public SetOpReverseFkRelationsTest<ConnType> {};

TYPED_TEST_SUITE(ReverseFkRelationsAggregateTest, DatabaseTypes);

TYPED_TEST(ReverseFkRelationsAggregateTest, CountCountsTuplesOfEveryRelation) {
    // Ann only: Ben has no car, Cat no pet, Dan neither.
    expect_count(this->qs().template join<fields::SoHost.pets, fields::SoHost.cars>().count(), 4);
    // LEFT keeps those three with one row each.
    expect_count(this->qs().template left_join<fields::SoHost.pets, fields::SoHost.cars>().count(), 7);
}

TYPED_TEST(ReverseFkRelationsAggregateTest, CountThroughCrossModelSelectors) {
    expect_count(this->qs().template join<fields::SoPet.host, fields::SoCar.host>().count(), 4);
    expect_count(this->qs().template left_join<fields::SoPet.host, fields::SoCar.host>().count(), 7);
    // A container and a selector of another model in one call.
    expect_count(this->qs().template join<fields::SoHost.pets, fields::SoCar.host>().count(), 4);
}

TYPED_TEST(ReverseFkRelationsAggregateTest, CountWithWhereOnAnyJoinedModel) {
    auto inner = this->qs().template join<fields::SoHost.pets, fields::SoHost.cars>();
    expect_count(inner.where(fields::SoCar.brand == "BMW").count(), 2);
    expect_count(inner.where(fields::SoPet.nick == "Rex" && fields::SoCar.brand == "BMW").count(), 1);
    expect_count(inner.where(fields::SoHost.id > 1).count(), 0);
    auto left = this->qs().template left_join<fields::SoHost.pets, fields::SoHost.cars>();
    expect_count(left.where(fields::SoCar.brand == "Audi").count(), 3); // Ann twice, Cat
    expect_count(left.where(fields::SoHost.id > 1).count(), 3);
}

TYPED_TEST(ReverseFkRelationsAggregateTest, DistinctKeepsEntitiesTheJoinKeeps) {
    using Names = std::vector<std::string>;
    auto inner  = this->qs().template join<fields::SoHost.pets, fields::SoHost.cars>();
    expect_values(inner.template distinct<fields::SoHost.name>(), Names{"Ann"});
    expect_values(inner.distinct(), std::vector<int>{1});
    auto left = this->qs().template left_join<fields::SoHost.pets, fields::SoHost.cars>();
    expect_values(left.template distinct<fields::SoHost.name>(), Names{"Ann", "Ben", "Cat", "Dan"});
    expect_values(
            left.where(fields::SoCar.brand == "Audi").template distinct<fields::SoHost.name>(), Names{"Ann", "Cat"}
    );
}

TYPED_TEST(ReverseFkRelationsAggregateTest, ValuesKeepsOneRowPerTuple) {
    expect_values(
            this->qs().template join<fields::SoHost.pets, fields::SoHost.cars>().template values<fields::SoHost.id>(),
            std::vector<int>{1, 1, 1, 1}
    );
}

TYPED_TEST(ReverseFkRelationsAggregateTest, GroupByCountsTuplesPerEntity) {
    auto result = this->qs()
                          .template left_join<fields::SoHost.pets, fields::SoHost.cars>()
                          .template order_by<fields::SoHost.id>()
                          .template group_by<fields::SoHost.id>()
                          .count()
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    std::vector<std::int64_t> counts;
    for (const auto& row : *result) {
        counts.emplace_back(std::get<1>(row));
    }
    EXPECT_EQ(counts, (std::vector<std::int64_t>{4, 1, 1, 1}));
}

TYPED_TEST(ReverseFkRelationsAggregateTest, CountSqlJoinsEveryRelation) {
    auto query = this->qs().template join<fields::SoHost.pets, fields::SoHost.cars>().where(fields::SoHost.id > 1);
    EXPECT_EQ(
            query.count().sql(),
            R"(SELECT COUNT(*) FROM "sohost" t1 INNER JOIN "sopet" t2 ON t2."host_id" = t1."id" )"
            R"(INNER JOIN "socar" t3 ON t3."host_id" = t1."id" WHERE t1."id" > ?)"
    );
}

// Two foreign keys of one owner join it twice, once per key.
template <typename ConnType> class ReverseFkSelectorsAggregateTest : public SetOpReverseFkSelectorsTest<ConnType> {};

TYPED_TEST_SUITE(ReverseFkSelectorsAggregateTest, DatabaseTypes);

TYPED_TEST(ReverseFkSelectorsAggregateTest, CountOverTwoForeignKeysOfOneOwner) {
    QuerySet<RfReporter, TypeParam> qs;
    expect_count(qs.template join<fields::RfBug.author, fields::RfBug.reviewer>().count(), 2);      // Ann: 2 x 1
    expect_count(qs.template left_join<fields::RfBug.author, fields::RfBug.reviewer>().count(), 5); // + Ben 2, Cat 1
}

template <typename ConnType>
class ReverseFkCompositeKeyAggregateTest : public SetOpReverseFkCompositeKeyTest<ConnType> {};

TYPED_TEST_SUITE(ReverseFkCompositeKeyAggregateTest, DatabaseTypes);

TYPED_TEST(ReverseFkCompositeKeyAggregateTest, EveryRelationMatchesAllKeyParts) {
    QuerySet<SoTrip, TypeParam> qs;
    auto                        joined = qs.template join<fields::SoStop.stop_trip, fields::SoTicket.ticket_trip>();
    expect_count(joined.count(), 1);
    expect_values(joined.template distinct<fields::SoTrip.number>(), std::vector<int>{1});
}

// NOLINTEND(misc-const-correctness)
