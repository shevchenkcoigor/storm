#include <gtest/gtest.h>
#include <meta>
#include <plf_hive/plf_hive.h> // NOSONAR cpp:S954 — must precede `import std;` (see test_m2m_models.h)

#include "test_db_helpers.h"

// NOLINTBEGIN(misc-const-correctness)

// #970: a set-operation operand that carries a join. An FK-join operand contributes its
// base columns only (the joined object is not loaded), so the key columns of the FK it
// joins must still be read back into the base row: composite-PK targets (one column per
// key part), UUID keys, and optional full_unsigned base columns are each checked here by
// value. A join of ANY kind (FK, m2m, reverse-FK) aliases the base table t1, so on SQLite
// an ORDER BY over the compound must be t1-qualified when the leftmost operand is joined.

import storm;
import std;

using storm::QuerySet;

#include "../../shared/models/message.h" // NOSONAR cpp:S954 — Message/Person
#include "test_fixture.h"
#include "test_m2m_models.h"        // NOSONAR cpp:S954 — Course
#include "test_reverse_fk_models.h" // NOSONAR cpp:S954 — RfPerson/RfTask + seed_rf_people

// Each FK below is followed by a regular column, so reading the joined object's columns
// in place of the base row's FK key columns shows up as a wrong `value` / `amount`.
struct SoLine {
    [[= storm::primary_part]] int order_id{};
    [[= storm::primary_part]] int product_id{};
    std::string                   note;
};

struct SoShipment {
    [[= storm::primary]] int id{};
    [[= storm::fk<>]] SoLine line;
    int                      value{};
};

struct SoDoc {
    [[= storm::primary]] storm::UUID id = storm::UUID::generate();
    std::string                      title;
};

struct SoCopy {
    [[= storm::primary]] storm::UUID id = storm::UUID::generate();
    [[= storm::fk<>]] SoDoc          doc;
    int                              value{};
};

struct SoAccount {
    [[= storm::primary]] int id{};
    std::string              name;
};

struct SoCharge {
    [[= storm::primary]] int                                id{};
    [[= storm::fk<>]] SoAccount                             account;
    int                                                     value{};
    [[= storm::full_unsigned]] std::optional<std::uint64_t> amount;
};

// m2m owner whose own `course_id` column shares its name with the junction's
// "<related>_id" column, so an unqualified ORDER BY "course_id" is ambiguous inside the
// leftmost SELECT on SQLite — while staying unique among the selected output columns,
// which PostgreSQL resolves the name against.
struct SoLearner {
    [[= storm::primary]] int                        id{};
    int                                             course_id{};
    [[= storm::many_to_many<>]] std::vector<Course> courses;
};

// A joined target whose own optional FK may be NULL: the joined entity's FK column is
// read by the related-entity extractor, whose NULL branch only this shape reaches.
struct SoFolder {
    [[= storm::primary]] int                   id{};
    std::string                                name;
    [[= storm::fk<>]] std::optional<SoAccount> owner;
};

struct SoFile {
    [[= storm::primary]] int   id{};
    [[= storm::fk<>]] SoFolder folder;
    int                        value{};
};

namespace fields {
    inline constexpr auto SoFile     = storm::fields_of<::SoFile>;
    inline constexpr auto SoShipment = storm::fields_of<::SoShipment>;
    inline constexpr auto SoCopy     = storm::fields_of<::SoCopy>;
    inline constexpr auto SoCharge   = storm::fields_of<::SoCharge>;
    inline constexpr auto SoLearner  = storm::fields_of<::SoLearner>;
} // namespace fields

// ── SetOpBuilder::order_by accepts only columns of the set operation's model ───────────
// Every operand selects T's base columns only, so a selector of another model (e.g. the
// FK-joined Person) names no column of the combined result: SQLite rejects it at run time
// and PostgreSQL would sort by T's same-named column. It is a compile-time error instead.

using MessageSetOp = decltype(std::declval<QuerySet<Message>&>().union_(std::declval<const QuerySet<Message>&>()));

template <typename Builder, auto... Args>
concept SetOpOrderByAccepts = requires(Builder builder) { std::move(builder).template order_by<Args...>(); };

