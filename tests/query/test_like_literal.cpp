#include <gtest/gtest.h>
#include "test_db_helpers.h"

// NOLINTBEGIN(misc-const-correctness)

// #950: startswith() / endswith() / contains() match their argument as LITERAL text. Every `%`, `_`
// and escape character in it is escaped, and the SQL is `<col> LIKE ? ESCAPE '!'` on both backends.
// The case rule is LIKE's own, as for like(): SQLite folds ASCII case, PostgreSQL does not.

import storm;
import std;

using storm::Collate;
using storm::QuerySet;

#include "../../shared/models/message.h" // NOSONAR cpp:S954
#include "../../shared/models/person.h"
#include "test_fixture.h"
#include "test_seed_helpers.h"

namespace {

    // Each helper is a member of a text column's selector and of nothing else.
    template <typename Selector>
    concept HasLiteralMatchers = requires(const Selector& s) {
        s.startswith(std::string_view{});
        s.endswith(std::string_view{});
        s.contains(std::string_view{});
    };

    template <typename Selector>
    concept HasAnyLiteralMatcher = requires(const Selector& s) { s.startswith(std::string_view{}); } ||
                                   requires(const Selector& s) { s.endswith(std::string_view{}); } ||
                                   requires(const Selector& s) { s.contains(std::string_view{}); };

    using NameSelector     = std::remove_cvref_t<decltype(fields::Person.name)>;
    using NicknameSelector = std::remove_cvref_t<decltype(fields::Person.nickname)>;
    using CollatedName     = decltype(fields::Person.name.collate(Collate::Binary));

    static_assert(HasLiteralMatchers<NameSelector>);     // std::string
    static_assert(HasLiteralMatchers<NicknameSelector>); // std::optional<std::string>
    static_assert(HasLiteralMatchers<CollatedName>);     // follows like(), which CollatedField has
    static_assert(!HasAnyLiteralMatcher<std::remove_cvref_t<decltype(fields::Person.age)>>);     // int
    static_assert(!HasAnyLiteralMatcher<std::remove_cvref_t<decltype(fields::Person.salary)>>);  // double
    static_assert(!HasAnyLiteralMatcher<std::remove_cvref_t<decltype(fields::Person.score)>>);   // optional<int>
    static_assert(!HasAnyLiteralMatcher<std::remove_cvref_t<decltype(fields::Person.avatar)>>);  // BLOB
    static_assert(!HasAnyLiteralMatcher<std::remove_cvref_t<decltype(fields::Message.sender)>>); // FK
    static_assert(!HasAnyLiteralMatcher<decltype(fields::Person.age.collate(Collate::Binary))>);

} // namespace

// A std::string_view column: never executed (a view column has nothing to own the text it reads
// back), only its selector surface and the SQL it builds.
struct LikeLiteralView {
    [[= storm::primary]] int id{};
    std::string_view         label;
};

namespace fields {
    inline constexpr auto LikeLiteralView = storm::fields_of<::LikeLiteralView>;
} // namespace fields

static_assert(HasLiteralMatchers<std::remove_cvref_t<decltype(fields::LikeLiteralView.label)>>);

namespace {

    // `nickname` is NULL for ids 1, 2 and 5, so NULL handling runs on the same table.
    template <typename ConnType> class LikeLiteralTest : public StormTestFixture<Person, ConnType> {
      public:
        auto on_after_setup(const std::shared_ptr<ConnType>& /*conn*/) -> void override {
            ASSERT_TRUE((storm::test::batch_insert<Person, ConnType>(std::vector<Person>{
                    {.id = 1, .name = "50% off", .age = 10},
                    {.id = 2, .name = "500 off", .age = 20},
                    {.id = 3, .name = "a_b", .age = 30, .nickname = "wow!"},
                    {.id = 4, .name = "axb", .age = 40, .nickname = "wow"},
                    {.id = 5, .name = "dir\\file", .age = 50},
                    {.id = 6, .name = "!bang", .age = 60, .nickname = "Hello"},
            })));
        }

        // Ids of the rows a WHERE returns, sorted, so a test states the expected set directly.
        template <typename Filter> static auto ids_where(Filter&& filter) -> std::vector<int> {
            QuerySet<Person, ConnType> qs;
            auto                       result = qs.where(std::forward<Filter>(filter)).select().execute();
            EXPECT_TRUE(result.has_value()) << (result.has_value() ? "" : result.error().message());
            std::vector<int> ids;
            if (result.has_value()) {
                for (const auto& person : result.value()) {
                    ids.push_back(person.id);
                }
            }
            std::ranges::sort(ids);
            return ids;
        }

        static auto all_ids() -> std::vector<int> {
            return ids_where(fields::Person.id > 0);
        }
    };

} // namespace

