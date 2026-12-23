module;

// `duplicate` removed in #277 Phase 3 (add_operand helper folds union_/union_all/except_/intersect_ bodies;
// ready_statement shared by execute() and to_sql()).

#ifdef STORM_CLANG_TIDY
#include <meta> // clang-tidy segfaults on a TU without a textual <meta> (#756); the real build never defines this
#endif

export module storm_orm_statements_setop;

import std;
import storm_std_meta;
import storm_plf_hive;

import storm_orm_statements_base;
import storm_orm_statements_join;
import storm_orm_statements_orderby;
import storm_orm_where;
import storm_db_concept;

export namespace storm::orm::statements {

    enum class SetOpType : std::uint8_t { Union, UnionAll, Except, Intersect };

    template <typename T> struct SetOpOperand {
        std::string                      sql;
        orm::where::ExpressionVariantPtr where_expr;
        // True when the operand's FROM aliases T's table t1 (any join: FK, m2m, reverse-FK).
        bool base_aliased_t1 = false;
    };

    // Everything a SetOpBuilder holds. It does not depend on Ordered_, so order_by() copies it whole
    // into the ordered type and no member can be left behind (#909).
    template <typename T, storm::db::DatabaseConnection ConnType> struct SetOpState {
        std::shared_ptr<ConnType>     conn;
        std::vector<SetOpOperand<T>>  operands;
        std::vector<SetOpType>        operators;
        std::optional<OrderByWrapper> order_by_wrapper;
        std::optional<int>            limit_value;
        std::optional<int>            offset_value;
    };

    // Ordered_ is true once order_by() was called; order_by() then no longer compiles (#909).
    template <typename T, storm::db::DatabaseConnection ConnType, bool Ordered_ = false>
    class SetOpBuilder : private BaseStatement<T> {
        using Base      = BaseStatement<T>;
        using Error     = typename ConnType::Error;
        using Statement = typename ConnType::Statement;

        template <typename U, storm::db::DatabaseConnection C, bool O> friend class SetOpBuilder;

      public:
        explicit SetOpBuilder(SetOpState<T, ConnType> state) : state_(std::move(state)) {}

        // Append a new operand with the given set operator. Each public
        // union_/union_all/except_/intersect_ used to spell this body out
        // three lines at a time.
        template <typename U>
            requires std::same_as<U, T>
        auto add_operand(SetOpOperand<U> operand, SetOpType op) -> SetOpBuilder&& {
            state_.operands.push_back(std::move(operand));
            state_.operators.push_back(op);
            return std::move(*this);
        }

        // clang-format off
        template <typename U> requires std::same_as<U, T> [[nodiscard]] auto union_    (SetOpOperand<U> operand) -> SetOpBuilder&& { return add_operand(std::move(operand), SetOpType::Union);     }
        template <typename U> requires std::same_as<U, T> [[nodiscard]] auto union_all (SetOpOperand<U> operand) -> SetOpBuilder&& { return add_operand(std::move(operand), SetOpType::UnionAll);  }
        template <typename U> requires std::same_as<U, T> [[nodiscard]] auto except_   (SetOpOperand<U> operand) -> SetOpBuilder&& { return add_operand(std::move(operand), SetOpType::Except);    }
        template <typename U> requires std::same_as<U, T> [[nodiscard]] auto intersect_(SetOpOperand<U> operand) -> SetOpBuilder&& { return add_operand(std::move(operand), SetOpType::Intersect); }
        // clang-format on

        // #570: constrained here as well as on OrderByClause, so a composite-PK FK
        // selector is diagnosed at THIS call site rather than inside make_order_by_wrapper.
        // #970: only T's own columns — the operands select nothing else.
        // #909: callable once per chain, so it returns another type. Always a copy: limit() and the
        // other steps return a NAMED builder as an rvalue too, and it must stay usable (unordered).
        template <auto... Args>
            requires OrderByNotYetCalled<Ordered_> && OrderBySelectorsAreSingleColumn<Args...> &&
                     OrderBySelectorsAreColumnsOf<T, Args...>
        [[nodiscard]] auto order_by() const -> SetOpBuilder<T, ConnType, true> {
            SetOpBuilder<T, ConnType, true> ordered{state_};
            ordered.state_.order_by_wrapper = make_order_by_wrapper<T, Args...>();
            return ordered;
        }

        [[nodiscard]] auto limit(int n) -> SetOpBuilder&& {
            state_.limit_value = n;
            return std::move(*this);
        }

        [[nodiscard]] auto offset(int n) -> SetOpBuilder&& {
            state_.offset_value = n;
            return std::move(*this);
        }

        // Prepare via the L3 connection cache, reset it, rebind all params, and
        // return the ready-to-use Statement*. Shared by execute() and to_sql()
        // — previously each method spelled out the prepare/reset/bind dance.
        [[nodiscard]] auto ready_statement() -> std::expected<Statement*, Error> {
            std::string sql         = build_combined_sql();
            auto        stmt_result = state_.conn->prepare_cached(sql);
            if (!stmt_result) [[unlikely]] {
                return std::unexpected(stmt_result.error());
            }
            Statement* stmt = *stmt_result;
            stmt->reset();
            if (auto bind = bind_all_params(stmt); !bind) [[unlikely]] {
                return std::unexpected(bind.error());
            }
            return stmt;
        }

