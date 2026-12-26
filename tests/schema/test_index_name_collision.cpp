#include <gtest/gtest.h>
#include <meta>

#include "test_db_helpers.h"

import storm;
import storm_orm_model_concepts; // ModelIndexNamesValid — not re-exported by `storm`
import std;

#include "test_fixture.h" // NOSONAR cpp:S954

using storm::Index;
using storm::QuerySet;
using storm::UniqueIndex;
using storm::orm::statements::ModelIndexNamesValid;

// ── #1026: ModelIndexNamesValid<T> ───────────────────────────────────────────
// Storm creates indexes with IF NOT EXISTS, the automatic per-field ones first. A declared
// Index<>/UniqueIndex<> with an already used name was therefore silently skipped: duplicate
// rows were accepted and ON CONFLICT failed at runtime. Such a model is now rejected at
// compile time; the runtime tests below run the DDL of the legal neighbouring shapes.

// ── Rejected models ──────────────────────────────────────────────────────────

struct IndexLine {
    [[= storm::primary_part]] int order_id{};
    [[= storm::primary_part]] int product_id{};
};

struct IndexOwner {
    [[= storm::primary_assigned]] int id{};
};

namespace {
    // The automatic index of a composite FK is named after the bare member.
    struct CompositeFkClash {
        [[= storm::primary]] int    id{};
        [[= storm::fk<>]] IndexLine line;
        using storm_indexes = std::tuple<UniqueIndex<^^CompositeFkClash::line>>;
    };

    struct OptionalCompositeFkClash {
        [[= storm::primary]] int                   id{};
        [[= storm::fk<>]] std::optional<IndexLine> line;
        using storm_indexes = std::tuple<UniqueIndex<^^OptionalCompositeFkClash::line>>;
    };

    struct IndexedClash {
        [[= storm::primary]] int id{};
        [[= storm::indexed]] int code{};
        using storm_indexes = std::tuple<UniqueIndex<^^IndexedClash::code>>;
    };

    struct UniqueClash {
        [[= storm::primary]] int id{};
        [[= storm::unique]] int  code{};
        using storm_indexes = std::tuple<Index<^^UniqueClash::code>>;
    };

    // "idx_<table>_a_b" is both the pair (a, b) and the member a_b.
    struct JoinedNameClash {
        [[= storm::primary]] int id{};
        int                      a{};
        int                      b{};
        [[= storm::indexed]] int a_b{};
        using storm_indexes = std::tuple<UniqueIndex<^^JoinedNameClash::a, ^^JoinedNameClash::b>>;
    };

    // The declared name meets a single-column FK's "_id" name.
    struct FkIdSuffixClash {
        [[= storm::primary]] int     id{};
        [[= storm::fk<>]] IndexOwner owner;
        using storm_indexes = std::tuple<UniqueIndex<^^FkIdSuffixClash::owner, ^^FkIdSuffixClash::id>>;
    };

    struct TwoDeclaredClash {
        [[= storm::primary]] int id{};
        int                      code{};
        using storm_indexes = std::tuple<Index<^^TwoDeclaredClash::code>, UniqueIndex<^^TwoDeclaredClash::code>>;
    };

    // Two automatic indexes: the columns differ ("line" vs "line_order_id", …), the
    // lowercased index names do not.
    struct TwoAutomaticClash {
        [[= storm::primary]] int    id{};
        [[= storm::fk<>]] IndexLine line;
        [[= storm::indexed]] int    Line{};
    };

    // Three names; the equal ones are the first automatic and the last declared index.
    struct DistantClash {
        [[= storm::primary]] int id{};
        [[= storm::indexed]] int code{};
        [[= storm::unique]] int  other{};
        using storm_indexes = std::tuple<Index<^^DistantClash::id, ^^DistantClash::other>, Index<^^DistantClash::code>>;
    };

    // Two composite FKs whose member names differ only in case.
    struct TwoFkCaseClash {
        [[= storm::primary]] int    id{};
        [[= storm::fk<>]] IndexLine line;
        [[= storm::fk<>]] IndexLine LINE;
    };

    // One automatic index and an `indexed` relation container, which creates none.
    struct OneIndexBesideRelation {
        [[= storm::primary]] int                                                id{};
        [[= storm::indexed]] int                                                Tags{};
        [[= storm::indexed]][[= storm::many_to_many<>]] std::vector<IndexOwner> tags;
    };

    // An `indexed` primary key gets no automatic index, so the declared one is alone.
    struct IndexedKeyOnly {
        [[= storm::primary]][[= storm::indexed]] int id{};
        using storm_indexes = std::tuple<Index<^^IndexedKeyOnly::id>>;
    };

    // Equal in the 63 bytes PostgreSQL keeps; they differ in byte 64.
    struct Cut {
        [[= storm::primary]] int id{};
        [[= storm::indexed]] int member_name_that_makes_the_whole_index_name_64_bytes_xx1{};
        int                      member_name_that_makes_the_whole_index_name_64_bytes_xx2{};
        using storm_indexes = std::tuple<Index<^^Cut::member_name_that_makes_the_whole_index_name_64_bytes_xx2>>;
    };

