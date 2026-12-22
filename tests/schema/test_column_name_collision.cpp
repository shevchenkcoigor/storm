#include <gtest/gtest.h>
#include <meta>

import storm_model;
import storm_orm_model_concepts;
import storm_orm_statements_base;
import std;

#include "test_base_statement_probe.h" // NOSONAR cpp:S954 — needs the imports above
using storm::fk;
using storm::many_to_many;
using storm::primary;
using storm::primary_part;
using storm::orm::statements::ModelColumnNamesUnique;

// ── #918: ModelColumnNamesUnique<T> ──────────────────────────────────────────
// Distinct C++ members can map to one SQL column: an FK member gets an "_id" (or
// "_<part>") suffix, and every identifier is lowercased. Without the concept the model
// compiled and CREATE TABLE failed at runtime with a duplicate column name.

namespace {
    struct CollisionOwner {
        [[= primary]] int id{};
        std::string       name;
    };

    struct CollisionKeyPair {
        [[= primary_part]] int a{};
        [[= primary_part]] int b{};
        int                    payload{};
    };

    // --- Invalid: FK `owner` is the column "owner_id" ---
    struct FkSuffixCollision {
        [[= primary]] int         id{};
        [[= fk<>]] CollisionOwner owner;
        int                       owner_id{};
    };

    // --- Invalid: same, declared in the other order and through a nullable FK ---
    struct NullableFkSuffixCollision {
        [[= primary]] int                        id{};
        int                                      owner_id{};
        [[= fk<>]] std::optional<CollisionOwner> owner;
    };

    // --- Invalid: differ only in case ---
    struct CaseCollision {
        [[= primary]] int id{};
        int               Id{};
    };

    // --- Invalid: only the lowercased FK name collides ---
    struct FkCaseCollision {
        [[= primary]] int         id{};
        [[= fk<>]] CollisionOwner Owner_;
        int                       owner__ID{};
    };

    // --- Invalid: composite FK `pair` is "pair_a", "pair_b"; the SECOND part collides ---
    struct CompositeFkPartCollision {
        [[= primary]] int           id{};
        [[= fk<>]] CollisionKeyPair pair;
        int                         pair_b{};
    };

    // --- Invalid: same through a nullable composite FK ---
    struct NullableCompositeFkPartCollision {
        [[= primary]] int                          id{};
        [[= fk<>]] std::optional<CollisionKeyPair> pair;
        int                                        pair_a{};
    };

    // --- Invalid: 64 bytes each, differing only in the last — PostgreSQL keeps 63 ---
    struct TruncationCollision {
        [[= primary]] int id{};
        int               column_name_whose_first_sixty_three_bytes_match_another_column_1{};
        int               column_name_whose_first_sixty_three_bytes_match_another_column_2{};
    };

    // --- Valid: 63 bytes each, differing only in the last — nothing is cut ---
    struct LimitLengthNames {
        [[= primary]] int id{};
        int               column_name_whose_first_sixty_three_bytes_match_another_column1{};
        int               column_name_whose_first_sixty_three_bytes_match_another_column2{};
    };

    // A composite key whose part is itself an FK: its own column is "owner_id", but an FK to
    // this model names that part "<member>_owner", without "_id".
    struct CollisionFkPartKey {
        [[= primary_part]][[= fk<>]] CollisionOwner owner;
        [[= primary_part]] int                      line{};
        int                                         payload{};
    };

    // --- Invalid: "key_owner" is the FK part's column ---
    struct FkPartOfTargetCollision {
        [[= primary]] int             id{};
        [[= fk<>]] CollisionFkPartKey key;
        int                           key_owner{};
    };

    // --- Valid: no column is named "key_owner_id" ---
    struct FkPartOfTargetNoIdSuffix {
        [[= primary]] int             id{};
        [[= fk<>]] CollisionFkPartKey key;
        int                           key_owner_id{};
    };

    // --- Valid: two FKs to one model ---
    struct TwoFksSameTarget {
        [[= primary]] int         id{};
        [[= fk<>]] CollisionOwner owner;
        [[= fk<>]] CollisionOwner reviewer;
    };

    // --- Valid: a composite FK has no "<member>_id" column, and "pair" itself is free ---
    struct CompositeFkNoIdColumn {
        [[= primary]] int           id{};
        [[= fk<>]] CollisionKeyPair pair;
        int                         pair_id{};
        int                         pair_payload{};
    };

    // --- Valid: a relation container is not a column, so its name cannot collide ---
    struct RelationNameIsNotAColumn {
        [[= primary]] int                                id{};
        [[= many_to_many<>]] std::vector<CollisionOwner> Owners;
        int                                              owners{};
    };

    static_assert(!ModelColumnNamesUnique<FkSuffixCollision>, "owner -> owner_id collides with owner_id");
    static_assert(!ModelColumnNamesUnique<NullableFkSuffixCollision>, "a nullable FK gets the same suffix");
    static_assert(!ModelColumnNamesUnique<CaseCollision>, "id/Id collide after lowercasing");
    static_assert(!ModelColumnNamesUnique<FkCaseCollision>, "suffix and lowercasing combine");
    static_assert(!ModelColumnNamesUnique<CompositeFkPartCollision>, "every composite FK column is checked");
    static_assert(!ModelColumnNamesUnique<NullableCompositeFkPartCollision>, "nullable composite FK is unwrapped");
    static_assert(!ModelColumnNamesUnique<TruncationCollision>, "equal in the 63 bytes PostgreSQL keeps");
    static_assert(ModelColumnNamesUnique<LimitLengthNames>, "63-byte names are compared whole");
    static_assert(!ModelColumnNamesUnique<FkPartOfTargetCollision>, "an FK part is named <member>_<part>");
    static_assert(ModelColumnNamesUnique<FkPartOfTargetNoIdSuffix>, "an FK part gets no _id");
    static_assert(ModelColumnNamesUnique<TwoFksSameTarget>);
    static_assert(ModelColumnNamesUnique<CompositeFkNoIdColumn>);
    static_assert(ModelColumnNamesUnique<RelationNameIsNotAColumn>);
    static_assert(ModelColumnNamesUnique<CollisionKeyPair>);
} // namespace

// The concept must be on the BaseStatement<T> constraint list, not merely defined.
static_assert(!base_statement_instantiable<FkSuffixCollision>, "a duplicate column must block statements");
static_assert(!base_statement_instantiable<CaseCollision>, "a duplicate column must block statements");
static_assert(!base_statement_instantiable<CompositeFkPartCollision>, "a duplicate column must block statements");
static_assert(base_statement_instantiable<CompositeFkNoIdColumn>, "a valid model must back a statement");

TEST(ColumnNameCollisionTest, ConceptIsEnforcedAtCompileTime) {
    EXPECT_FALSE(ModelColumnNamesUnique<FkSuffixCollision>);
    EXPECT_TRUE(ModelColumnNamesUnique<TwoFksSameTarget>);
}