static_assert(SetOpOrderByAccepts<MessageSetOp, fields::Message.id>);
static_assert(SetOpOrderByAccepts<MessageSetOp, fields::Message.sender>); // T's own FK column
static_assert(SetOpOrderByAccepts<MessageSetOp, fields::Message.id, false>);
static_assert(
        SetOpOrderByAccepts<MessageSetOp, fields::Message.content, storm::Collate::NoCase, fields::Message.id, false>
);
static_assert(!SetOpOrderByAccepts<MessageSetOp, fields::Person.name>);
static_assert(!SetOpOrderByAccepts<MessageSetOp, fields::Person.id, false>);
static_assert(!SetOpOrderByAccepts<MessageSetOp, fields::Message.id, fields::Person.name>);
static_assert(!SetOpOrderByAccepts<MessageSetOp, fields::Message.content, storm::Collate::NoCase, fields::Person.age>);

namespace {

    // `<relation-join> WHERE key < split UNION <relation-join> WHERE key >= split ORDER BY key
    // DESC`. Rows may repeat a base entity once per related row (#1008), so adjacent repeats
    // are collapsed and the remaining key sequence is compared: an unordered result such as
    // 10, 30, 10 stays distinguishable from the expected 30, 10.
    template <typename Model, typename ConnType, auto Relation, auto Key>
    auto expect_relation_union_ordered_desc(int Model::* key_member, int split, const std::vector<int>& expected)
            -> void {
        QuerySet<Model, ConnType> lhs;
        QuerySet<Model, ConnType> rhs;
        auto                      query = lhs.template join<Relation>()
                             .where(Key < split)
                             .union_(rhs.template join<Relation>().where(Key >= split))
                             .template order_by<Key, false>();
        auto result = query.execute();

        ASSERT_TRUE(result.has_value()) << result.error().message() << " SQL: " << query.sql();
        std::vector<int> keys;
        for (const auto& row : *result) {
            keys.emplace_back(row.*key_member);
        }
        const auto repeats = std::ranges::unique(keys);
        keys.erase(repeats.begin(), repeats.end());
        EXPECT_EQ(keys, expected) << " SQL: " << query.sql();
    }

} // namespace

// ── ORDER BY over relation-join operands (m2m, reverse-FK) ──────────────────────────────

// Learners with course_id 10 → [c1, c2], 30 → [c1], 20 → [] (dropped by the INNER join).
template <typename ConnType> class SetOpM2MOperandTest : public StormTestFixture<Course, ConnType, SoLearner> {
  protected:
    auto on_after_setup(const std::shared_ptr<ConnType>& conn) -> void override {
        QuerySet<Course, ConnType> course_qs;
        auto                       c1 = course_qs.insert(Course{.title = "Math"}).execute();
        ASSERT_TRUE(c1.has_value()) << c1.error().message();
        auto c2 = course_qs.insert(Course{.title = "Physics"}).execute();
        ASSERT_TRUE(c2.has_value()) << c2.error().message();

        QuerySet<SoLearner, ConnType>                                  learner_qs;
        const std::array<std::pair<int, std::vector<std::int64_t>>, 3> learners{
                {{10, {c1.value(), c2.value()}}, {30, {c1.value()}}, {20, {}}}
        };
        for (const auto& [course_id, links] : learners) {
            auto learner = learner_qs.insert(SoLearner{.id = 0, .course_id = course_id}).execute();
            ASSERT_TRUE(learner.has_value()) << learner.error().message();
            for (const auto course : links) {
                std::string sql{"INSERT INTO solearner_courses (solearner_id, course_id) VALUES ("};
                sql += std::to_string(learner.value());
                sql += ", ";
                sql += std::to_string(course);
                sql += ")";
                ASSERT_TRUE(conn->execute(sql).has_value()) << sql;
            }
        }
    }
};

TYPED_TEST_SUITE(SetOpM2MOperandTest, DatabaseTypes);

TYPED_TEST(SetOpM2MOperandTest, OrderByAppliesOverM2MJoinOperands) {
    expect_relation_union_ordered_desc<SoLearner, TypeParam, fields::SoLearner.courses, fields::SoLearner.course_id>(
            &SoLearner::course_id, 20, {30, 10}
    );
}

// Alice(1)→[T1, T2], Bob(2)→[T3], Carol(3)→[] (dropped by the INNER join). `id` is also a
// column of the joined owner table, so the unqualified ORDER BY "id" is ambiguous there.
template <typename ConnType> class SetOpReverseFkOperandTest : public StormTestFixture<RfPerson, ConnType, RfTask> {
  protected:
    auto on_after_setup(const std::shared_ptr<ConnType>& /*conn*/) -> void override {
        storm::test::seed_rf_people<ConnType>();
    }
};

