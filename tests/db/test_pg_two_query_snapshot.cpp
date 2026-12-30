/**
 * @file test_pg_two_query_snapshot.cpp
 * @brief The m2m / reverse-FK eager load reads one snapshot on PostgreSQL (#1127)
 *
 * The load runs Q1 (base entities) and then one Q2 per relation. A write that another session
 * commits between them must not change which base rows Q2 selects.
 *
 * Two real connections to a live server: the reader is a FakeConn with no failure armed, so every
 * call reaches libpq; its only job is to run the second connection's commit right before the Nth
 * PQexecPrepared. Q1 is the first one of a load, so "before the 2nd" is exactly between Q1 and Q2,
 * with no threads and no timing.
 */

#include <gtest/gtest.h>
#include <meta>

// Textual includes must precede `import std;` (COMPILER_ISSUES.md section 9).
#include "test_db_helpers.h"
#include <libpq-fe.h>

import std;
import storm;
import storm_db_default_connection;

#include "../query/test_m2m_models.h"        // NOSONAR cpp:S954 - must follow the imports
#include "../query/test_reverse_fk_models.h" // NOSONAR cpp:S954 - must follow the imports
#include "fake_pq_api.hpp"                   // NOSONAR cpp:S954 - must follow the imports

namespace {

    using SnapshotConn    = fake_pq::FakeConn;
    using SnapshotConfig  = fake_pq::FakePqConfig;
    using SnapshotDefault = storm::db::BasicDefaultConnection<SnapshotConn>;
    using WriterConn      = storm::db::postgresql::Connection;

    template <typename Model> using SnapshotQuerySet = storm::BasicQuerySet<Model, SnapshotConn>;

    class PgTwoQuerySnapshotTest : public ::testing::Test {
      public:
        std::shared_ptr<SnapshotConn> reader_;
        std::shared_ptr<WriterConn>   writer_;

        auto SetUp() -> void override {
            SnapshotConfig::reset();
            if (!storm::test::backend_available<WriterConn>()) {
                GTEST_SKIP() << "PostgreSQL not available (STORM_PG_CONNSTR=off or server unreachable)";
            }
            const std::string connstr = storm::test::get_connection_string<WriterConn>();
            ASSERT_TRUE(SnapshotDefault::set(connstr).has_value());
            reader_     = SnapshotDefault::get();
            auto opened = WriterConn::open(connstr);
            ASSERT_TRUE(opened.has_value());
            writer_ = std::make_shared<WriterConn>(std::move(*opened));
            // Both connections work in this process's test schema.
            ASSERT_NO_FATAL_FAILURE(storm::test::pg_schema_init<WriterConn>(reader_));
            ASSERT_NO_FATAL_FAILURE(storm::test::pg_schema_init<WriterConn>(writer_));
        }

        auto TearDown() -> void override {
            SnapshotConfig::reset();
            SnapshotDefault::clear();
            reader_.reset();
            if (writer_) {
                storm::test::rollback_test_txn<WriterConn>(writer_);
            }
        }

        template <typename... Models> auto create_tables() -> void {
            ASSERT_TRUE((
                    storm::orm::schema::SchemaStatement<Models>::create_table_if_not_exists(reader_).has_value() && ...
            ));
        }

        // Alice(20) -> [Math, Physics], Bob(22) -> [Math], Carol(25) -> [].
        auto seed_m2m() -> void {
            create_tables<Course, Student>();
            storm::test::seed_students<SnapshotConn>();
        }

        // Alice(20) -> [T1, T2], Bob(22) -> [T3], Carol(25) -> [].
        auto seed_reverse_fk() -> void {
            create_tables<RfPerson, RfTask>();
            storm::test::seed_rf_people<SnapshotConn>();
        }

        // The writer commits `sql` right before the reader's `nth` next prepared execution.
        auto commit_before_execution(int nth, std::string sql) -> void {
            SnapshotConfig::before_exec_prepared(nth, [this, sql = std::move(sql)] {
                const auto committed = writer_->execute(sql);
                EXPECT_TRUE(committed.has_value()) << sql;
            });
        }

        // Without this a test could pass because the write never happened.
        static auto expect_commit_ran() -> void {
            EXPECT_FALSE(SnapshotConfig::exec_prepared_hook_pending()) << "the writer never committed";
        }

        // The value SHOW returns inside a new default transaction of the reader.
        auto setting(std::string_view name) -> std::string {
            std::string sql{"SHOW "};
            sql += name;
            auto stmt = reader_->prepare(sql);
            if (!stmt.has_value() || !stmt->step().value_or(false)) {
                ADD_FAILURE() << sql;
                return {};
            }
            return std::string{stmt->extract_text_view(0)};
        }
    };

