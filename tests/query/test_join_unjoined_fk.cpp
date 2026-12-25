#include <gtest/gtest.h>
#include "test_db_helpers.h"

// NOLINTBEGIN(misc-const-correctness)

// #901: an FK join must not reset the FK members it does not join. A join used to
// select only the base table's non-FK columns plus the joined ones and default-construct
// every other FK member, so `join<fields::JfLetter.sender>().select()` returned
// receiver.id == 0 and a later update(letter) wrote receiver_id = 0 back. Each non-joined
// FK member now gets its key column(s) selected and its target's key populated, exactly
// as a plain select() does (key only: the rest of that target stays default).
//
// The model covers every FK shape a join reads: two FKs to the same target, a nullable
// FK (NULL and non-NULL rows), an FK to a composite-PK target (non-null and nullable) and
// an FK to a UUID-PK target, with a regular column AFTER the FKs so a wrong column
// offset shows up as a wrong `value`.

import storm;
import std;

using storm::QuerySet;

#include "test_fixture.h" // NOSONAR cpp:S954

struct JfPerson {
    [[= storm::primary]] int id{};
    std::string              name;
};

struct JfLine {
    [[= storm::primary_part]] int order_id{};
    [[= storm::primary_part]] int product_id{};
    std::string                   note;
};

struct JfDoc {
    [[= storm::primary]] storm::UUID id = storm::UUID::generate();
    std::string                      title;
};

struct JfLetter {
    [[= storm::primary]] int                                           id{};
    std::string                                                        body;
    [[= storm::fk<>]] JfPerson                                         sender;
    [[= storm::fk<>]] JfPerson                                         receiver;
    [[= storm::fk<storm::RefAction::SetNull>]] std::optional<JfPerson> cc;
    [[= storm::fk<>]] JfLine                                           line;
    [[= storm::fk<storm::RefAction::SetNull>]] std::optional<JfLine>   alt_line;
    [[= storm::fk<>]] JfDoc                                            doc;
    int                                                                value{};
};

namespace fields {
    inline constexpr auto JfPerson = storm::fields_of<::JfPerson>;
    inline constexpr auto JfLetter = storm::fields_of<::JfLetter>;
} // namespace fields

namespace {

    // The keys every letter row was inserted with — what a plain select() reads back.
    struct LetterKeys {
        int                                body;
        int                                sender;
        int                                receiver;
        std::optional<int>                 cc;
        std::pair<int, int>                line;
        std::optional<std::pair<int, int>> alt_line;
        storm::UUID                        doc;
        int                                value;
    };

    auto expect_keys(const JfLetter& letter, const LetterKeys& want) -> void {
        SCOPED_TRACE(letter.body);
        EXPECT_EQ(letter.body, std::format("b{}", want.body));
        EXPECT_EQ(letter.sender.id, want.sender);
        EXPECT_EQ(letter.receiver.id, want.receiver);
        ASSERT_EQ(letter.cc.has_value(), want.cc.has_value());
        if (want.cc) {
            EXPECT_EQ(letter.cc->id, *want.cc);
        }
        EXPECT_EQ(letter.line.order_id, want.line.first);
        EXPECT_EQ(letter.line.product_id, want.line.second);
        ASSERT_EQ(letter.alt_line.has_value(), want.alt_line.has_value());
        if (want.alt_line) {
            EXPECT_EQ(letter.alt_line->order_id, want.alt_line->first);
            EXPECT_EQ(letter.alt_line->product_id, want.alt_line->second);
        }
        EXPECT_EQ(letter.doc.id, want.doc);
        EXPECT_EQ(letter.value, want.value);
    }

} // namespace

// Seeds persons alice / bob / carol, lines (1,10) "l1" / (2,20) "l2", one doc, and two
// letters: letter 1 has every nullable FK set, letter 2 has both nullable FKs NULL.
template <typename ConnType>
class JoinUnjoinedFkTest : public StormTestFixture<JfPerson, ConnType, JfLine, JfDoc, JfLetter> {
  public:
    std::array<int, 3>        person_ids{};
    JfDoc                     doc{.title = "the doc"};
    std::array<LetterKeys, 2> expected{};

