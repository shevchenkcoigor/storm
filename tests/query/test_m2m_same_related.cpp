#include <gtest/gtest.h>
#include <meta>
#include "test_db_helpers.h"

// NOLINTBEGIN(misc-const-correctness)

import storm_defaults;
import storm_db_default_connection;
import storm_db_postgresql;
import storm_db_sqlite;
import storm_model;
import storm_orm_schema;
import storm_orm_statements_insert;
import storm_orm_statements_select;
import std;

#include "test_fixture.h" // NOSONAR cpp:S954

using storm::field_specs_for;
using storm::many_to_many;
using storm::primary;
using storm::orm::schema::Dialect;
using storm::orm::statements::InsertStatement;
using storm::orm::statements::SelectStatement;

// ============================================================================
// Two auto m2m fields on one owner pointing at the SAME related type (#738).
// Each field must own its junction table "<owner>_<field>"; before #738 both
// were named "<owner>_<related>" and shared one table, so links written through
// one field were read back through the other.
// ============================================================================

struct DualSkill {
    [[= primary]] int id{};
    std::string       name;
};

struct DualWorker {
    [[= primary]] int                           id{};
    std::string                                 name;
    [[= many_to_many<>]] std::vector<DualSkill> primary_skills;
    [[= many_to_many<>]] std::vector<DualSkill> secondary_skills;
};

namespace fields {
    inline constexpr auto DualWorker = storm::fields_of<::DualWorker>;
} // namespace fields

TEST(M2MSameRelatedSchemaTest, EachFieldGetsItsOwnJunctionTable) {
    const auto& sqls = SchemaStatement<DualWorker>::junction_table_sqls<Dialect::SQLite>();
    ASSERT_EQ(sqls.size(), 2U);
    EXPECT_TRUE(sqls[0].contains(R"(CREATE TABLE "dualworker_primary_skills" ()")) << sqls[0];
    EXPECT_TRUE(sqls[1].contains(R"(CREATE TABLE "dualworker_secondary_skills" ()")) << sqls[1];
    // Column names are unchanged: "<owner>_id" / "<related>_id".
    EXPECT_TRUE(sqls[0].contains(R"(PRIMARY KEY ("dualworker_id", "dualskill_id"))")) << sqls[0];
    EXPECT_TRUE(sqls[1].contains(R"(PRIMARY KEY ("dualworker_id", "dualskill_id"))")) << sqls[1];
}

TEST(M2MSameRelatedSchemaTest, EachFieldGetsItsOwnJunctionTablePostgres) {
    const auto& sqls = SchemaStatement<DualWorker>::junction_table_sqls<Dialect::PostgreSQL>();
    ASSERT_EQ(sqls.size(), 2U);
    EXPECT_TRUE(sqls[0].contains(R"(CREATE TABLE "dualworker_primary_skills" ()")) << sqls[0];
    EXPECT_TRUE(sqls[1].contains(R"(CREATE TABLE "dualworker_secondary_skills" ()")) << sqls[1];
}

namespace {

    // Inserts one junction row into `"dualworker_<field>"`.
    template <typename ConnType> auto link_skill(std::string_view field, int worker_id, int skill_id) -> void {
        std::string sql{R"(INSERT INTO "dualworker_)"};
        sql += field;
        sql += R"(" ("dualworker_id", "dualskill_id") VALUES ()";
        sql += std::to_string(worker_id);
        sql += ", ";
        sql += std::to_string(skill_id);
        sql += ')';
        auto inserted = storm::db::DefaultConnection<ConnType>::get()->execute(sql);
        ASSERT_TRUE(inserted.has_value()) << sql << ": " << inserted.error().message();
    }

    // Skill names of one container, sorted (the Q2 row order is unspecified).
    auto skill_names(const std::vector<DualSkill>& skills) -> std::vector<std::string> {
        std::vector<std::string> names;
        names.reserve(skills.size());
        for (const auto& s : skills) {
            names.emplace_back(s.name);
        }
        std::ranges::sort(names);
        return names;
    }

    template <std::ranges::range Rows> auto find_worker(Rows& rows, std::string_view name) -> DualWorker* {
        for (auto& w : rows) {
            if (w.name == name) {
                return &w;
            }
        }
        return nullptr;
    }

} // namespace