TYPED_TEST_SUITE(LikeLiteralTest, DatabaseTypes);

TYPED_TEST(LikeLiteralTest, StartswithMatchesAPrefix) {
    EXPECT_EQ(TestFixture::ids_where(fields::Person.name.startswith("50")), (std::vector<int>{1, 2}));
    EXPECT_EQ(TestFixture::ids_where(fields::Person.name.startswith("a")), (std::vector<int>{3, 4}));
}

TYPED_TEST(LikeLiteralTest, EndswithMatchesASuffix) {
    EXPECT_EQ(TestFixture::ids_where(fields::Person.name.endswith(" off")), (std::vector<int>{1, 2}));
    EXPECT_EQ(TestFixture::ids_where(fields::Person.name.endswith("b")), (std::vector<int>{3, 4}));
}

TYPED_TEST(LikeLiteralTest, ContainsMatchesAnywhere) {
    EXPECT_EQ(TestFixture::ids_where(fields::Person.name.contains("0 o")), (std::vector<int>{2}));
    EXPECT_EQ(TestFixture::ids_where(fields::Person.name.contains("an")), (std::vector<int>{6}));
}

TYPED_TEST(LikeLiteralTest, NoMatchReturnsNothing) {
    EXPECT_TRUE(TestFixture::ids_where(fields::Person.name.contains("zzz")).empty());
    EXPECT_TRUE(TestFixture::ids_where(fields::Person.name.startswith("off")).empty());
    EXPECT_TRUE(TestFixture::ids_where(fields::Person.name.endswith("50")).empty());
}

// Unescaped, "50%" would be the pattern "50%%" and match "500 off" too.
TYPED_TEST(LikeLiteralTest, PercentIsLiteral) {
    EXPECT_EQ(TestFixture::ids_where(fields::Person.name.startswith("50%")), (std::vector<int>{1}));
    EXPECT_EQ(TestFixture::ids_where(fields::Person.name.contains("%")), (std::vector<int>{1}));
    EXPECT_EQ(TestFixture::ids_where(fields::Person.name.endswith("% off")), (std::vector<int>{1}));
}

// Unescaped, "_" matches any one character, so "a_b" would also match "axb".
TYPED_TEST(LikeLiteralTest, UnderscoreIsLiteral) {
    EXPECT_EQ(TestFixture::ids_where(fields::Person.name.contains("_")), (std::vector<int>{3}));
    EXPECT_EQ(TestFixture::ids_where(fields::Person.name.startswith("a_")), (std::vector<int>{3}));
    EXPECT_EQ(TestFixture::ids_where(fields::Person.name.endswith("_b")), (std::vector<int>{3}));
}

// The escape character itself is escaped, so it matches only itself.
TYPED_TEST(LikeLiteralTest, EscapeCharacterIsLiteral) {
    EXPECT_EQ(TestFixture::ids_where(fields::Person.name.contains("!")), (std::vector<int>{6}));
    EXPECT_EQ(TestFixture::ids_where(fields::Person.name.startswith("!b")), (std::vector<int>{6}));
    EXPECT_EQ(TestFixture::ids_where(fields::Person.nickname.endswith("!")), (std::vector<int>{3}));
    EXPECT_TRUE(TestFixture::ids_where(fields::Person.name.contains("!!")).empty());
}