    // Boundary: one byte shorter, so the differing byte is kept.
    struct Fit {
        [[= storm::primary]] int id{};
        [[= storm::indexed]] int member_name_that_makes_the_whole_index_name_63_bytes_x1{};
        int                      member_name_that_makes_the_whole_index_name_63_bytes_x2{};
        using storm_indexes = std::tuple<Index<^^Fit::member_name_that_makes_the_whole_index_name_63_bytes_x2>>;
    };

    // A relation container is not a column: its `indexed` tag creates no index.
    struct IndexedRelation {
        [[= storm::primary]] int                                                id{};
        [[= storm::indexed]][[= storm::many_to_many<>]] std::vector<IndexOwner> tags_all;
        int                                                                     tags{};
        int                                                                     all{};
        using storm_indexes = std::tuple<Index<^^IndexedRelation::tags, ^^IndexedRelation::all>>;
    };

    namespace elsewhere {
        struct Target {
            [[= storm::primary]] int id{};
        };
    } // namespace elsewhere

    using elsewhere::Target;

    // An FK whose type is named through a using-declaration: reading that type's members
    // straight from the member's reflection crashes clang-p2996 (see column_span_of).
    struct FkThroughUsing {
        [[= storm::primary]] int id{};
        [[= storm::fk<>]] Target target;
        using storm_indexes = std::tuple<UniqueIndex<^^FkThroughUsing::target>>;
    };

    // The external trait form.
    struct TraitClash {
        [[= storm::primary]] int id{};
        [[= storm::indexed]] int code{};
    };
} // namespace

template <> struct storm::Indexes<TraitClash> {
    using type = std::tuple<UniqueIndex<^^TraitClash::code>>;
};

// ── Accepted models ──────────────────────────────────────────────────────────

// "idx_…_owner_id" (automatic) next to "idx_…_owner" (declared).
struct SingleFkUnique {
    [[= storm::primary]] int     id{};
    [[= storm::fk<>]] IndexOwner owner;
    using storm_indexes = std::tuple<UniqueIndex<^^SingleFkUnique::owner>>;
};

struct PlainFieldUnique {
    [[= storm::primary]] int id{};
    int                      code{};
    using storm_indexes = std::tuple<UniqueIndex<^^PlainFieldUnique::code>>;
};

struct TraitFieldUnique {
    [[= storm::primary]] int id{};
    int                      code{};
};

template <> struct storm::Indexes<TraitFieldUnique> {
    using type = std::tuple<UniqueIndex<^^TraitFieldUnique::code>>;
};

// A composite FK and an indexed field, each only PART of a declared index.
struct PairUnique {
    [[= storm::primary]] int    id{};
    [[= storm::fk<>]] IndexLine line;
    [[= storm::indexed]] int    code{};
    using storm_indexes = std::
            tuple<UniqueIndex<^^PairUnique::line, ^^PairUnique::code>, Index<^^PairUnique::code, ^^PairUnique::line>>;
};

namespace fields {
    inline constexpr auto SingleFkUnique   = storm::fields_of<::SingleFkUnique>;
    inline constexpr auto PlainFieldUnique = storm::fields_of<::PlainFieldUnique>;
    inline constexpr auto TraitFieldUnique = storm::fields_of<::TraitFieldUnique>;
    inline constexpr auto PairUnique       = storm::fields_of<::PairUnique>;
} // namespace fields

static_assert(!ModelIndexNamesValid<CompositeFkClash>, "composite FK + UniqueIndex over it");
static_assert(!ModelIndexNamesValid<OptionalCompositeFkClash>, "nullable composite FK + UniqueIndex over it");
static_assert(!ModelIndexNamesValid<IndexedClash>, "indexed + UniqueIndex over one field");
static_assert(!ModelIndexNamesValid<UniqueClash>, "unique + Index over one field");
static_assert(!ModelIndexNamesValid<JoinedNameClash>, "UniqueIndex<a, b> + indexed a_b");
static_assert(!ModelIndexNamesValid<FkIdSuffixClash>, "UniqueIndex<owner, id> + automatic owner_id");
static_assert(!ModelIndexNamesValid<TwoDeclaredClash>, "Index + UniqueIndex over one field");
static_assert(!ModelIndexNamesValid<TwoAutomaticClash>, "two automatic indexes, names equal after lowercasing");
static_assert(!ModelIndexNamesValid<Cut>, "names equal within PostgreSQL's 63 bytes");
static_assert(!ModelIndexNamesValid<TraitClash>, "the Indexes<T> trait form is checked too");

static_assert(!ModelIndexNamesValid<DistantClash>, "every pair of names is compared");
static_assert(!ModelIndexNamesValid<TwoFkCaseClash>, "two composite FKs, names equal after lowercasing");

