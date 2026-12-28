#include <gtest/gtest.h>
#include "test_db_helpers.h"

// NOLINTBEGIN(misc-const-correctness)

import storm;
import std;

using storm::QuerySet;

#include "test_fixture.h"    // NOSONAR cpp:S954
#include "test_m2m_models.h" // NOSONAR cpp:S954

// ============================================================================
// M2M joins with WHERE / ORDER BY / LIMIT / OFFSET / first / get / rows (#203)
// Seed: Alice(20)→[Math, Physics], Bob(22)→[Math], Carol(25)→[].
// ============================================================================

template <typename ConnType> class M2MModifierTest : public StormTestFixture<Student, ConnType, Course> {
  public:
    auto on_after_setup(const std::shared_ptr<ConnType>& /*conn*/) -> void override {
        storm::test::seed_students<ConnType>();
    }

    // Joined SELECT with a WHERE expression — shared by the operator tests.
    auto names_matching(storm::orm::where::ExpressionVariantPtr expr) -> std::vector<std::string> {
        QuerySet<Student, ConnType> qs;
        auto rows = qs.template join<fields::Student.courses>().where(std::move(expr)).select().execute();
        EXPECT_TRUE(rows.has_value());
        std::vector<std::string> names;
        for (const auto& s : *rows) {
            names.push_back(s.name);
        }
        std::ranges::sort(names);
        return names;
    }
};

TYPED_TEST_SUITE(M2MModifierTest, DatabaseTypes);

using Names = std::vector<std::string>;

TYPED_TEST(M2MModifierTest, WhereFiltersBaseEntities) {
    QuerySet<Student, TypeParam> qs;
    auto rows = qs.template join<fields::Student.courses>().where(fields::Student.age >= 22).select().execute();
    ASSERT_TRUE(rows.has_value()) << rows.error().message();
    // Carol matches the WHERE but has no courses → dropped by INNER join
    ASSERT_EQ(rows->size(), 1U);
    EXPECT_EQ(rows->begin()->name, "Bob");
    ASSERT_EQ(rows->begin()->courses.size(), 1U);
    EXPECT_EQ(rows->begin()->courses[0].title, "Math");
}

TYPED_TEST(M2MModifierTest, WhereAllSixComparisonOperators) {
    EXPECT_EQ(this->names_matching(fields::Student.age == 20), (Names{"Alice"}));
    EXPECT_EQ(this->names_matching(fields::Student.age != 20), (Names{"Bob"}));
    EXPECT_EQ(this->names_matching(fields::Student.age > 20), (Names{"Bob"}));
    EXPECT_EQ(this->names_matching(fields::Student.age >= 20), (Names{"Alice", "Bob"}));
    EXPECT_EQ(this->names_matching(fields::Student.age < 22), (Names{"Alice"}));
    EXPECT_EQ(this->names_matching(fields::Student.age <= 22), (Names{"Alice", "Bob"}));
}

TYPED_TEST(M2MModifierTest, WhereSpecialExpressionsAndLogic) {
    EXPECT_EQ(this->names_matching(fields::Student.age.in(20, 25)), (Names{"Alice"}));
    EXPECT_EQ(this->names_matching(fields::Student.age.between(19, 21)), (Names{"Alice"}));
    EXPECT_EQ(this->names_matching(fields::Student.name.like("B%")), (Names{"Bob"}));
    EXPECT_EQ(
            this->names_matching(fields::Student.name.like("A%") || fields::Student.age == 22), (Names{"Alice", "Bob"})
    );
    EXPECT_EQ(
            this->names_matching(
                    (fields::Student.age >= 20 && fields::Student.age < 22) || fields::Student.name == "Bob"
            ),
            (Names{"Alice", "Bob"})
    );
}

TYPED_TEST(M2MModifierTest, OrderByOrdersStudents) {
    QuerySet<Student, TypeParam> qs;
    auto                         rows = qs.template join<fields::Student.courses>()
                        .template order_by<fields::Student.name, false>()
                        .select()
                        .execute();
    ASSERT_TRUE(rows.has_value()) << rows.error().message();
    ASSERT_EQ(rows->size(), 2U);
    auto it = rows->begin();
    EXPECT_EQ(it->name, "Bob"); // DESC: Bob before Alice
    ++it;
    EXPECT_EQ(it->name, "Alice");
    EXPECT_EQ(it->courses.size(), 2U); // full collection survives ordering
}