TYPED_TEST_SUITE(SetOpReverseFkOperandTest, DatabaseTypes);

TYPED_TEST(SetOpReverseFkOperandTest, OrderByAppliesOverReverseFkJoinOperands) {
    expect_relation_union_ordered_desc<RfPerson, TypeParam, fields::RfPerson.tasks, fields::RfPerson.id>(
            &RfPerson::id, 2, {2, 1}
    );
}

// ── ORDER BY with a joined LEFT operand and a plain RIGHT operand ──────────────────────

// Messages 10 / 20 / 30 from alice / bob / alice, inserted in that order (id order == value order).
template <typename ConnType> class SetOpJoinedLeftOperandTest : public StormTestFixture<Person, ConnType, Message> {
  public:
    std::array<int, 3> senders{};

  protected:
    auto on_after_setup(const std::shared_ptr<ConnType>& /*conn*/) -> void override {
        QuerySet<Person, ConnType> person_qs;
        auto                       alice = person_qs.insert(Person{.id = 0, .name = "alice", .age = 10}).execute();
        ASSERT_TRUE(alice.has_value()) << alice.error().message();
        auto bob = person_qs.insert(Person{.id = 0, .name = "bob", .age = 5}).execute();
        ASSERT_TRUE(bob.has_value()) << bob.error().message();
        senders = {static_cast<int>(alice.value()), static_cast<int>(bob.value()), static_cast<int>(alice.value())};

        QuerySet<Message, ConnType> message_qs;
        for (std::size_t index = 0; index < senders.size(); ++index) {
            const Message message{
                    .id      = 0,
                    .content = "m",
                    .value   = static_cast<int>(index + 1) * 10,
                    .sender  = Person{.id = senders.at(index)}
            };
            ASSERT_TRUE(message_qs.insert(message).execute().has_value());
        }
    }
};

TYPED_TEST_SUITE(SetOpJoinedLeftOperandTest, DatabaseTypes);

TYPED_TEST(SetOpJoinedLeftOperandTest, OrderByWithJoinedLeftAndPlainRightOperand) {
    QuerySet<Message, TypeParam> joined;
    QuerySet<Message, TypeParam> plain;
    auto                         query = joined.template join<fields::Message.sender>()
                         .where(fields::Message.value < 30)
                         .union_(plain.where(fields::Message.value > 10))
                         .template order_by<fields::Message.id, false>();
    auto result = query.execute();

    ASSERT_TRUE(result.has_value()) << result.error().message() << " SQL: " << query.sql();
    ASSERT_EQ(result->size(), 3U);
    std::size_t index = this->senders.size();
    for (const auto& row : *result) {
        --index;
        EXPECT_EQ(row.value, static_cast<int>(index + 1) * 10);
        EXPECT_EQ(row.sender.id, this->senders.at(index));
    }
}

// ── FK join onto a composite-PK target ───────────────────────────────────────────────────

// Two lines share order_id 5 and differ in product_id, so reading only one key part
// back would attach a shipment to the wrong line.
template <typename ConnType> class SetOpCompositeFkOperandTest : public StormTestFixture<SoLine, ConnType, SoShipment> {
  protected:
    auto on_after_setup(const std::shared_ptr<ConnType>& /*conn*/) -> void override {
        QuerySet<SoLine, ConnType> line_qs;
        ASSERT_TRUE(line_qs.insert(SoLine{.order_id = 5, .product_id = 12, .note = "a"}).execute().has_value());
        ASSERT_TRUE(line_qs.insert(SoLine{.order_id = 5, .product_id = 99, .note = "b"}).execute().has_value());

        QuerySet<SoShipment, ConnType> ship_qs;
        for (const auto& [value, product] : {std::pair{1, 12}, std::pair{2, 99}, std::pair{3, 12}}) {
            auto id =
                    ship_qs.insert(SoShipment{
                                           .id = 0, .line = SoLine{.order_id = 5, .product_id = product}, .value = value
                                   })
                            .execute();
            ASSERT_TRUE(id.has_value()) << id.error().message();
        }
    }
};

TYPED_TEST_SUITE(SetOpCompositeFkOperandTest, DatabaseTypes);