// Seeds: Ann → primary[Cpp, Sql]   secondary[Go]
//        Ben → primary[Go]         secondary[Cpp, Sql]
//        Cat → primary[Cpp]        secondary[]
// Each field's rows are disjoint per worker, so a shared table would mix them. The
// per-field link totals differ (primary 4, secondary 3), so an aggregate reading the
// wrong junction gives a different number; Cat is empty in secondary only.
template <typename ConnType> class M2MSameRelatedTest : public StormTestFixture<DualWorker, ConnType, DualSkill> {
  public:
    auto on_after_setup(const std::shared_ptr<ConnType>& /*conn*/) -> void override {
        std::vector<DualWorker> const workers = {{.name = "Ann"}, {.name = "Ben"}, {.name = "Cat"}};
        ASSERT_TRUE((InsertStatement<DualWorker, ConnType>{})
                            .query(std::span<const DualWorker>(workers))
                            .execute()
                            .has_value());
        std::vector<DualSkill> const skills = {{.name = "Cpp"}, {.name = "Sql"}, {.name = "Go"}};
        ASSERT_TRUE(
                (InsertStatement<DualSkill, ConnType>{}).query(std::span<const DualSkill>(skills)).execute().has_value()
        );
        link_skill<ConnType>("primary_skills", 1, 1);
        link_skill<ConnType>("primary_skills", 1, 2);
        link_skill<ConnType>("secondary_skills", 1, 3);
        link_skill<ConnType>("primary_skills", 2, 3);
        link_skill<ConnType>("secondary_skills", 2, 1);
        link_skill<ConnType>("secondary_skills", 2, 2);
        link_skill<ConnType>("primary_skills", 3, 1);
    }
};

TYPED_TEST_SUITE(M2MSameRelatedTest, DatabaseTypes);

TYPED_TEST(M2MSameRelatedTest, JoinSqlReadsEachFieldFromItsOwnJunction) {
    auto sql = (SelectStatement<DualWorker, TypeParam>{})
                       .all()
                       .template join<fields::DualWorker.primary_skills, fields::DualWorker.secondary_skills>()
                       .sql();
    EXPECT_TRUE(sql.contains(R"(FROM "dualworker_primary_skills" t2 INNER JOIN "dualskill" t3)")) << sql;
    EXPECT_TRUE(sql.contains(R"(FROM "dualworker_secondary_skills" t2 INNER JOIN "dualskill" t3)")) << sql;
}

TYPED_TEST(M2MSameRelatedTest, BothFieldsLoadOnlyTheirOwnRows) {
    auto rows = (SelectStatement<DualWorker, TypeParam>{})
                        .all()
                        .template join<fields::DualWorker.primary_skills, fields::DualWorker.secondary_skills>()
                        .execute();
    ASSERT_TRUE(rows.has_value()) << rows.error().message();
    // INNER drops Cat: her secondary_skills is empty.
    ASSERT_EQ(rows->size(), 2U);
    EXPECT_EQ(find_worker(*rows, "Cat"), nullptr);

    auto* ann = find_worker(*rows, "Ann");
    ASSERT_NE(ann, nullptr);
    EXPECT_EQ(skill_names(ann->primary_skills), (std::vector<std::string>{"Cpp", "Sql"}));
    EXPECT_EQ(skill_names(ann->secondary_skills), (std::vector<std::string>{"Go"}));

    auto* ben = find_worker(*rows, "Ben");
    ASSERT_NE(ben, nullptr);
    EXPECT_EQ(skill_names(ben->primary_skills), (std::vector<std::string>{"Go"}));
    EXPECT_EQ(skill_names(ben->secondary_skills), (std::vector<std::string>{"Cpp", "Sql"}));
}

TYPED_TEST(M2MSameRelatedTest, PrimaryFieldAloneLoadsOnlyItsRows) {
    auto rows = (SelectStatement<DualWorker, TypeParam>{})
                        .all()
                        .template join<fields::DualWorker.primary_skills>()
                        .execute();
    ASSERT_TRUE(rows.has_value()) << rows.error().message();
    ASSERT_EQ(rows->size(), 3U); // Ann, Ben, Cat — all have primary links
    auto* ann = find_worker(*rows, "Ann");
    ASSERT_NE(ann, nullptr);
    EXPECT_EQ(skill_names(ann->primary_skills), (std::vector<std::string>{"Cpp", "Sql"}));
    EXPECT_TRUE(ann->secondary_skills.empty());
    auto* ben = find_worker(*rows, "Ben");
    ASSERT_NE(ben, nullptr);
    EXPECT_EQ(skill_names(ben->primary_skills), (std::vector<std::string>{"Go"}));
    EXPECT_TRUE(ben->secondary_skills.empty());
    auto* cat = find_worker(*rows, "Cat");
    ASSERT_NE(cat, nullptr);
    EXPECT_EQ(skill_names(cat->primary_skills), (std::vector<std::string>{"Cpp"}));
}

