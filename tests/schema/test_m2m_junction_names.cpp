#include <gtest/gtest.h>
#include <meta>

import storm_model;
import storm_orm_model_concepts;
import storm_orm_statements_base;
import std;

#include "test_base_statement_probe.h" // NOSONAR cpp:S954 — needs the imports above
using storm::many_to_many;
using storm::many_to_many_through;
using storm::primary;
using storm::orm::statements::ModelM2MJunctionNamesValid;
using storm::orm::statements::ModelM2MNotSelfReferencing;
using storm::orm::statements::table_name_collision;

// ── #738: ModelM2MJunctionNamesValid<T> ──────────────────────────────────────
// An auto many_to_many<> junction is named "<owner>_<field>", lowercased. Two auto
// members whose names collide after lowercasing (`Tags` / `tags`), or whose name is
// cut by PostgreSQL's 63-byte identifier limit, would make the second
// CREATE TABLE IF NOT EXISTS a no-op — both fields sharing one table again, the
// #738 corruption. The concept rejects both shapes; the 63-byte limit is applied
// on SQLite too, so a model is valid or invalid the same way on either backend.

namespace {
    struct JunctionTag {
        [[= primary]] int id{};
        std::string       name;
    };

    struct JunctionThrough;

    // --- Valid: distinct fields to one related type (the #738 model shape) ---
    struct TwoFieldsSameRelated {
        [[= primary]] int                             id{};
        [[= many_to_many<>]] std::vector<JunctionTag> primary_tags;
        [[= many_to_many<>]] std::vector<JunctionTag> secondary_tags;
    };

    // --- Invalid: two members differing only in case → one lowercased table ---
    struct CaseCollidingFields {
        [[= primary]] int                             id{};
        [[= many_to_many<>]] std::vector<JunctionTag> Tags;
        [[= many_to_many<>]] std::vector<JunctionTag> tags;
    };

    // --- Boundary: "junctionlenowner_" (17) + a 46-byte member = exactly 63 → accepted ---
    struct JunctionLenOwner {
        [[= primary]] int                             id{};
        [[= many_to_many<>]] std::vector<JunctionTag> tag_with_a_member_name_exactly_at_the_pg_limit;
    };

    // --- Invalid: "junctionlenover1_" (17) + a 47-byte member = exactly 64 → rejected ---
    struct JunctionLenOver1 {
        [[= primary]] int                             id{};
        [[= many_to_many<>]] std::vector<JunctionTag> tags_with_a_member_name_one_byte_over_the_limit;
    };

    // --- Valid: a through-model member names no auto junction, so it is not checked.
    // "throughonly_" (12) + this 62-byte member = 74 bytes: the concept would REJECT it
    // were it not skipping through members, so this case proves the skip. ---
    struct ThroughOnly {
        [[= primary]] int id{};
        [[= many_to_many_through<JunctionThrough>]] std::vector<JunctionTag>
                through_member_name_long_enough_to_exceed_the_identifier_limit;
    };

    struct JunctionThrough {
        [[= primary]] int             id{};
        [[= storm::fk<>]] ThroughOnly owner;
        [[= storm::fk<>]] JunctionTag tag;
    };

    static_assert(ModelM2MJunctionNamesValid<TwoFieldsSameRelated>, "distinct fields must be accepted");
    static_assert(!ModelM2MJunctionNamesValid<CaseCollidingFields>, "Tags/tags collide after lowercasing");
    static_assert(ModelM2MJunctionNamesValid<JunctionLenOwner>, "a 63-byte junction name must be accepted");
    static_assert(!ModelM2MJunctionNamesValid<JunctionLenOver1>, "a 64-byte junction name must be rejected");
    static_assert(ModelM2MJunctionNamesValid<ThroughOnly>, "a through member is skipped even with a 74-byte name");
    static_assert(ModelM2MJunctionNamesValid<JunctionTag>, "a model without m2m members is trivially valid");
} // namespace

// The gate is load-bearing at the statement layer: every path that names an auto
// junction (SchemaStatement's DDL, the m2m join's Q2 / aggregate SQL) derives from
// BaseStatement<T>, whose constraint list carries the concept.
static_assert(base_statement_instantiable<TwoFieldsSameRelated>, "valid m2m model must back a statement");
static_assert(base_statement_instantiable<JunctionLenOwner>, "63-byte junction name must back a statement");
static_assert(!base_statement_instantiable<CaseCollidingFields>, "case-colliding junction names must block statements");
static_assert(!base_statement_instantiable<JunctionLenOver1>, "a 64-byte junction name must block statements");

// ── #1058: ModelM2MNotSelfReferencing<T> ──────────────────────────────────────
// Both junction columns are named after the related table, so a self-referencing auto
// many_to_many<> would create "selfm2m_id" twice.

namespace {
    struct SelfM2M {
        [[= primary]] int                         id{};
        [[= many_to_many<>]] std::vector<SelfM2M> friends;
    };

    struct SelfM2MPointers {
        [[= primary]] int                                                  id{};
        [[= many_to_many<>]] std::vector<JunctionTag>                      tags;
        [[= many_to_many<>]] std::vector<std::shared_ptr<SelfM2MPointers>> friends;
    };

    // --- Valid here: a through member has no auto junction (the join itself refuses it) ---
    struct SelfThroughLink;
    struct SelfThrough {
        [[= primary]] int                                                    id{};
        [[= many_to_many_through<SelfThroughLink>]] std::vector<SelfThrough> friends;
    };