TYPED_TEST(SetOpCompositeFkOperandTest, CompositeForeignKeyColumnsSurviveSetOperation) {
    QuerySet<SoShipment, TypeParam> lhs;
    QuerySet<SoShipment, TypeParam> rhs;
    auto                            result = lhs.template join<fields::SoShipment.line>()
                          .where(fields::SoShipment.value < 3)
                          .union_(rhs.template join<fields::SoShipment.line>().where(fields::SoShipment.value > 1))
                          .template order_by<fields::SoShipment.value>()
                          .execute();

    ASSERT_TRUE(result.has_value()) << result.error().message();
    ASSERT_EQ(result->size(), 3U);
    const std::array<int, 3> expected_products{12, 99, 12};
    int                      expected_value = 1;
    for (const auto& row : *result) {
        SCOPED_TRACE(row.value);
        EXPECT_EQ(row.value, expected_value);
        EXPECT_EQ(row.line.order_id, 5);
        EXPECT_EQ(row.line.product_id, expected_products.at(static_cast<std::size_t>(expected_value - 1)));
        ++expected_value;
    }
}

// ── FK join between UUID-keyed models ────────────────────────────────────────────────────

template <typename ConnType> class SetOpUuidFkOperandTest : public StormTestFixture<SoDoc, ConnType, SoCopy> {
  public:
    std::array<SoDoc, 2>  docs{SoDoc{.title = "first"}, SoDoc{.title = "second"}};
    std::array<SoCopy, 3> copies{
            SoCopy{.doc = SoDoc{}, .value = 1}, SoCopy{.doc = SoDoc{}, .value = 2}, SoCopy{.doc = SoDoc{}, .value = 3}
    };

  protected:
    auto on_after_setup(const std::shared_ptr<ConnType>& /*conn*/) -> void override {
        QuerySet<SoDoc, ConnType> doc_qs;
        for (const auto& doc : docs) {
            ASSERT_TRUE(doc_qs.insert(doc).execute().has_value());
        }
        copies[0].doc.id = docs[0].id;
        copies[1].doc.id = docs[1].id;
        copies[2].doc.id = docs[0].id;
        QuerySet<SoCopy, ConnType> copy_qs;
        for (const auto& copy : copies) {
            ASSERT_TRUE(copy_qs.insert(copy).execute().has_value());
        }
    }
};

TYPED_TEST_SUITE(SetOpUuidFkOperandTest, DatabaseTypes);

TYPED_TEST(SetOpUuidFkOperandTest, UuidKeysSurviveSetOperation) {
    QuerySet<SoCopy, TypeParam> lhs;
    QuerySet<SoCopy, TypeParam> rhs;
    auto                        result = lhs.template join<fields::SoCopy.doc>()
                          .where(fields::SoCopy.value < 3)
                          .union_(rhs.template join<fields::SoCopy.doc>().where(fields::SoCopy.value > 1))
                          .execute();

    ASSERT_TRUE(result.has_value()) << result.error().message();
    ASSERT_EQ(result->size(), 3U);
    for (const auto& want : this->copies) {
        SCOPED_TRACE(want.value);
        const auto row = std::ranges::find(*result, want.value, &SoCopy::value);
        ASSERT_NE(row, result->end());
        EXPECT_EQ(row->id, want.id);
        EXPECT_EQ(row->doc.id, want.doc.id);
    }
}

// ── optional full_unsigned column on the BASE model of an FK join ───────────────────────

template <typename ConnType> class FkJoinBaseFullUnsignedTest : public StormTestFixture<SoAccount, ConnType, SoCharge> {
  public:
    std::array<std::optional<std::uint64_t>, 3> amounts{
            std::nullopt, std::uint64_t{0}, std::numeric_limits<std::uint64_t>::max()
    };
    int account_id{};

  protected:
    auto on_after_setup(const std::shared_ptr<ConnType>& /*conn*/) -> void override {
        QuerySet<SoAccount, ConnType> account_qs;
        auto                          account = account_qs.insert(SoAccount{.id = 0, .name = "acct"}).execute();
        ASSERT_TRUE(account.has_value()) << account.error().message();
        account_id = static_cast<int>(account.value());

        QuerySet<SoCharge, ConnType> charge_qs;
        for (std::size_t index = 0; index < amounts.size(); ++index) {
            auto id = charge_qs
                              .insert(SoCharge{
                                      .id      = 0,
                                      .account = SoAccount{.id = account_id},
                                      .value   = static_cast<int>(index) + 1,
                                      .amount  = amounts.at(index)
                              })
                              .execute();
            ASSERT_TRUE(id.has_value()) << id.error().message();
        }
    }

  public:
    auto expect_rows(const plf::hive<SoCharge>& rows) const -> void {
        ASSERT_EQ(rows.size(), amounts.size());
        for (const auto& row : rows) {
            SCOPED_TRACE(row.value);
            ASSERT_GE(row.value, 1);
            ASSERT_LE(row.value, 3);
            EXPECT_EQ(row.amount, amounts.at(static_cast<std::size_t>(row.value - 1)));
            EXPECT_EQ(row.account.id, account_id);
        }
    }
};