    // Moves Alice out of `age < 30` / behind Bob in `ORDER BY age`.
    constexpr std::string_view kAgeStudent = "UPDATE student SET age = 99 WHERE id = 1";
    constexpr std::string_view kAgePerson  = "UPDATE rfperson SET age = 99 WHERE id = 1";

    // "Alice=2 Bob=1": every entity with the size of its container, in result order.
    template <typename Rows, typename Container> auto summary(const Rows& rows, Container container) -> std::string {
        std::string out;
        for (const auto& row : rows) {
            out += out.empty() ? "" : " ";
            out += row.name;
            out += '=';
            out += std::to_string((row.*container).size());
        }
        return out;
    }

    TEST_F(PgTwoQuerySnapshotTest, M2MInnerKeepsTheEntityQ1Selected) {
        ASSERT_NO_FATAL_FAILURE(seed_m2m());
        commit_before_execution(2, std::string{kAgeStudent});

        auto rows = SnapshotQuerySet<Student>{}
                            .join<fields::Student.courses>()
                            .where(fields::Student.age < 30)
                            .order_by<fields::Student.id>()
                            .select()
                            .execute();

        ASSERT_TRUE(rows.has_value()) << rows.error().message();
        expect_commit_ran();
        EXPECT_EQ(summary(*rows, &Student::courses), "Alice=2 Bob=1");
    }

    TEST_F(PgTwoQuerySnapshotTest, M2MLeftKeepsTheRelatedRows) {
        ASSERT_NO_FATAL_FAILURE(seed_m2m());
        commit_before_execution(2, std::string{kAgeStudent});

        auto rows = SnapshotQuerySet<Student>{}
                            .left_join<fields::Student.courses>()
                            .where(fields::Student.age < 30)
                            .order_by<fields::Student.id>()
                            .select()
                            .execute();

        ASSERT_TRUE(rows.has_value()) << rows.error().message();
        expect_commit_ran();
        EXPECT_EQ(summary(*rows, &Student::courses), "Alice=2 Bob=1 Carol=0");
    }

    // One Q2 per relation: the write lands between the first Q2 and the second.
    TEST_F(PgTwoQuerySnapshotTest, EveryRelationReadsTheSameSnapshot) {
        ASSERT_NO_FATAL_FAILURE((create_tables<Course, Club, Member>()));
        ASSERT_NO_FATAL_FAILURE(storm::test::seed_members<SnapshotConn>());
        commit_before_execution(3, "UPDATE member SET age = 99 WHERE id = 1");

        auto rows = SnapshotQuerySet<Member>{}
                            .join<fields::Member.courses, fields::Member.clubs>()
                            .where(fields::Member.age < 40)
                            .select()
                            .execute();

        ASSERT_TRUE(rows.has_value()) << rows.error().message();
        expect_commit_ran();
        EXPECT_EQ(summary(*rows, &Member::courses), "Ann=2");
        EXPECT_EQ(summary(*rows, &Member::clubs), "Ann=1");
    }

    TEST_F(PgTwoQuerySnapshotTest, ReverseFkInnerKeepsTheEntityQ1Selected) {
        ASSERT_NO_FATAL_FAILURE(seed_reverse_fk());
        commit_before_execution(2, std::string{kAgePerson});

        auto rows = SnapshotQuerySet<RfPerson>{}
                            .join<fields::RfPerson.tasks>()
                            .where(fields::RfPerson.age < 30)
                            .order_by<fields::RfPerson.id>()
                            .select()
                            .execute();

        ASSERT_TRUE(rows.has_value()) << rows.error().message();
        expect_commit_ran();
        EXPECT_EQ(summary(*rows, &RfPerson::tasks), "Alice=2 Bob=1");
    }

    TEST_F(PgTwoQuerySnapshotTest, ReverseFkLeftKeepsTheRelatedRows) {
        ASSERT_NO_FATAL_FAILURE(seed_reverse_fk());
        commit_before_execution(2, std::string{kAgePerson});

        auto rows = SnapshotQuerySet<RfPerson>{}
                            .left_join<fields::RfPerson.tasks>()
                            .where(fields::RfPerson.age < 30)
                            .order_by<fields::RfPerson.id>()
                            .select()
                            .execute();

        ASSERT_TRUE(rows.has_value()) << rows.error().message();
        expect_commit_ran();
        EXPECT_EQ(summary(*rows, &RfPerson::tasks), "Alice=2 Bob=1 Carol=0");
    }

