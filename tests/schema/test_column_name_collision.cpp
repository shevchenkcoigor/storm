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

    // --- Invalid: a const FK member, plain and nullable, refers to the same composite key ---
    struct ConstCompositeFkPartCollision {
        [[= primary]] int                 id{};
        [[= fk<>]] const CollisionKeyPair pair;
        int                               pair_b{};
    };
    struct ConstNullableCompositeFkPartCollision {
        [[= primary]] int                                id{};
        [[= fk<>]] const std::optional<CollisionKeyPair> pair;
        int                                              pair_b{};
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

    // --- Invalid: equal only after BOTH lowercasing and the 63-byte cut ---
    struct CaseTruncationCollision {
        [[= primary]] int id{};
        int               column_name_whose_first_sixty_three_bytes_match_another_column_1{};
        int               Column_name_whose_first_sixty_three_bytes_match_another_COLUMN_2{};
    };

    // --- Invalid: a 62-byte FK member; the cut falls inside its "_id" suffix ---
    struct FkSuffixTruncationCollision {
        [[= primary]] int         id{};
        [[= fk<>]] CollisionOwner fk_member_name_of_sixty_two_bytes_so_that_the_suffix_is_cut_at;
        int                       fk_member_name_of_sixty_two_bytes_so_that_the_suffix_is_cut_at_other{};
    };

    // --- Valid: with a 60-byte FK member "_id" fits into the 63 bytes ---
    struct FkSuffixAtLimit {
        [[= primary]] int         id{};
        [[= fk<>]] CollisionOwner fk_member_name_of_sixty_bytes_so_the_id_suffix_still_fits_xx;
        int                       fk_member_name_of_sixty_bytes_so_the_id_suffix_still_fits_xx_ix{};
    };

    // --- Invalid: "<member>_a" and "<member>_b" of ONE composite FK, cut before the part ---
    struct CompositeFkOwnPartsCollision {
        [[= primary]] int           id{};
        [[= fk<>]] CollisionKeyPair fk_member_name_of_sixty_two_bytes_so_that_the_suffix_is_cut_at;
    };

    // --- Valid: one byte shorter, so the part names survive the cut ---
    struct CompositeFkOwnPartsAtLimit {
        [[= primary]] int           id{};
        [[= fk<>]] CollisionKeyPair fk_member_name_of_sixty_one_bytes_so_a_part_letter_fits_in_xx;
    };

    struct CollisionJoinedPartKey {
        [[= primary_part]] int x{};
        [[= primary_part]] int b_Part{};
        int                    payload{};
    };

    struct CollisionPartKey {
        [[= primary_part]] int y{};
        [[= primary_part]] int part{};
        int                    payload{};
    };

    // --- Invalid: a + b_Part and a_b + part are both "a_b_part" ---
    struct TwoCompositeFksCollision {
        [[= primary]] int                 id{};
        [[= fk<>]] CollisionJoinedPartKey a;
        [[= fk<>]] CollisionPartKey       a_b;
    };

    // --- Invalid: a single-column FK meets a composite one: "a_b_id" ---
    struct CollisionIdPartKey {
        [[= primary_part]] int b_id{};
        [[= primary_part]] int c{};
        int                    payload{};
    };
    struct MixedFksCollision {
        [[= primary]] int             id{};
        [[= fk<>]] CollisionIdPartKey a;
        [[= fk<>]] CollisionOwner     a_b;
    };

    // --- Invalid: the primary key itself is the FK's column ---
    struct FkMeetsPrimaryKey {
        [[= primary]] int         owner_id{};
        [[= fk<>]] CollisionOwner owner;
    };

    // --- Invalid: the colliding pair is neither adjacent nor at either end ---
    struct DistantCollision {
        [[= primary]] int id{};
        int               code{};
        int               alpha{};
        int               beta{};
        int               CODE{};
        int               gamma{};
    };

    // --- Valid: one name is a prefix of another ---
    struct PrefixNames {
        [[= primary]] int id{};
        int               code{};
        int               code_{};
        int               code_1{};
    };

    // --- Valid: only ASCII letters are lowercased ---
    struct NonAsciiCase {
        [[= primary]] int id{};
        int               é{};
        int               É{};
    };

    static_assert(!ModelColumnNamesUnique<CaseTruncationCollision>, "lowercasing and the cut combine");
    static_assert(!ModelColumnNamesUnique<FkSuffixTruncationCollision>, "the cut applies after the _id suffix");
    static_assert(ModelColumnNamesUnique<FkSuffixAtLimit>, "a 63-byte FK column is compared whole");
    static_assert(!ModelColumnNamesUnique<CompositeFkOwnPartsCollision>, "the parts of one FK are compared too");
    static_assert(ModelColumnNamesUnique<CompositeFkOwnPartsAtLimit>, "63-byte part columns are compared whole");
    static_assert(!ModelColumnNamesUnique<TwoCompositeFksCollision>, "names split differently still meet");
    static_assert(!ModelColumnNamesUnique<MixedFksCollision>, "a_b -> a_b_id meets a -> a_b_id");
    static_assert(!ModelColumnNamesUnique<FkMeetsPrimaryKey>, "the primary key is a column like any other");
    static_assert(!ModelColumnNamesUnique<DistantCollision>, "every pair is compared");
    static_assert(ModelColumnNamesUnique<PrefixNames>, "a prefix is another name");
    static_assert(ModelColumnNamesUnique<NonAsciiCase>, "only ASCII is lowercased");
    static_assert(!ModelColumnNamesUnique<FkSuffixCollision>, "owner -> owner_id collides with owner_id");
    static_assert(!ModelColumnNamesUnique<NullableFkSuffixCollision>, "a nullable FK gets the same suffix");
    static_assert(!ModelColumnNamesUnique<CaseCollision>, "id/Id collide after lowercasing");
    static_assert(!ModelColumnNamesUnique<FkCaseCollision>, "suffix and lowercasing combine");
    static_assert(!ModelColumnNamesUnique<CompositeFkPartCollision>, "every composite FK column is checked");
    static_assert(!ModelColumnNamesUnique<NullableCompositeFkPartCollision>, "nullable composite FK is unwrapped");
    static_assert(!ModelColumnNamesUnique<ConstCompositeFkPartCollision>, "const does not hide the key parts");
    static_assert(!ModelColumnNamesUnique<ConstNullableCompositeFkPartCollision>, "nor does const std::optional");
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