TYPED_TEST_SUITE(FkJoinBaseFullUnsignedTest, DatabaseTypes);

TYPED_TEST(FkJoinBaseFullUnsignedTest, OptionalFullUnsignedBaseColumnSurvivesFkJoinSelect) {
    QuerySet<SoCharge, TypeParam> qs;
    auto                          result = qs.template join<fields::SoCharge.account>().select().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    this->expect_rows(*result);
}

TYPED_TEST(FkJoinBaseFullUnsignedTest, OptionalFullUnsignedBaseColumnSurvivesFkJoinSetOperation) {
    QuerySet<SoCharge, TypeParam> lhs;
    QuerySet<SoCharge, TypeParam> rhs;
    auto                          result = lhs.template join<fields::SoCharge.account>()
                          .where(fields::SoCharge.value < 3)
                          .union_(rhs.template join<fields::SoCharge.account>().where(fields::SoCharge.value > 1))
                          .execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    this->expect_rows(*result);
}

// ── FK join onto a target whose optional FK is NULL ─────────────────────────────────────

template <typename ConnType>
class FkJoinTargetNullOptionalFkTest : public StormTestFixture<SoAccount, ConnType, SoFolder, SoFile> {
  public:
    int account_id{};

  protected:
    auto on_after_setup(const std::shared_ptr<ConnType>& /*conn*/) -> void override {
        QuerySet<SoAccount, ConnType> account_qs;
        auto                          account = account_qs.insert(SoAccount{.id = 0, .name = "acct"}).execute();
        ASSERT_TRUE(account.has_value()) << account.error().message();
        account_id = static_cast<int>(account.value());

        QuerySet<SoFolder, ConnType> folder_qs;
        auto                         owned =
                folder_qs.insert(SoFolder{.id = 0, .name = "owned", .owner = SoAccount{.id = account_id}}).execute();
        ASSERT_TRUE(owned.has_value()) << owned.error().message();
        auto orphan = folder_qs.insert(SoFolder{.id = 0, .name = "orphan", .owner = std::nullopt}).execute();
        ASSERT_TRUE(orphan.has_value()) << orphan.error().message();

        QuerySet<SoFile, ConnType> file_qs;
        for (const auto& [folder, value] : {std::pair{owned.value(), 1}, std::pair{orphan.value(), 2}}) {
            auto file =
                    file_qs.insert(SoFile{.id = 0, .folder = SoFolder{.id = static_cast<int>(folder)}, .value = value})
                            .execute();
            ASSERT_TRUE(file.has_value()) << file.error().message();
        }
    }
};

TYPED_TEST_SUITE(FkJoinTargetNullOptionalFkTest, DatabaseTypes);

TYPED_TEST(FkJoinTargetNullOptionalFkTest, JoinedTargetKeepsNullAndNonNullOptionalForeignKey) {
    QuerySet<SoFile, TypeParam> qs;
    auto                        result =
            qs.template join<fields::SoFile.folder>().template order_by<fields::SoFile.value>().select().execute();

    ASSERT_TRUE(result.has_value()) << result.error().message();
    ASSERT_EQ(result->size(), 2U);
    auto row = result->begin();
    EXPECT_EQ(row->value, 1);
    EXPECT_EQ(row->folder.name, "owned");
    ASSERT_TRUE(row->folder.owner.has_value());
    EXPECT_EQ(row->folder.owner->id, this->account_id);
    ++row;
    EXPECT_EQ(row->value, 2);
    EXPECT_EQ(row->folder.name, "orphan");
    EXPECT_FALSE(row->folder.owner.has_value());
}

// NOLINTEND(misc-const-correctness)