  protected:
    auto on_after_setup(const std::shared_ptr<ConnType>& /*conn*/) -> void override {
        QuerySet<JfPerson, ConnType>          person_qs;
        const std::array<std::string_view, 3> names{"alice", "bob", "carol"};
        for (std::size_t i = 0; i < names.size(); ++i) {
            auto id = person_qs.insert(JfPerson{.name = std::string{names[i]}}).execute();
            ASSERT_TRUE(id.has_value()) << id.error().message();
            person_ids[i] = static_cast<int>(id.value());
        }
        QuerySet<JfLine, ConnType> line_qs;
        ASSERT_TRUE(line_qs.insert(JfLine{.order_id = 1, .product_id = 10, .note = "l1"}).execute().has_value());
        ASSERT_TRUE(line_qs.insert(JfLine{.order_id = 2, .product_id = 20, .note = "l2"}).execute().has_value());
        auto doc_result = QuerySet<JfDoc, ConnType>{}.insert(doc).execute();
        ASSERT_TRUE(doc_result.has_value()) << doc_result.error().message();

        const auto [alice, bob, carol] = person_ids;
        expected                       = {{
                {.body     = 1,
                                       .sender   = alice,
                                       .receiver = bob,
                                       .cc       = carol,
                                       .line     = {1, 10},
                                       .alt_line = std::pair{2, 20},
                                       .doc      = doc.id,
                                       .value    = 7},
                {.body     = 2,
                                       .sender   = bob,
                                       .receiver = carol,
                                       .cc       = std::nullopt,
                                       .line     = {2, 20},
                                       .alt_line = std::nullopt,
                                       .doc      = doc.id,
                                       .value    = 8},
        }};
        QuerySet<JfLetter, ConnType> letter_qs;
        for (const auto& keys : expected) {
            JfLetter letter{
                    .body     = std::format("b{}", keys.body),
                    .sender   = {.id = keys.sender},
                    .receiver = {.id = keys.receiver},
                    .line     = {.order_id = keys.line.first, .product_id = keys.line.second},
                    .doc      = {.id = keys.doc},
                    .value    = keys.value,
            };
            if (keys.cc) {
                letter.cc = JfPerson{.id = *keys.cc};
            }
            if (keys.alt_line) {
                letter.alt_line = JfLine{.order_id = keys.alt_line->first, .product_id = keys.alt_line->second};
            }
            auto id = letter_qs.insert(letter).execute();
            ASSERT_TRUE(id.has_value()) << id.error().message();
        }
    }

    // The rows of a select() result, ordered by body so the assertions are positional.
    static auto sorted(const auto& rows) -> std::vector<JfLetter> {
        std::vector<JfLetter> out(rows.begin(), rows.end());
        std::ranges::sort(out, {}, &JfLetter::body);
        return out;
    }

    auto expect_all_keys(const auto& rows) const -> void {
        const auto letters = sorted(rows);
        ASSERT_EQ(letters.size(), expected.size());
        for (std::size_t i = 0; i < letters.size(); ++i) {
            expect_keys(letters[i], expected[i]);
        }
    }
};

TYPED_TEST_SUITE(JoinUnjoinedFkTest, DatabaseTypes);

// ============================================================================
// Generated SQL
// ============================================================================

// Every non-joined FK contributes its key column(s) to the base select list, in member
// order: one "<fk>_id" for a single-column target, one "<fk>_<part>" per part for a
// composite one.
TYPED_TEST(JoinUnjoinedFkTest, JoinOneFkSelectsEveryOtherFkKeyColumn) {
    QuerySet<JfLetter, TypeParam> qs;
    EXPECT_EQ(
            qs.template join<fields::JfLetter.sender>().select().sql(),
            R"(SELECT t1."id", t1."body", t1."receiver_id", t1."cc_id", t1."line_order_id",)"
            R"( t1."line_product_id", t1."alt_line_order_id", t1."alt_line_product_id", t1."doc_id",)"
            R"( t1."value", t2."id", t2."name")"
            R"( FROM "jfletter" t1 INNER JOIN "jfperson" t2 ON t2."id" = t1."sender_id")"
    );
}

// When every FK is joined there is nothing left to select: the base list is the non-FK
// columns only, exactly as before #901.
TYPED_TEST(JoinUnjoinedFkTest, JoinEveryFkSelectsNoBaseKeyColumn) {
    QuerySet<JfLetter, TypeParam> qs;
    auto                          query = qs.template left_join<
                                     fields::JfLetter.sender,
                                     fields::JfLetter.receiver,
                                     fields::JfLetter.cc,
                                     fields::JfLetter.line,
                                     fields::JfLetter.alt_line,
                                     fields::JfLetter.doc>();
    EXPECT_TRUE(query.select().sql().starts_with(R"(SELECT t1."id", t1."body", t1."value", t2."id", t2."name",)"))
            << query.select().sql();

    auto result = query.select().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    this->expect_all_keys(*result);
    const auto letters = this->sorted(*result);
    EXPECT_EQ(letters[0].sender.name, "alice");
    EXPECT_EQ(letters[0].receiver.name, "bob");
    EXPECT_EQ(letters[0].cc->name, "carol");
    EXPECT_EQ(letters[0].line.note, "l1");
    EXPECT_EQ(letters[0].alt_line->note, "l2");
    EXPECT_EQ(letters[0].doc.title, "the doc");
}

