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
// result, so the multiplicity of every base entity is part of it.

import storm;
import std;

using storm::QuerySet;

#include "test_fixture.h"
#include "test_m2m_models.h"        // NOSONAR cpp:S954 — Student/Course/Member/Club + seeders
#include "test_reverse_fk_models.h" // NOSONAR cpp:S954 — RfPerson/RfTask + seed_rf_people

namespace fields {
    inline constexpr auto Course = storm::fields_of<::Course>;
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

// The operand selects RfPerson's columns only, under DISTINCT: one row per base entity.
TYPED_TEST(SetOpReverseFkOperandMultiplicityTest, OperandSelectsDistinctBaseColumns) {
    auto query = this->qs().template join<fields::RfPerson.tasks>().union_(this->qs());
    EXPECT_TRUE(query.sql().starts_with(R"(SELECT DISTINCT t1."id", t1."name", t1."age" FROM "rfperson" t1 )"))
            << query.sql();
}

// NOLINTEND(misc-const-correctness)
