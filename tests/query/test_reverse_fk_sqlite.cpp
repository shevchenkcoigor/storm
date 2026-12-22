#include <gtest/gtest.h>
#include "test_db_helpers.h"

// This TU supplies the SQLite half of test_reverse_fk_body.h;
// test_reverse_fk_pg.cpp supplies the other half. See that header's own comment
// for the compile-time-TU-split rationale.
#define STORM_SPLIT_TYPES DatabaseTypesSqliteHalf
#define STORM_SPLIT_TYPE_NAMES DatabaseTypesSqliteHalfNames
#include "test_reverse_fk_body.h"
using storm::create_table_sql;
#undef STORM_SPLIT_TYPE_NAMES
#undef STORM_SPLIT_TYPES

// ReverseFKSchemaTest and ReverseFKDisambigSqlTest live only in this half:
// they assert on create_table_sql<>()/get_complete_sql() text (the latter
// hardcodes storm::db::sqlite::Connection regardless of ConnType) —
// duplicating them into both split TUs would link-error on a repeated
// GoogleTest symbol.

// NOLINTBEGIN(misc-const-correctness) — matches the suppression these tests
// sat under in the pre-split file (test_reverse_fk_body.h:19).

// QuerySet deletes select() / first() / get() / rows() after a reverse-FK join with a selector that
// has no reverse_fk container (#1047). Compile-time only, so one backend is enough.
namespace {

    using storm::QuerySet;

    template <typename QS>
    concept CanSelect = requires(QS qs) { qs.select(); };
    template <typename QS>
    concept CanFirst = requires(QS qs) { qs.first(); };
    template <typename QS>
    concept CanGet = requires(QS qs) { qs.get(); };
    template <typename QS>
    concept CanRows = requires(QS qs) { qs.rows(); };

    template <typename QS>
    concept LoadsEntities = CanSelect<QS> && CanFirst<QS> && CanGet<QS> && CanRows<QS>;
    template <typename QS>
    concept DeletesLoading = !CanSelect<QS> && !CanFirst<QS> && !CanGet<QS> && !CanRows<QS>;

    template <typename QS>
    concept Aggregates = requires(QS qs) {
        qs.count();
        qs.distinct();
        qs.erase();
    };
    template <typename Left, typename Right>
    concept CombinesWith = requires(Left left, Right right) {
        left.union_(right);
        left.union_all(right);
        left.except_(right);
        left.intersect_(right);
    };

    using People    = QuerySet<RfPerson>;
    using Reporters = QuerySet<RfReporter>;

    // No selector has a container.
    using ByAuthor     = decltype(std::declval<Reporters>().join<fields::RfBug.author>());
    using LeftByAuthor = decltype(std::declval<Reporters>().left_join<fields::RfBug.author>());
    static_assert(LoadsEntities<Reporters>);
    static_assert(DeletesLoading<ByAuthor>);
    static_assert(DeletesLoading<LeftByAuthor>);
    static_assert(
            DeletesLoading<decltype(std::declval<Reporters>().join<fields::RfBug.author, fields::RfBug.reviewer>())>
    );

    // Only one of two selectors has a container, in either order.
    using Partial     = decltype(std::declval<People>().join<fields::RfPerson.tasks, fields::RfMemo.author>());
    using LeftPartial = decltype(std::declval<People>().left_join<fields::RfMemo.author, fields::RfPerson.tasks>());
    static_assert(DeletesLoading<Partial>);
    static_assert(DeletesLoading<LeftPartial>);

    // The flag survives every method that returns a QuerySet.
    static_assert(DeletesLoading<decltype(std::declval<Partial>().where(fields::RfPerson.id == 1))>);
    static_assert(DeletesLoading<decltype(std::declval<Partial>().order_by<fields::RfPerson.id>())>);
    static_assert(DeletesLoading<decltype(std::declval<Partial>().limit(1))>);
    static_assert(DeletesLoading<decltype(std::declval<Partial>().offset(1))>);
    static_assert(DeletesLoading<decltype(std::declval<Partial>().to_finalized())>);
    static_assert(DeletesLoading<decltype(std::declval<Partial>()
                                                  .where(fields::RfPerson.id == 1)
                                                  .order_by<fields::RfPerson.id>()
                                                  .limit(1)
                                                  .offset(1))>);
    static_assert(DeletesLoading<decltype(std::declval<People>().limit(1).join<fields::RfMemo.author>())>);

    // Everything else still works.
    static_assert(Aggregates<ByAuthor>);
    static_assert(Aggregates<Partial>);
    static_assert(CombinesWith<Partial, Partial>);
    static_assert(CombinesWith<Partial, People>);
    static_assert(CombinesWith<People, Partial>);
    static_assert(!CombinesWith<decltype(std::declval<Partial>().limit(1)), People>);

    // A join with a container for every selector keeps the type; so does the model's own selector for it.
    static_assert(std::same_as<decltype(std::declval<People>().join<fields::RfPerson.tasks>()), People>);
    static_assert(std::same_as<decltype(std::declval<People>().left_join<fields::RfTask.assignee>()), People>);
    static_assert(
            std::same_as<decltype(std::declval<QuerySet<RfTask>>().join<fields::RfTask.assignee>()), QuerySet<RfTask>>
    );
    static_assert(LoadsEntities<People>);
    static_assert(LoadsEntities<decltype(std::declval<People>().join<fields::RfPerson.tasks>().limit(1))>);
    // A later join replaces the earlier one, so its selectors decide.
    static_assert(std::same_as<decltype(std::declval<Partial>().join<fields::RfPerson.tasks>()), People>);

} // namespace

TEST(ReverseFKSchemaTest, BaseTableHasNoReverseContainerColumn) {
    const auto& sql = create_table_sql<RfPerson>();
    EXPECT_FALSE(sql.contains("tasks")) << sql;
    EXPECT_TRUE(sql.contains("name")) << sql;
    EXPECT_TRUE(sql.contains("age")) << sql;
}

TEST(ReverseFKSchemaTest, OwnerTableHasFkColumn) {
    const auto& sql = create_table_sql<RfTask>();
    EXPECT_TRUE(sql.contains("assignee_id")) << sql;
}

// The two selectors generate different ON columns (author_id vs reviewer_id).
TEST(ReverseFKDisambigSqlTest, DistinctFkColumnsInJoinSql) {
    using AuthorJS = stmt::
            ReverseFKJoinStatement<RfReporter, storm::db::sqlite::Connection, stmt::JoinType::Left, ^^RfBug::author>;
    using ReviewerJS = stmt::
            ReverseFKJoinStatement<RfReporter, storm::db::sqlite::Connection, stmt::JoinType::Left, ^^RfBug::reviewer>;
    EXPECT_TRUE(AuthorJS::get_complete_sql().contains(R"(t2."author_id" = t1."id")")) << AuthorJS::get_complete_sql();
    EXPECT_TRUE(ReviewerJS::get_complete_sql().contains(R"(t2."reviewer_id" = t1."id")"))
            << ReviewerJS::get_complete_sql();
}

// NOLINTEND(misc-const-correctness)