// ============================================================================
// select(): inner, left, several joins, nullable and composite/UUID targets
// ============================================================================

TYPED_TEST(JoinUnjoinedFkTest, InnerJoinKeepsUnjoinedFkKeys) {
    QuerySet<JfLetter, TypeParam> qs;
    auto                          result = qs.template join<fields::JfLetter.sender>().select().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    this->expect_all_keys(*result);
    const auto letters = this->sorted(*result);
    EXPECT_EQ(letters[0].sender.name, "alice"); // the joined FK is still fully loaded
    EXPECT_EQ(letters[1].sender.name, "bob");
    EXPECT_EQ(letters[0].receiver.name, ""); // a non-joined FK carries its key only
}

TYPED_TEST(JoinUnjoinedFkTest, LeftJoinKeepsUnjoinedFkKeys) {
    QuerySet<JfLetter, TypeParam> qs;
    auto                          result = qs.template left_join<fields::JfLetter.receiver>().select().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    this->expect_all_keys(*result);
    const auto letters = this->sorted(*result);
    EXPECT_EQ(letters[0].receiver.name, "bob");
    EXPECT_EQ(letters[1].receiver.name, "carol");
}

TYPED_TEST(JoinUnjoinedFkTest, MultiJoinKeepsUnjoinedFkKeys) {
    QuerySet<JfLetter, TypeParam> qs;
    auto result = qs.template join<fields::JfLetter.sender, fields::JfLetter.line>().select().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    this->expect_all_keys(*result);
    const auto letters = this->sorted(*result);
    EXPECT_EQ(letters[0].line.note, "l1");
    EXPECT_EQ(letters[1].line.note, "l2");
}

TYPED_TEST(JoinUnjoinedFkTest, LeftJoinNullableFkKeepsUnjoinedFkKeys) {
    QuerySet<JfLetter, TypeParam> qs;
    auto result = qs.template left_join<fields::JfLetter.cc, fields::JfLetter.alt_line>().select().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    this->expect_all_keys(*result);
    const auto letters = this->sorted(*result);
    EXPECT_EQ(letters[0].cc->name, "carol");
    EXPECT_EQ(letters[0].alt_line->note, "l2");
}

TYPED_TEST(JoinUnjoinedFkTest, JoinUuidTargetKeepsUnjoinedFkKeys) {
    QuerySet<JfLetter, TypeParam> qs;
    auto                          result = qs.template join<fields::JfLetter.doc>().select().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    this->expect_all_keys(*result);
    EXPECT_EQ(this->sorted(*result)[0].doc.title, "the doc");
}

TYPED_TEST(JoinUnjoinedFkTest, JoinWithWhereOrderByLimitKeepsUnjoinedFkKeys) {
    QuerySet<JfLetter, TypeParam> qs;
    auto                          result = qs.template join<fields::JfLetter.sender>()
                          .where(fields::JfLetter.value > 0)
                          .template order_by<fields::JfLetter.value>()
                          .limit(1)
                          .offset(1)
                          .select()
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    ASSERT_EQ(result->size(), 1U);
    expect_keys(*result->begin(), this->expected[1]);
}

// ============================================================================
// first() / get() share the same extraction
// ============================================================================

TYPED_TEST(JoinUnjoinedFkTest, JoinFirstKeepsUnjoinedFkKeys) {
    QuerySet<JfLetter, TypeParam> qs;
    auto result = qs.template join<fields::JfLetter.sender>().where(fields::JfLetter.value == 7).first().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    ASSERT_TRUE(result->has_value());
    expect_keys(**result, this->expected[0]);
}

TYPED_TEST(JoinUnjoinedFkTest, JoinGetKeepsUnjoinedFkKeys) {
    QuerySet<JfLetter, TypeParam> qs;
    auto result = qs.template join<fields::JfLetter.line>().where(fields::JfLetter.value == 8).get().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    expect_keys(*result, this->expected[1]);
}

// ============================================================================
// The data-loss round trip from the issue: join -> update -> plain select
// ============================================================================