// A backslash is PostgreSQL's DEFAULT LIKE escape. The explicit ESCAPE clause makes it ordinary text.
TYPED_TEST(LikeLiteralTest, BackslashIsLiteral) {
    EXPECT_EQ(TestFixture::ids_where(fields::Person.name.contains("\\")), (std::vector<int>{5}));
    EXPECT_EQ(TestFixture::ids_where(fields::Person.name.contains("r\\f")), (std::vector<int>{5}));
    EXPECT_TRUE(TestFixture::ids_where(fields::Person.name.contains("\\f\\")).empty());
}

// An argument that is nothing but metacharacters matches only those characters.
TYPED_TEST(LikeLiteralTest, ArgumentMadeOfMetacharactersOnly) {
    EXPECT_TRUE(TestFixture::ids_where(fields::Person.name.contains("%_!")).empty());
    EXPECT_TRUE(TestFixture::ids_where(fields::Person.name.contains("__")).empty());
}

// An empty argument is a pattern of only `%`: every non-NULL value matches, the empty string too.
TYPED_TEST(LikeLiteralTest, EmptyArgumentMatchesEveryNonNullValue) {
    const auto all = TestFixture::all_ids();
    EXPECT_EQ(TestFixture::ids_where(fields::Person.name.startswith("")), all);
    EXPECT_EQ(TestFixture::ids_where(fields::Person.name.endswith("")), all);
    EXPECT_EQ(TestFixture::ids_where(fields::Person.name.contains("")), all);
    EXPECT_EQ(TestFixture::ids_where(fields::Person.nickname.contains("")), (std::vector<int>{3, 4, 6}));
}

TYPED_TEST(LikeLiteralTest, EmptyArgumentMatchesTheEmptyString) {
    QuerySet<Person, TypeParam> qs;
    auto                        inserted = qs.insert(Person{.name = "", .age = 70}).execute();
    ASSERT_TRUE(inserted.has_value()) << inserted.error().message();
    const auto id = static_cast<int>(inserted.value());
    EXPECT_TRUE(std::ranges::contains(TestFixture::ids_where(fields::Person.name.startswith("")), id));
}

// SQL three-valued logic: NULL LIKE ... is NULL, so a NULL row is omitted.
TYPED_TEST(LikeLiteralTest, NullColumnIsOmitted) {
    EXPECT_EQ(TestFixture::ids_where(fields::Person.nickname.startswith("wow")), (std::vector<int>{3, 4}));
    EXPECT_EQ(TestFixture::ids_where(fields::Person.nickname.endswith("o")), (std::vector<int>{6}));
}

TYPED_TEST(LikeLiteralTest, ComposesWithAndOr) {
    EXPECT_EQ(
            TestFixture::ids_where(fields::Person.name.startswith("50") && fields::Person.age > 10),
            (std::vector<int>{2})
    );
    EXPECT_EQ(
            TestFixture::ids_where(fields::Person.name.contains("_") || fields::Person.name.endswith("off")),
            (std::vector<int>{1, 2, 3})
    );
    EXPECT_EQ(
            TestFixture::ids_where(
                    (fields::Person.name.startswith("a") || fields::Person.name.startswith("!")) &&
                    fields::Person.nickname.contains("w")
            ),
            (std::vector<int>{3, 4})
    );
}

// The argument is copied into the expression, so a temporary cannot dangle by bind time.
TYPED_TEST(LikeLiteralTest, AcceptsAStdStringTemporary) {
    EXPECT_EQ(TestFixture::ids_where(fields::Person.name.startswith(std::string{"50%"})), (std::vector<int>{1}));
}

// like() keeps the backend's own case rule, and so do these helpers: only SQLite folds ASCII case.
TYPED_TEST(LikeLiteralTest, CaseRuleIsLikesOwn) {
    const auto matched = TestFixture::ids_where(fields::Person.name.startswith("A_"));
    if constexpr (std::same_as<TypeParam, storm::db::sqlite::Connection>) {
        EXPECT_EQ(matched, (std::vector<int>{3})) << "SQLite LIKE is case-insensitive for ASCII";
    } else {
        EXPECT_TRUE(matched.empty()) << "PostgreSQL LIKE is case-sensitive";
    }
}