    // LIMIT 1 in both queries: without one snapshot Q1 picks Alice and Q2 picks Bob.
    TEST_F(PgTwoQuerySnapshotTest, FirstKeepsTheEntityQ1Selected) {
        ASSERT_NO_FATAL_FAILURE(seed_m2m());
        commit_before_execution(2, std::string{kAgeStudent});

        auto first = SnapshotQuerySet<Student>{}
                             .join<fields::Student.courses>()
                             .order_by<fields::Student.age>()
                             .first()
                             .execute();

        ASSERT_TRUE(first.has_value()) << first.error().message();
        expect_commit_ran();
        ASSERT_TRUE(first->has_value()) << "the entity Q1 returned was dropped";
        EXPECT_EQ((*first)->name, "Alice");
        EXPECT_EQ((*first)->courses.size(), 2U);
    }

    TEST_F(PgTwoQuerySnapshotTest, GetKeepsTheEntityQ1Selected) {
        ASSERT_NO_FATAL_FAILURE(seed_reverse_fk());
        commit_before_execution(2, std::string{kAgePerson});

        auto person = SnapshotQuerySet<RfPerson>{}
                              .join<fields::RfPerson.tasks>()
                              .where(fields::RfPerson.age == 20)
                              .get()
                              .execute();

        ASSERT_TRUE(person.has_value()) << person.error().message();
        expect_commit_ran();
        EXPECT_EQ(person->name, "Alice");
        EXPECT_EQ(person->tasks.size(), 2U);
    }

    // The load joins the caller's transaction, whose isolation level decides what Q2 sees. SET
    // TRANSACTION right after begin() is how a caller asks for one snapshot (documented in
    // JOIN_OPERATIONS.md).
    TEST_F(PgTwoQuerySnapshotTest, CallerTransactionKeepsItsOwnIsolationLevel) {
        struct Case {
            std::string_view level;
            std::string_view alice; // what the load reports, the write landing between Q1 and Q2
        };
        ASSERT_NO_FATAL_FAILURE(seed_m2m());

        for (const auto& [level, alice] : {Case{"READ COMMITTED", "Alice=0"}, Case{"REPEATABLE READ", "Alice=2"}}) {
            SCOPED_TRACE(level);
            ASSERT_TRUE(writer_->execute("UPDATE student SET age = 20 WHERE id = 1").has_value());
            auto txn = storm::begin(reader_);
            ASSERT_TRUE(txn.has_value());
            std::string set_level{"SET TRANSACTION ISOLATION LEVEL "};
            set_level += level;
            ASSERT_TRUE(reader_->execute(set_level).has_value());
            commit_before_execution(2, std::string{kAgeStudent});
            const int commands_before = SnapshotConfig::get_exec_call_count();

            auto rows = SnapshotQuerySet<Student>{}
                                .left_join<fields::Student.courses>()
                                .where(fields::Student.age == 20)
                                .select()
                                .execute();

            ASSERT_TRUE(rows.has_value()) << rows.error().message();
            expect_commit_ran();
            EXPECT_EQ(summary(*rows, &Student::courses), alice);
            EXPECT_EQ(SnapshotConfig::get_exec_call_count(), commands_before) << "no nested BEGIN or COMMIT";
            EXPECT_TRUE(reader_->in_transaction()) << "the caller still owns the transaction";
            // Not read-only: the load must not restrict the caller's transaction.
            EXPECT_TRUE(reader_->execute("UPDATE student SET name = name WHERE id = 2").has_value());
            EXPECT_TRUE(txn->commit().has_value());
        }
    }

    // The isolation level and READ ONLY belong to the load's transaction only, whether it
    // committed or rolled back.
    TEST_F(PgTwoQuerySnapshotTest, ConnectionReturnsToItsDefaultsAfterTheLoad) {
        ASSERT_NO_FATAL_FAILURE(seed_m2m());
        const std::string default_level = setting("transaction_isolation");
        SnapshotConfig::reset();

        for (const bool fail_q2 : {false, true}) {
            SCOPED_TRACE(fail_q2 ? "Q2 fails" : "load succeeds");
            if (fail_q2) {
                reader_->clear_statement_cache(); // so that Q2 is prepared again, and can fail there
                SnapshotConfig::reset();
                SnapshotConfig::prepare_fails_on_call(2);
            }

            auto rows = SnapshotQuerySet<Student>{}.join<fields::Student.courses>().select().execute();

            EXPECT_EQ(rows.has_value(), !fail_q2);
            EXPECT_FALSE(reader_->in_transaction());
            EXPECT_EQ(PQtransactionStatus(reader_->get()), PQTRANS_IDLE);
            SnapshotConfig::reset();
            EXPECT_EQ(setting("transaction_isolation"), default_level);
            EXPECT_EQ(setting("transaction_read_only"), "off");
            Course const course{.title = "Chemistry"};
            EXPECT_TRUE(SnapshotQuerySet<Course>{}.insert(course).execute().has_value());
        }
    }

} // namespace