TYPED_TEST(JoinUnjoinedFkTest, UpdateAfterJoinPreservesUnjoinedFkKeys) {
    QuerySet<JfLetter, TypeParam> qs;
    auto                          joined = qs.template join<fields::JfLetter.sender>().select().execute();
    ASSERT_TRUE(joined.has_value()) << joined.error().message();
    for (auto& letter : *joined) {
        letter.body += "x";
        auto updated = QuerySet<JfLetter, TypeParam>{}.update(letter).execute();
        ASSERT_TRUE(updated.has_value()) << updated.error().message();
        letter.body.pop_back(); // restore so expect_keys' body check still applies
    }

    auto reread = QuerySet<JfLetter, TypeParam>{}.select().execute();
    ASSERT_TRUE(reread.has_value()) << reread.error().message();
    const auto letters = this->sorted(*reread);
    ASSERT_EQ(letters.size(), 2U);
    for (std::size_t i = 0; i < letters.size(); ++i) {
        auto letter = letters[i];
        EXPECT_TRUE(letter.body.ends_with("x"));
        letter.body.pop_back();
        expect_keys(letter, this->expected[i]);
    }
}

// ============================================================================
// #1034: FK types named through a using-declaration. join<> on a non-optional one
// crashed clang-p2996, so compiling this file is half of the test.
// ============================================================================

namespace jf_home {
    struct JfShelf {
        [[= storm::primary]] int id{};
        std::string              label;
    };
} // namespace jf_home

using jf_home::JfShelf;

struct JfBook {
    [[= storm::primary]] int                                          id{};
    [[= storm::fk<>]] JfShelf                                         shelf;
    [[= storm::fk<storm::RefAction::SetNull>]] std::optional<JfShelf> spare;
};

// The FK is also one part of the composite key.
struct JfSlot {
    [[= storm::primary_part]][[= storm::fk<>]] JfShelf shelf;
    [[= storm::primary_part]] int                      position{};
    std::string                                        note;
};

namespace fields {
    inline constexpr auto JfBook = storm::fields_of<::JfBook>;
    inline constexpr auto JfSlot = storm::fields_of<::JfSlot>;
} // namespace fields

template <typename ConnType> class JoinUsingFkTest : public StormTestFixture<JfShelf, ConnType, JfBook, JfSlot> {
  protected:
    auto on_after_setup(const std::shared_ptr<ConnType>& /*conn*/) -> void override {
        auto shelf_id = QuerySet<JfShelf, ConnType>{}.insert(JfShelf{.label = "top"}).execute();
        ASSERT_TRUE(shelf_id.has_value()) << shelf_id.error().message();
        const JfShelf shelf{.id = static_cast<int>(shelf_id.value())};

        QuerySet<JfBook, ConnType> books;
        ASSERT_TRUE(books.insert(JfBook{.shelf = shelf, .spare = shelf}).execute().has_value());
        ASSERT_TRUE(books.insert(JfBook{.shelf = shelf}).execute().has_value());
        auto slot = QuerySet<JfSlot, ConnType>{}.insert(JfSlot{.shelf = shelf, .position = 3, .note = "n"}).execute();
        ASSERT_TRUE(slot.has_value()) << slot.error().message();
    }
};

TYPED_TEST_SUITE(JoinUsingFkTest, DatabaseTypes);

TYPED_TEST(JoinUsingFkTest, JoinLoadsTarget) {
    auto result = QuerySet<JfBook, TypeParam>{}.template join<fields::JfBook.shelf>().select().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    ASSERT_EQ(result->size(), 2U);
    for (const auto& book : *result) {
        EXPECT_EQ(book.shelf.label, "top");
    }
}

TYPED_TEST(JoinUsingFkTest, LeftJoinLoadsNullableTarget) {
    auto result = QuerySet<JfBook, TypeParam>{}
                          .template left_join<fields::JfBook.spare>()
                          .template order_by<fields::JfBook.id>()
                          .select()
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    ASSERT_EQ(result->size(), 2U);
    const auto& with_spare = *result->begin();
    ASSERT_TRUE(with_spare.spare.has_value());
    EXPECT_EQ(with_spare.spare->label, "top");
    EXPECT_FALSE(std::next(result->begin())->spare.has_value());
}

TYPED_TEST(JoinUsingFkTest, JoinOnKeyPartLoadsTarget) {
    auto result = QuerySet<JfSlot, TypeParam>{}.template join<fields::JfSlot.shelf>().select().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    ASSERT_EQ(result->size(), 1U);
    EXPECT_EQ(result->begin()->shelf.label, "top");
    EXPECT_EQ(result->begin()->position, 3);
    EXPECT_EQ(result->begin()->note, "n");
}

// NOLINTEND(misc-const-correctness)