TYPED_TEST(LikeLiteralTest, EmitsLikeWithAnEscapeClause) {
    QuerySet<Person, TypeParam> qs;
    for (const auto& sql :
         {qs.where(fields::Person.name.startswith("a")).select().sql(),
          qs.where(fields::Person.name.endswith("a")).select().sql(),
          qs.where(fields::Person.name.contains("a")).select().sql()}) {
        EXPECT_TRUE(sql.ends_with(R"(WHERE "name" LIKE ? ESCAPE '!')")) << sql;
    }
}

// The argument is bound, never spliced into the text.
TYPED_TEST(LikeLiteralTest, ArgumentIsBoundNotInlined) {
    QuerySet<Person, TypeParam> qs;
    const auto                  sql = qs.where(fields::Person.name.contains("O'NE")).select().sql();
    EXPECT_FALSE(sql.contains("O'NE")) << sql;
}

// The new helpers leave like() / ilike() byte-identical: neither gains an ESCAPE clause.
TYPED_TEST(LikeLiteralTest, LikeAndIlikeSqlAreUnchanged) {
    QuerySet<Person, TypeParam> qs;
    const auto                  like_sql  = qs.where(fields::Person.name.like("a%")).select().sql();
    const auto                  ilike_sql = qs.where(fields::Person.name.ilike("a%")).select().sql();
    EXPECT_TRUE(like_sql.contains(R"(WHERE "name" LIKE ?)")) << like_sql;
    EXPECT_FALSE(like_sql.contains("ESCAPE")) << like_sql;
    EXPECT_TRUE(ilike_sql.contains(R"(WHERE lower("name") LIKE lower(?))")) << ilike_sql;
    EXPECT_FALSE(ilike_sql.contains("ESCAPE")) << ilike_sql;
    // like() still treats its argument as a pattern.
    EXPECT_EQ(TestFixture::ids_where(fields::Person.name.like("a_b")), (std::vector<int>{3, 4}));
}

// Repeating one helper with different arguments reuses the cached statement and binds afresh.
TYPED_TEST(LikeLiteralTest, RepeatedQueriesBindTheirOwnArgument) {
    EXPECT_EQ(TestFixture::ids_where(fields::Person.name.startswith("5")), (std::vector<int>{1, 2}));
    EXPECT_EQ(TestFixture::ids_where(fields::Person.name.startswith("a")), (std::vector<int>{3, 4}));
    EXPECT_EQ(TestFixture::ids_where(fields::Person.name.startswith("5")), (std::vector<int>{1, 2}));
}

TYPED_TEST(LikeLiteralTest, ConditionalUpdate) {
    QuerySet<Person, TypeParam> qs;
    auto                        updated = qs.where(fields::Person.name.startswith("50%"))
                           .template update<fields::Person.age>(Person{.age = 99})
                           .execute();
    ASSERT_TRUE(updated.has_value()) << updated.error().message();
    EXPECT_EQ(TestFixture::ids_where(fields::Person.age == 99), (std::vector<int>{1}));
    EXPECT_EQ(TestFixture::ids_where(fields::Person.age == 20), (std::vector<int>{2}));
}

TYPED_TEST(LikeLiteralTest, ConditionalErase) {
    QuerySet<Person, TypeParam> qs;
    auto erased = qs.where(fields::Person.name.contains("_") || fields::Person.name.contains("%")).erase().execute();
    ASSERT_TRUE(erased.has_value()) << erased.error().message();
    EXPECT_EQ(TestFixture::all_ids(), (std::vector<int>{2, 4, 5, 6}));
}

TYPED_TEST(LikeLiteralTest, Having) {
    QuerySet<Person, TypeParam> qs;
    auto                        result =
            qs.template group_by<fields::Person.name>().having(fields::Person.name.endswith("% off")).count().execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    std::vector<std::string> names;
    for (const auto& [name, count] : result.value()) {
        names.push_back(name);
        EXPECT_EQ(count, 1);
    }
    EXPECT_EQ(names, (std::vector<std::string>{"50% off"}));
}

namespace {

    // Message and Person both have `id`; over a JOIN the base table is aliased t1 (#785), so the
    // LIKE operand must be the qualified column.
    template <typename ConnType> class LikeLiteralJoinTest : public StormTestFixture<Message, ConnType, Person> {};

} // namespace