TYPED_TEST(M2MModifierTest, LimitLimitsStudentsNotJoinedRows) {
    QuerySet<Student, TypeParam> qs;
    auto                         rows = qs.template join<fields::Student.courses>()
                        .template order_by<fields::Student.name>()
                        .limit(1)
                        .select()
                        .execute();
    ASSERT_TRUE(rows.has_value()) << rows.error().message();
    // LIMIT 1 = one STUDENT (a flat outer LIMIT would have cut Alice's courses)
    ASSERT_EQ(rows->size(), 1U);
    EXPECT_EQ(rows->begin()->name, "Alice");
    EXPECT_EQ(rows->begin()->courses.size(), 2U);
}

TYPED_TEST(M2MModifierTest, OffsetSkipsStudents) {
    QuerySet<Student, TypeParam> qs;
    auto                         rows = qs.template join<fields::Student.courses>()
                        .template order_by<fields::Student.name>()
                        .limit(1)
                        .offset(1)
                        .select()
                        .execute();
    ASSERT_TRUE(rows.has_value()) << rows.error().message();
    ASSERT_EQ(rows->size(), 1U);
    EXPECT_EQ(rows->begin()->name, "Bob");
    EXPECT_EQ(rows->begin()->courses.size(), 1U);
}

TYPED_TEST(M2MModifierTest, FirstReturnsCompleteEntity) {
    QuerySet<Student, TypeParam> qs;
    auto                         first =
            qs.template join<fields::Student.courses>().template order_by<fields::Student.name>().first().execute();
    ASSERT_TRUE(first.has_value()) << first.error().message();
    ASSERT_TRUE(first->has_value());
    EXPECT_EQ((*first)->name, "Alice");
    EXPECT_EQ((*first)->courses.size(), 2U); // LIMIT 1 applies to students, not rows
}

TYPED_TEST(M2MModifierTest, FirstOnEmptyReturnsNullopt) {
    QuerySet<Student, TypeParam> qs;
    auto first = qs.template join<fields::Student.courses>().where(fields::Student.age > 99).first().execute();
    ASSERT_TRUE(first.has_value()) << first.error().message();
    EXPECT_FALSE(first->has_value());
}

TYPED_TEST(M2MModifierTest, GetReturnsExactlyOne) {
    QuerySet<Student, TypeParam> qs;
    auto got = qs.template join<fields::Student.courses>().where(fields::Student.name == "Bob").get().execute();
    ASSERT_TRUE(got.has_value()) << got.error().message();
    EXPECT_EQ(got->name, "Bob");
    ASSERT_EQ(got->courses.size(), 1U);
    EXPECT_EQ(got->courses[0].title, "Math");
}

TYPED_TEST(M2MModifierTest, GetAggregatesMultipleRelationsIntoOneEntity) {
    QuerySet<Student, TypeParam> qs;
    // Alice has TWO courses — two joined rows must aggregate into ONE entity,
    // not trip the "multiple rows" uniqueness check.
    auto got = qs.template join<fields::Student.courses>().where(fields::Student.name == "Alice").get().execute();
    ASSERT_TRUE(got.has_value()) << got.error().message();
    EXPECT_EQ(got->name, "Alice");
    EXPECT_EQ(got->courses.size(), 2U);
}

TYPED_TEST(M2MModifierTest, GetZeroRowsIsError) {
    QuerySet<Student, TypeParam> qs;
    auto got = qs.template join<fields::Student.courses>().where(fields::Student.name == "Zed").get().execute();
    ASSERT_FALSE(got.has_value());
    EXPECT_TRUE(got.error().message().contains("No row found"));
}

TYPED_TEST(M2MModifierTest, GetMultipleRowsIsError) {
    QuerySet<Student, TypeParam> qs;
    auto                         got = qs.template join<fields::Student.courses>().get().execute();
    ASSERT_FALSE(got.has_value());
    EXPECT_TRUE(got.error().message().contains("Multiple rows found"));
}

TYPED_TEST(M2MModifierTest, RowsGeneratorYieldsAggregatedEntities) {
    QuerySet<Student, TypeParam> qs;
    auto joined = qs.template join<fields::Student.courses>().template order_by<fields::Student.name>();

    std::vector<Student> yielded;
    for (auto&& row : joined.rows()) {
        ASSERT_TRUE(row.has_value()) << row.error().message();
        yielded.push_back(std::move(*row));
    }
    ASSERT_EQ(yielded.size(), 2U);
    EXPECT_EQ(yielded[0].name, "Alice");
    EXPECT_EQ(yielded[0].courses.size(), 2U);
    EXPECT_EQ(yielded[1].name, "Bob");
    EXPECT_EQ(yielded[1].courses.size(), 1U);
}