static_assert(ModelIndexNamesValid<IndexOwner>, "a model without indexes");
static_assert(ModelIndexNamesValid<OneIndexBesideRelation>, "one index cannot collide");
static_assert(ModelIndexNamesValid<IndexedKeyOnly>, "a primary key has no automatic index");
static_assert(ModelIndexNamesValid<SingleFkUnique>, "a single-column FK index carries the _id suffix");
static_assert(ModelIndexNamesValid<FkThroughUsing>, "an FK type named through a using-declaration");
static_assert(ModelIndexNamesValid<PlainFieldUnique>, "no automatic index on the field");
static_assert(ModelIndexNamesValid<TraitFieldUnique>, "trait form, no automatic index on the field");
static_assert(ModelIndexNamesValid<PairUnique>, "the same fields in another order give another name");
static_assert(ModelIndexNamesValid<Fit>, "63-byte names that differ in the last byte");
static_assert(ModelIndexNamesValid<IndexedRelation>, "a relation container has no automatic index");

// The gate is on SchemaStatement, the only place that emits an index name. A variable
// template keeps the failed constraint a soft false.
template <class T> constexpr bool schema_instantiable = requires { typename SchemaStatement<T>; };
static_assert(schema_instantiable<SingleFkUnique>);
static_assert(!schema_instantiable<CompositeFkClash>);
static_assert(!schema_instantiable<TraitClash>);

namespace {
    template <typename ConnType> class IndexNameTest : public StormTestFixture<IndexLine, ConnType, IndexOwner> {
      public:
        // Creates Model's table, then checks its declared UniqueIndex over Target... exists:
        // the same row twice is refused and ON CONFLICT over the same columns finds it.
        template <auto... Target, typename Model> static auto expect_unique(const Model& row) -> void {
            auto created = storm::test::ensure_table<Model, ConnType>();
            ASSERT_TRUE(created.has_value()) << created.error().message();
            QuerySet<Model, ConnType> qs;
            ASSERT_TRUE(qs.insert(row).execute().has_value());
            EXPECT_FALSE(qs.insert(row).execute().has_value()) << "duplicate accepted: the unique index is missing";
            auto skipped = qs.insert(row).template on_conflict<Target...>().nothing().execute();
            ASSERT_TRUE(skipped.has_value()) << skipped.error().message();
            EXPECT_FALSE(skipped.value().has_value()) << "ON CONFLICT DO NOTHING inserted a duplicate";
        }
    };
} // namespace

TYPED_TEST_SUITE(IndexNameTest, DatabaseTypes);

TYPED_TEST(IndexNameTest, UniqueIndexOverSingleColumnFkIsCreated) {
    const IndexOwner owner{.id = 7};
    ASSERT_TRUE((QuerySet<IndexOwner, TypeParam>{}.insert(owner).execute().has_value()));
    TestFixture::template expect_unique<fields::SingleFkUnique.owner>(SingleFkUnique{.owner = owner});
}

TYPED_TEST(IndexNameTest, UniqueIndexOverUnindexedFieldIsCreated) {
    TestFixture::template expect_unique<fields::PlainFieldUnique.code>(PlainFieldUnique{.code = 1});
}

TYPED_TEST(IndexNameTest, UniqueIndexFromTraitIsCreated) {
    TestFixture::template expect_unique<fields::TraitFieldUnique.code>(TraitFieldUnique{.code = 1});
}

TYPED_TEST(IndexNameTest, UniqueIndexOverCompositeFkAndIndexedFieldIsCreated) {
    const IndexLine line{.order_id = 5, .product_id = 12};
    ASSERT_TRUE((QuerySet<IndexLine, TypeParam>{}.insert(line).execute().has_value()));
    TestFixture::template expect_unique<fields::PairUnique.line, fields::PairUnique.code>(
            PairUnique{.line = line, .code = 1}
    );
}

// The names themselves are unchanged: an existing database must keep matching them.
TEST(IndexNameSqlTest, NamesAreUnchanged) {
    const auto& single = SchemaStatement<SingleFkUnique>::create_index_sql();
    ASSERT_EQ(single.size(), 2U);
    EXPECT_EQ(single[0], R"(CREATE INDEX IF NOT EXISTS "idx_singlefkunique_owner_id" ON "singlefkunique"("owner_id"))");
    EXPECT_EQ(
            single[1], R"(CREATE UNIQUE INDEX IF NOT EXISTS "idx_singlefkunique_owner" ON "singlefkunique"("owner_id"))"
    );

    const auto& pair = SchemaStatement<PairUnique>::create_index_sql();
    ASSERT_EQ(pair.size(), 4U);
    EXPECT_EQ(
            pair[0],
            R"(CREATE INDEX IF NOT EXISTS "idx_pairunique_line" ON "pairunique"("line_order_id", "line_product_id"))"
    );
    EXPECT_EQ(pair[1], R"(CREATE INDEX IF NOT EXISTS "idx_pairunique_code" ON "pairunique"("code"))");
    EXPECT_EQ(
            pair[2],
            R"(CREATE UNIQUE INDEX IF NOT EXISTS "idx_pairunique_line_code" ON "pairunique"("line_order_id", "line_product_id", "code"))"
    );
    EXPECT_EQ(
            pair[3],
            R"(CREATE INDEX IF NOT EXISTS "idx_pairunique_code_line" ON "pairunique"("code", "line_order_id", "line_product_id"))"
    );
}