TYPED_TEST_SUITE(LikeLiteralJoinTest, DatabaseTypes);

TYPED_TEST(LikeLiteralJoinTest, BaseColumnIsQualifiedUnderJoin) {
    QuerySet<Person, TypeParam>  people;
    QuerySet<Message, TypeParam> qs;
    auto                         sender = people.insert(Person{.id = 0, .name = "Ann", .age = 30}).execute();
    ASSERT_TRUE(sender.has_value()) << sender.error().message();
    const Person ann{.id = static_cast<int>(sender.value())};
    ASSERT_TRUE(qs.insert(Message{.id = 0, .content = "save 50% now", .value = 1, .sender = ann}).execute());
    ASSERT_TRUE(qs.insert(Message{.id = 0, .content = "save 500 now", .value = 2, .sender = ann}).execute());

    auto query = qs.where(fields::Message.content.contains("50%")).template join<fields::Message.sender>().select();

    EXPECT_TRUE(query.sql().contains(R"(t1."content" LIKE ? ESCAPE '!')")) << query.sql();
    auto result = query.execute();
    ASSERT_TRUE(result.has_value()) << result.error().message();
    ASSERT_EQ(result.value().size(), 1U) << "the qualified LIKE must match through the JOIN";
    EXPECT_EQ(result.value().begin()->content, "save 50% now");
}

TYPED_TEST(LikeLiteralJoinTest, JoinedModelColumnStaysBare) {
    QuerySet<Message, TypeParam> qs;
    auto query = qs.where(fields::Person.name.startswith("A")).template join<fields::Message.sender>().select();
    EXPECT_TRUE(query.sql().contains(R"( "name" LIKE ? ESCAPE '!')")) << query.sql();
}

namespace {

    // COLLATE names (BINARY/NOCASE/RTRIM) exist on SQLite only, as in test_collate.cpp.
    template <typename ConnType> class LikeLiteralCollateTest : public LikeLiteralTest<ConnType> {};

    using SqliteOnly = ::testing::Types<storm::db::sqlite::Connection>;

} // namespace

TYPED_TEST_SUITE(LikeLiteralCollateTest, SqliteOnly);

TYPED_TEST(LikeLiteralCollateTest, CollatedFieldEscapesToo) {
    const auto name = fields::Person.name.collate(Collate::Binary);
    EXPECT_EQ(TestFixture::ids_where(name.startswith("50%")), (std::vector<int>{1}));
    EXPECT_EQ(TestFixture::ids_where(name.contains("_")), (std::vector<int>{3}));
    EXPECT_EQ(TestFixture::ids_where(name.startswith("!b")), (std::vector<int>{6}));

    QuerySet<Person, TypeParam> qs;
    const auto                  sql = qs.where(name.contains("x")).select().sql();
    EXPECT_TRUE(sql.contains(R"("name" COLLATE BINARY LIKE ? ESCAPE '!')")) << sql;
}

TEST(LikeLiteralViewColumn, BuildsTheSameSql) {
    const auto sql = storm::orm::where::to_sql(*fields::LikeLiteralView.label.endswith("%").get());
    EXPECT_EQ(sql, R"("label" LIKE ? ESCAPE '!')");
}

// The bound pattern: metacharacters escaped with '!', then a % on each free side.
TEST(LikeLiteralPattern, EscapesThenAnchors) {
    using storm::orm::where::literal_like_pattern;
    using enum storm::orm::where::LiteralMatch;
    EXPECT_EQ(literal_like_pattern("50%", StartsWith), "50!%%");
    EXPECT_EQ(literal_like_pattern("_b", EndsWith), "%!_b");
    EXPECT_EQ(literal_like_pattern("a!b", Contains), "%a!!b%");
    EXPECT_EQ(literal_like_pattern("C:\\x", Contains), "%C:\\x%");
    EXPECT_EQ(literal_like_pattern("", StartsWith), "%");
    EXPECT_EQ(literal_like_pattern("", EndsWith), "%");
    EXPECT_EQ(literal_like_pattern("", Contains), "%%");
}

// NOLINTEND(misc-const-correctness)