TYPED_TEST(M2MModifierTest, RowsGeneratorOnEmptyYieldsNothing) {
    QuerySet<Student, TypeParam> qs;
    auto                         joined = qs.template join<fields::Student.courses>().where(fields::Student.age > 99);

    std::size_t count = 0;
    for (auto&& row : joined.rows()) {
        ASSERT_TRUE(row.has_value());
        ++count;
    }
    EXPECT_EQ(count, 0U);
}

// A model WITH an m2m field still supports plain rows() iteration (no join) —
// that takes the non-m2m streaming path, leaving the m2m container empty (#391).
TYPED_TEST(M2MModifierTest, PlainRowsGeneratorIgnoresM2MField) {
    QuerySet<Student, TypeParam> qs;

    std::size_t count = 0;
    for (auto&& row : qs.rows()) {
        ASSERT_TRUE(row.has_value()) << row.error().message();
        EXPECT_TRUE(row->courses.empty()); // plain rows() never populates m2m
        ++count;
    }
    EXPECT_EQ(count, 3U); // Alice, Bob, Carol
}

TYPED_TEST(M2MModifierTest, RepeatedQueryUsesStatementCache) {
    QuerySet<Student, TypeParam> qs;
    auto                         joined    = qs.template join<fields::Student.courses>();
    auto                         first_run = joined.select().execute();
    ASSERT_TRUE(first_run.has_value()) << first_run.error().message();
    auto second_run = joined.select().execute(); // same SQL → cached statement
    ASSERT_TRUE(second_run.has_value()) << second_run.error().message();
    EXPECT_EQ(first_run->size(), second_run->size());
    auto* alice = [&]() -> Student* {
        for (auto& s : *second_run) {
            if (s.name == "Alice") {
                return &s;
            }
        }
        return nullptr;
    }();
    ASSERT_NE(alice, nullptr);
    EXPECT_EQ(alice->courses.size(), 2U); // re-extraction appends into a FRESH object
}

TYPED_TEST(M2MModifierTest, JoinIsImmutableOnBaseQuerySet) {
    QuerySet<Student, TypeParam> qs;
    auto                         joined = qs.template join<fields::Student.courses>();
    (void)joined;
    // base QuerySet is unaffected by the join (Django-style immutability)
    auto plain = qs.select().execute();
    ASSERT_TRUE(plain.has_value()) << plain.error().message();
    EXPECT_EQ(plain->size(), 3U); // Carol included; no aggregation
    for (const auto& s : *plain) {
        EXPECT_TRUE(s.courses.empty());
    }
}

// ============================================================================
// LIMIT / OFFSET over a base set without a total order (#903). Q1 and the Q2
// IN-subquery each pick their own base rows: Q1 reads the whole row, the subquery
// only the key, so the planner can scan a covering index for one and the table for
// the other. The index order below is the reverse of the table order, which makes
// the two disagree on every tie; the primary-key tiebreak makes them agree.
// ============================================================================

struct TieNote;

struct TieTag {
    [[= primary]] int id{};
    std::string       name;
};

struct TieOwner {
    [[= primary]] int                                       id{};
    std::string                                             code;
    int                                                     rnk{};
    std::string                                             memo; // outside the index, so Q1 cannot be answered from it
    [[= many_to_many<>]] std::vector<TieTag>                tags;
    [[= storm::reverse_fk<^^TieNote>]] std::vector<TieNote> notes;

    using storm_indexes = std::tuple<storm::UniqueIndex<^^TieOwner::code, ^^TieOwner::rnk, ^^TieOwner::id>>;
};

struct TieNote {
    [[= primary]] int          id{};
    std::string                body;
    [[= storm::fk<>]] TieOwner owner;
};

// Composite key: the key's own index is the covering one, no extra index needed.
struct TiePair {
    [[= storm::primary_part]] int            region{};
    [[= storm::primary_part]] int            number{};
    std::string                              memo;
    [[= many_to_many<>]] std::vector<TieTag> tags;
};

// Composite key with an FK part, whose column is "<member>_id". SQL text only, no table.
struct TieSlot {
    [[= storm::primary_part]][[= storm::fk<>]] TieOwner owner;
    [[= storm::primary_part]] int                       slot{};
    [[= many_to_many<>]] std::vector<TieTag>            tags;
};