        [[nodiscard]] auto execute() -> std::expected<plf::hive<T>, Error> {
            auto stmt = ready_statement();
            if (!stmt) [[unlikely]] {
                return std::unexpected(stmt.error());
            }
            // #600: requested HERE and not in the shared ready_statement() prologue.
            // to_sql() shares that prologue but never executes or resets afterwards,
            // so opting in there would strand result_format_ = 1 on a CACHED statement
            // for the next caller that finds it by identical SQL text — precisely the
            // inheritance reset() exists to prevent. execute_query_loop() resets on
            // its way out, so the flag never outlives this call.
            //
            // Every operand selects exactly T's base columns in declaration order, which
            // extract_all_columns decodes: a plain operand, and a join operand of any kind
            // through its base-only operand SQL (#970; DISTINCT for m2m and reverse-FK, one
            // row per base entity, #1008 — see QuerySet::capture_operand). So the operands
            // combine in any mix, and the whole-row classification of T is the right
            // question for every column read.
            Base::request_binary_results(*stmt, Base::pg_binary_safe_row_);
            return execute_query_loop(*stmt);
        }

        // Return the SQL template without preparing/binding (for testing/debugging)
        [[nodiscard]] auto sql() -> std::string {
            return build_combined_sql();
        }

        [[nodiscard]] auto to_sql() -> std::expected<std::string, Error> {
            auto stmt = ready_statement();
            if (!stmt) [[unlikely]] {
                return std::unexpected(stmt.error());
            }
            return (*stmt)->expanded_sql();
        }

      private:
        // #908: a chain reads left to right on every backend. SQLite already does; PostgreSQL binds
        // INTERSECT tighter than UNION / EXCEPT, so there each INTERSECT that follows another
        // operator closes a parenthesis around everything before it: (A UNION B) INTERSECT C.
        // All the opening parentheses go first, ((A UNION B) INTERSECT C EXCEPT D) INTERSECT E.
        // Operand SQL and bind order are unchanged; ORDER BY / LIMIT still apply to the whole.
        [[nodiscard]] auto build_combined_sql() const -> std::string {
            std::string sql;

            if constexpr (db::SupportsPgDialect<ConnType>) {
                for (std::size_t i = 1; i < state_.operators.size(); ++i) {
                    if (closes_group(i)) {
                        sql += '(';
                    }
                }
            }
            for (std::size_t i = 0; i < state_.operands.size(); ++i) {
                if (i > 0) {
                    if constexpr (db::SupportsPgDialect<ConnType>) {
                        if (closes_group(i - 1)) {
                            sql += ')';
                        }
                    }
                    sql += op_to_sql(state_.operators[i - 1]);
                }
                sql += state_.operands[i].sql;
            }

            // SQLite resolves a compound's ORDER BY expressions against the leftmost
            // SELECT, so qualify with t1 when that operand aliases T's table t1.
            // PostgreSQL resolves them against the output column names: never qualify.
            bool qualify_with_t1 = false;
            if constexpr (!db::SupportsPgDialect<ConnType>) {
                qualify_with_t1 = !state_.operands.empty() && state_.operands.front().base_aliased_t1;
            }
            if (qualify_with_t1) {
                Base::template append_join_order_by<ConnType>(sql, state_.order_by_wrapper);
            } else {
                Base::template append_order_by<ConnType>(sql, state_.order_by_wrapper);
            }
            Base::template append_limit_offset<ConnType>(sql, state_.limit_value, state_.offset_value);

            return sql;
        }

        [[nodiscard]] auto bind_all_params(Statement* stmt_ptr) const -> std::expected<void, Error> {
            int param_index = 1;
            for (const auto& operand : state_.operands) {
                if (operand.where_expr) {
                    std::expected<void, Error> bind_result = orm::where::bind_params_direct<Statement, Error>(
                            *operand.where_expr, stmt_ptr, param_index
                    );
                    if (!bind_result) [[unlikely]] {
                        stmt_ptr->reset();
                        return std::unexpected(bind_result.error());
                    }
                }
            }
            return {};
        }

        [[nodiscard]] auto execute_query_loop(Statement* stmt_ptr) const noexcept
                -> std::expected<plf::hive<T>, Error> {
            plf::hive<T> results;
            int          step_result = 0;

            while ((step_result = stmt_ptr->step_raw()) == Statement::ROW_AVAILABLE) {
                T obj;
                Base::extract_all_columns(stmt_ptr, obj);
                results.insert(std::move(obj));
            }

            if (step_result != Statement::NO_MORE_ROWS) {
                stmt_ptr->reset();
                return std::unexpected(Error{step_result, stmt_ptr->get_error_message()});
            }

            stmt_ptr->reset();
            return results;
        }

        // Operator `op_index` is an INTERSECT that follows another operator (#908).
        [[nodiscard]] auto closes_group(std::size_t op_index) const -> bool {
            return op_index > 0 && state_.operators[op_index] == SetOpType::Intersect &&
                   state_.operators[op_index - 1] != SetOpType::Intersect;
        }

        static constexpr auto op_to_sql(SetOpType op) -> std::string_view {
            using enum SetOpType;
            switch (op) {
            case Union:
                return " UNION ";
            case UnionAll:
                return " UNION ALL ";
            case Except:
                return " EXCEPT ";
            case Intersect:
                return " INTERSECT ";
            } // LCOV_EXCL_START
            std::unreachable();
        }
        // LCOV_EXCL_STOP

        SetOpState<T, ConnType> state_;
    };

} // namespace storm::orm::statements