    static_assert(!ModelM2MNotSelfReferencing<SelfM2M>, "both junction sides are SelfM2M");
    static_assert(
            !ModelM2MNotSelfReferencing<SelfM2MPointers>, "smart pointers are unwrapped, every member is checked"
    );
    static_assert(ModelM2MNotSelfReferencing<TwoFieldsSameRelated>, "an m2m to another model");
    static_assert(ModelM2MNotSelfReferencing<SelfThrough>, "a through member creates no auto junction");
    static_assert(ModelM2MNotSelfReferencing<JunctionTag>, "a model without m2m members");
} // namespace

static_assert(!base_statement_instantiable<SelfM2M>, "a self-referencing m2m must block statements");

// ── #1059: table_name_collision<Models...>() ──────────────────────────────────
// No single model can see that its junction is named like another model's table, so the
// check takes the whole model list. The storm_schema generator static_asserts on it.

namespace {
    struct ClashArticle {
        [[= primary]] int                             id{};
        [[= many_to_many<>]] std::vector<JunctionTag> tags;
    };

    // NOLINTNEXTLINE(readability-identifier-naming) — the name must equal ClashArticle's junction
    struct ClashArticle_tags {
        [[= primary]] int id{};
    };

    // Junction against junction: "clashcross_a_b" from both owners.
    struct ClashCross {
        [[= primary]] int                             id{};
        [[= many_to_many<>]] std::vector<JunctionTag> a_b;
    };

    // NOLINTNEXTLINE(readability-identifier-naming) — "ClashCross_a" + "b" must equal "ClashCross" + "a_b"
    struct ClashCross_a {
        [[= primary]] int                             id{};
        [[= many_to_many<>]] std::vector<JunctionTag> b;
    };

    // Model against model, differing only in case.
    struct JUNCTIONTAG {
        [[= primary]] int id{};
    };

    // 64-byte names that differ in the last byte only: PostgreSQL stores 63 of them.
    struct TableNameOneByteOverTheSixtyThreeByteLimitOfPostgreSqlPaddedXxxA {
        [[= primary]] int id{};
    };
    struct TableNameOneByteOverTheSixtyThreeByteLimitOfPostgreSqlPaddedXxxB {
        [[= primary]] int id{};
    };

    // 63-byte names that differ in the last byte: nothing is cut.
    struct TableNameExactlyAtTheSixtyThreeByteLimitOfPostgreSqlPaddedXxxxA {
        [[= primary]] int id{};
    };
    struct TableNameExactlyAtTheSixtyThreeByteLimitOfPostgreSqlPaddedXxxxB {
        [[= primary]] int id{};
    };

    // Named like the junction ClashThrough would have, if a through member created one.
    // NOLINTNEXTLINE(readability-identifier-naming)
    struct Clashthrough_tags {
        [[= primary]] int id{};
    };
    struct ClashThrough {
        [[= primary]] int                                                    id{};
        [[= many_to_many_through<JunctionThrough>]] std::vector<JunctionTag> tags;
    };

    static_assert(
            table_name_collision<JunctionTag, ClashArticle, ClashArticle_tags>() ==
                    R"(table "clasharticle_tags" is created by both many_to_many<> member ClashArticle::tags and model ClashArticle_tags)",
            "a junction named like another model, with a message naming both"
    );
    static_assert(
            table_name_collision<ClashArticle_tags, JunctionTag, ClashArticle>() ==
                    table_name_collision<JunctionTag, ClashArticle, ClashArticle_tags>(),
            "the model order does not matter"
    );
    static_assert(!table_name_collision<ClashCross, ClashCross_a>().empty(), "two junctions of different owners");
    static_assert(!table_name_collision<JunctionTag, JUNCTIONTAG>().empty(), "two models equal after lowercasing");
    static_assert(
            !table_name_collision<
                     TableNameOneByteOverTheSixtyThreeByteLimitOfPostgreSqlPaddedXxxA,
                     TableNameOneByteOverTheSixtyThreeByteLimitOfPostgreSqlPaddedXxxB>()
                     .empty(),
            "equal once PostgreSQL cuts them to 63 bytes"
    );
    static_assert(
            table_name_collision<
                    TableNameExactlyAtTheSixtyThreeByteLimitOfPostgreSqlPaddedXxxxA,
                    TableNameExactlyAtTheSixtyThreeByteLimitOfPostgreSqlPaddedXxxxB>()
                    .empty(),
            "63 bytes are not cut"
    );
    static_assert(table_name_collision<JunctionTag, ClashArticle, TwoFieldsSameRelated>().empty(), "distinct tables");
    static_assert(
            table_name_collision<ClashThrough, Clashthrough_tags>().empty(), "a through member creates no junction"
    );
    static_assert(table_name_collision<>().empty(), "an empty model list");
} // namespace

TEST(M2MJunctionNamesTest, ConceptIsEnforcedAtCompileTime) {
    EXPECT_TRUE(ModelM2MJunctionNamesValid<TwoFieldsSameRelated>);
    EXPECT_FALSE(ModelM2MJunctionNamesValid<CaseCollidingFields>);
    EXPECT_FALSE(ModelM2MNotSelfReferencing<SelfM2M>);
}

TEST(M2MJunctionNamesTest, TableNameCollisionAcrossModels) {
    constexpr bool collides = !table_name_collision<JunctionTag, ClashArticle, ClashArticle_tags>().empty();
    constexpr bool distinct = table_name_collision<JunctionTag, ClashArticle>().empty();
    EXPECT_TRUE(collides);
    EXPECT_TRUE(distinct);
}