namespace fields {
    inline constexpr auto TieOwner = storm::fields_of<::TieOwner>;
    inline constexpr auto TiePair  = storm::fields_of<::TiePair>;
    inline constexpr auto TieSlot  = storm::fields_of<::TieSlot>;
} // namespace fields

template <typename ConnType>
class TwoQueryTiebreakTest : public StormTestFixture<TieTag, ConnType, TieOwner, TieNote, TiePair> {
  public:
    static constexpr int owner_count = 4;

    // Owner i (code in reverse order, one rnk for all) has the tag "t<i>" and the note "n<i>".
    // Pair (1, i) has the tag "t<i>" and is stored in reverse key order.
    auto on_after_setup(const std::shared_ptr<ConnType>& conn) -> void override {
        ASSERT_TRUE(SchemaStatement<TieOwner>::create_indexes_if_not_exist(conn).has_value());

        std::vector<TieTag>   tags;
        std::vector<TieOwner> owners;
        std::vector<TieNote>  notes;
        std::vector<TiePair>  pairs;
        for (int i = 1; i <= owner_count; ++i) {
            tags.push_back({.name = std::format("t{}", i)});
            owners.push_back({.code = std::format("c{}", owner_count - i), .rnk = 1, .memo = "m"});
            notes.push_back({.body = std::format("n{}", i), .owner = {.id = i}});
            pairs.push_back({.region = 1, .number = owner_count + 1 - i, .memo = "m"});
        }
        ASSERT_TRUE((QuerySet<TieTag, ConnType>{}.insert(std::span<const TieTag>(tags)).execute().has_value()));
        ASSERT_TRUE((QuerySet<TieOwner, ConnType>{}.insert(std::span<const TieOwner>(owners)).execute().has_value()));
        ASSERT_TRUE((QuerySet<TieNote, ConnType>{}.insert(std::span<const TieNote>(notes)).execute().has_value()));
        ASSERT_TRUE((QuerySet<TiePair, ConnType>{}.insert(std::span<const TiePair>(pairs)).execute().has_value()));
        for (int i = 1; i <= owner_count; ++i) {
            ASSERT_TRUE(
                    conn->execute(
                                std::format("INSERT INTO tieowner_tags (tieowner_id, tietag_id) VALUES ({0}, {0})", i)
                    )
                            .has_value()
            );
            ASSERT_TRUE(conn->execute(
                                    std::format(
                                            "INSERT INTO tiepair_tags (tiepair_region, tiepair_number, tietag_id) "
                                            "VALUES (1, {0}, {0})",
                                            i
                                    )
            )
                                .has_value());
        }
        if constexpr (storm::test::is_postgresql<ConnType>()) {
            // On a table this small PostgreSQL reads the heap for both queries. Leave Q2's subquery
            // the index-only scan it gets on a large table; Q1 needs `memo`, so it cannot use one.
            ASSERT_TRUE(conn->execute("SET enable_seqscan = off").has_value());
            ASSERT_TRUE(conn->execute("SET enable_bitmapscan = off").has_value());
        }
    }

    // Each owner loaded with exactly its own tag, in key order starting at `first_id`.
    static auto expect_owners(const auto& rows, int first_id, std::size_t count) -> void {
        ASSERT_TRUE(rows.has_value()) << rows.error().message();
        ASSERT_EQ(rows->size(), count);
        int id = first_id;
        for (const auto& owner : *rows) {
            EXPECT_EQ(owner.id, id);
            ASSERT_EQ(owner.tags.size(), 1U) << "owner " << owner.id;
            EXPECT_EQ(owner.tags[0].name, std::format("t{}", id));
            ++id;
        }
    }
};

TYPED_TEST_SUITE(TwoQueryTiebreakTest, DatabaseTypes);

TYPED_TEST(TwoQueryTiebreakTest, LimitOverTiedOrderByLoadsRelatedRows) {
    QuerySet<TieOwner, TypeParam> qs;
    auto ordered = qs.template join<fields::TieOwner.tags>().template order_by<fields::TieOwner.rnk>();
    this->expect_owners(ordered.limit(2).select().execute(), 1, 2U);
    this->expect_owners(ordered.limit(1).offset(1).select().execute(), 2, 1U);
    this->expect_owners(ordered.offset(3).select().execute(), 4, 1U);
    this->expect_owners(ordered.where(fields::TieOwner.id > 1).limit(1).select().execute(), 2, 1U);
}

TYPED_TEST(TwoQueryTiebreakTest, LeftJoinLimitOverTiedOrderByLoadsRelatedRows) {
    QuerySet<TieOwner, TypeParam> qs;
    this->expect_owners(
            qs.template left_join<fields::TieOwner.tags>()
                    .template order_by<fields::TieOwner.rnk, false>()
                    .limit(2)
                    .select()
                    .execute(),
            1,
            2U
    );
}