TYPED_TEST(M2MSameRelatedTest, SecondaryFieldAloneLoadsOnlyItsRows) {
    auto rows = (SelectStatement<DualWorker, TypeParam>{})
                        .all()
                        .template join<fields::DualWorker.secondary_skills>()
                        .execute();
    ASSERT_TRUE(rows.has_value()) << rows.error().message();
    ASSERT_EQ(rows->size(), 2U); // INNER drops Cat — no secondary links
    auto* ann = find_worker(*rows, "Ann");
    ASSERT_NE(ann, nullptr);
    EXPECT_EQ(skill_names(ann->secondary_skills), (std::vector<std::string>{"Go"}));
    EXPECT_TRUE(ann->primary_skills.empty());
    auto* ben = find_worker(*rows, "Ben");
    ASSERT_NE(ben, nullptr);
    EXPECT_EQ(skill_names(ben->secondary_skills), (std::vector<std::string>{"Cpp", "Sql"}));
    EXPECT_TRUE(ben->primary_skills.empty());
}

// LEFT keeps every worker and fills each relation independently: Cat comes back
// with her one primary skill and an empty secondary_skills.
TYPED_TEST(M2MSameRelatedTest, LeftJoinBothKeepsWorkerEmptyInOneField) {
    auto rows = (SelectStatement<DualWorker, TypeParam>{})
                        .all()
                        .template left_join<fields::DualWorker.primary_skills, fields::DualWorker.secondary_skills>()
                        .execute();
    ASSERT_TRUE(rows.has_value()) << rows.error().message();
    ASSERT_EQ(rows->size(), 3U);
    auto* cat = find_worker(*rows, "Cat");
    ASSERT_NE(cat, nullptr);
    EXPECT_EQ(skill_names(cat->primary_skills), (std::vector<std::string>{"Cpp"}));
    EXPECT_TRUE(cat->secondary_skills.empty());
    auto* ben = find_worker(*rows, "Ben");
    ASSERT_NE(ben, nullptr);
    EXPECT_EQ(skill_names(ben->primary_skills), (std::vector<std::string>{"Go"}));
    EXPECT_EQ(skill_names(ben->secondary_skills), (std::vector<std::string>{"Cpp", "Sql"}));
}

// The aggregate path (get_complete_sql's chained junction join) counts (worker, skill)
// pairs through ONE field's junction: 4 primary links vs 3 secondary. A shared table
// would give the same total for both.
TYPED_TEST(M2MSameRelatedTest, CountThroughEachFieldReadsItsOwnJunction) {
    auto primary = (SelectStatement<DualWorker, TypeParam>{})
                           .all()
                           .template join<fields::DualWorker.primary_skills>()
                           .count()
                           .execute();
    ASSERT_TRUE(primary.has_value()) << primary.error().message();
    EXPECT_EQ(primary.value(), 4);

    auto secondary = (SelectStatement<DualWorker, TypeParam>{})
                             .all()
                             .template join<fields::DualWorker.secondary_skills>()
                             .count()
                             .execute();
    ASSERT_TRUE(secondary.has_value()) << secondary.error().message();
    EXPECT_EQ(secondary.value(), 3);
}

// Over both fields the aggregate counts cartesian tuples per worker (Ann 2x1, Ben 1x2,
// Cat 1x0) and its SQL chains both junction tables.
TYPED_TEST(M2MSameRelatedTest, CountOverBothFieldsChainsBothJunctions) {
    auto agg = (SelectStatement<DualWorker, TypeParam>{})
                       .all()
                       .template join<fields::DualWorker.primary_skills, fields::DualWorker.secondary_skills>()
                       .count();
    const auto sql = agg.sql();
    EXPECT_TRUE(sql.contains(R"("dualworker_primary_skills")")) << sql;
    EXPECT_TRUE(sql.contains(R"("dualworker_secondary_skills")")) << sql;
    auto count = agg.execute();
    ASSERT_TRUE(count.has_value()) << count.error().message();
    EXPECT_EQ(count.value(), 4);
}

// NOLINTEND(misc-const-correctness)