TYPED_TEST(TwoQueryTiebreakTest, LimitWithoutOrderByLoadsRelatedRows) {
    QuerySet<TieOwner, TypeParam> qs;
    auto                          joined = qs.template join<fields::TieOwner.tags>();
    this->expect_owners(joined.limit(2).select().execute(), 1, 2U);
    this->expect_owners(joined.offset(3).select().execute(), 4, 1U);
}

TYPED_TEST(TwoQueryTiebreakTest, FirstGetAndRowsOverTiedOrderBy) {
    QuerySet<TieOwner, TypeParam> qs;
    auto ordered = qs.template join<fields::TieOwner.tags>().template order_by<fields::TieOwner.rnk>();

    auto first = ordered.first().execute();
    ASSERT_TRUE(first.has_value()) << first.error().message();
    ASSERT_TRUE(first->has_value()) << "first() came back empty";
    EXPECT_EQ((*first)->id, 1);
    EXPECT_EQ((*first)->tags.size(), 1U);

    // Four owners match, so get() must report several rows, not "no row found".
    auto got = ordered.get().execute();
    ASSERT_FALSE(got.has_value());
    EXPECT_TRUE(got.error().message().contains("Multiple rows found")) << got.error().message();

    std::size_t yielded = 0;
    for (auto&& row : ordered.limit(1).rows()) {
        ASSERT_TRUE(row.has_value()) << row.error().message();
        EXPECT_EQ(row->id, 1);
        ++yielded;
    }
    EXPECT_EQ(yielded, 1U);
}

TYPED_TEST(TwoQueryTiebreakTest, ReverseFkLimitOverTiedOrderByLoadsOwningRows) {
    QuerySet<TieOwner, TypeParam> qs;
    auto                          rows = qs.template join<fields::TieOwner.notes>()
                        .template order_by<fields::TieOwner.rnk>()
                        .limit(1)
                        .select()
                        .execute();
    ASSERT_TRUE(rows.has_value()) << rows.error().message();
    ASSERT_EQ(rows->size(), 1U);
    EXPECT_EQ(rows->begin()->id, 1);
    ASSERT_EQ(rows->begin()->notes.size(), 1U);
    EXPECT_EQ(rows->begin()->notes[0].body, "n1");
}

TYPED_TEST(TwoQueryTiebreakTest, CompositeKeyLimitWithoutOrderByLoadsRelatedRows) {
    QuerySet<TiePair, TypeParam> qs;
    auto                         rows = qs.template join<fields::TiePair.tags>().limit(1).select().execute();
    ASSERT_TRUE(rows.has_value()) << rows.error().message();
    ASSERT_EQ(rows->size(), 1U);
    EXPECT_EQ(rows->begin()->number, 1);
    ASSERT_EQ(rows->begin()->tags.size(), 1U);
    EXPECT_EQ(rows->begin()->tags[0].name, "t1");
}

// The tiebreak lists every key part, in Q1 and in Q2's subquery alike.
TYPED_TEST(TwoQueryTiebreakTest, CompositeKeyTiebreakSql) {
    QuerySet<TiePair, TypeParam> qs;
    auto                         joined = qs.template join<fields::TiePair.tags>();
    const std::string            sql    = joined.limit(1).select().sql();
    EXPECT_TRUE(sql.contains(R"(FROM "tiepair" ORDER BY "region", "number" LIMIT 1; )")) << sql;
    EXPECT_TRUE(sql.contains(R"(FROM "tiepair" ORDER BY "region", "number" LIMIT 1))")) << sql;
    EXPECT_FALSE(joined.select().sql().contains("ORDER BY")) << "no LIMIT/OFFSET, no tiebreak";
}

TYPED_TEST(TwoQueryTiebreakTest, CompositeKeyWithFkPartTiebreakSql) {
    QuerySet<TieSlot, TypeParam> qs;
    const std::string            sql = qs.template join<fields::TieSlot.tags>().limit(1).select().sql();
    EXPECT_TRUE(sql.contains(R"(FROM "tieslot" ORDER BY "owner_id", "slot" LIMIT 1; )")) << sql;
    EXPECT_TRUE(sql.contains(R"(FROM "tieslot" ORDER BY "owner_id", "slot" LIMIT 1))")) << sql;
}

// NOLINTEND(misc-const-correctness)
