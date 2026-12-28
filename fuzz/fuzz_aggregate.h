#pragma once

// Shared by the aggregate harnesses (fuzz_having, fuzz_aggregate_where, fuzz_group_by_combinations):
// a model with a nullable FK, its rows, and one aggregate query run through Storm on DB A and as
// hand-written SQL on DB B, with the results compared (fuzz_oracle.h).
//
//   - Clauses holds what a query may carry: a join, WHERE, HAVING, LIMIT, OFFSET, ORDER BY.
//   - Aggregates pairs a chain of Storm aggregates with its SELECT list; GroupKeys pairs the selectors
//     of group_by<>() with their columns.
//   - check_scalar() runs the aggregates over all rows, check_grouped() per group.
//
// The twin always names a column through its table (g."number"), joined or not. FuzzGroupOwner has columns
// named like FuzzGroupModel's, so Storm emitting an unqualified one in a join fails as ambiguous.
//
// IMPORTANT: include AFTER `import storm; import std;`, with <meta>, <sqlite3.h>, <cstdio> and
// <cstdlib> already included textually BEFORE the imports (see fuzz_models.h and fuzz_oracle.h).

#include "fuzz_where.h"

// NOLINTBEGIN(modernize-use-trailing-return-type,cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)

struct FuzzGroupOwner {
    [[= storm::primary]] int id{};
    int number{};
    std::string text;
    int grade{};
};

struct FuzzGroupModel {
    [[= storm::primary]] int id{};
    int number{};
    std::string text;
    double real{};
    std::optional<int> rank;
    std::int64_t big{};
    [[= storm::fk<>]] std::optional<FuzzGroupOwner> owner;
};

// Field selectors (#518). The two-line form, like fuzz_models.h.
namespace fields {
struct FuzzGroupOwnerT;
consteval { std::meta::define_aggregate(^^FuzzGroupOwnerT, storm::field_specs_for(^^FuzzGroupOwner)); }
inline constexpr FuzzGroupOwnerT FuzzGroupOwner{};
struct FuzzGroupModelT;
consteval { std::meta::define_aggregate(^^FuzzGroupModelT, storm::field_specs_for(^^FuzzGroupModel)); }
inline constexpr FuzzGroupModelT FuzzGroupModel{};
} // namespace fields

template <> struct fuzz_where::Table<FuzzGroupOwner> {
    static constexpr std::string_view INSERT =
        R"(INSERT INTO "fuzzgroupowner" ("id", "number", "text", "grade") VALUES (?, ?, ?, ?))";
    static auto values(const FuzzGroupOwner &row) -> std::vector<RawValue> {
        return {to_raw(row.id), to_raw(row.number), to_raw(row.text), to_raw(row.grade)};
    }
};

template <> struct fuzz_where::Table<FuzzGroupModel> {
    static constexpr std::string_view INSERT =
        R"(INSERT INTO "fuzzgroupmodel" ("id", "number", "text", "real", "rank", "big", "owner_id") )"
        "VALUES (?, ?, ?, ?, ?, ?, ?)";
    static auto values(const FuzzGroupModel &row) -> std::vector<RawValue> {
        return {to_raw(row.id),
                to_raw(row.number),
                to_raw(row.text),
                to_raw(row.real),
                to_raw(row.rank),
                to_raw(row.big),
                row.owner ? to_raw(row.owner->id) : RawValue{}};
    }
};

namespace fuzz_aggregate {

using fuzz_oracle::ByteReader;
using fuzz_oracle::RawValue;
using fuzz_oracle::Returned;
using fuzz_oracle::Rows;
using fuzz_oracle::Where;
using Databases = fuzz_where::Databases<FuzzGroupModel>;

// ---- Operands and rows ---------------------------------------------------------------------------

struct Operands {
    int x;
    int y;
    fuzz_where::TextInput text;
    double real_x;
    double real_y;
    std::array<std::int64_t, fuzz_where::RELATED> bigs; // what the rows hold in "big"
};

// The values of "big": those near the limits of int64_t, whose SUM can overflow, for one input in four; otherwise
// those of int16_t, whose SUM never does.
inline auto read_bigs(ByteReader &in) -> std::array<std::int64_t, fuzz_where::RELATED> {
    if (in.u8() % 4 == 3) {
        const auto x = static_cast<std::int64_t>(in.u64());
        const auto y = static_cast<std::int64_t>(in.u64());
        return fuzz_where::related_numbers(x, y);
    }
    const auto x = static_cast<std::int16_t>(in.u16());
    const auto y = static_cast<std::int16_t>(in.u16());
    std::array<std::int64_t, fuzz_where::RELATED> bigs{};
    std::ranges::copy(fuzz_where::related_numbers(x, y), bigs.begin());
    return bigs;
}

inline auto read_operands(ByteReader &in) -> Operands {
    const auto x = static_cast<int>(in.u32());
    const auto y = static_cast<int>(in.u32());
    const std::uint8_t mode = in.u8();
    auto text = fuzz_where::text_input(mode, in.bytes(24));
    const auto real_x = fuzz_where::read_real<double>(in);
    const auto real_y = fuzz_where::read_real<double>(in);
    return {.x = x, .y = y, .text = std::move(text), .real_x = real_x, .real_y = real_y, .bigs = read_bigs(in)};
}

// Fresh databases with three owners and 1 to 3 rows for each value related to the operands, so groups
// differ in size. The columns step through their values at different rates, so that grouping by two of them
// is not grouping by one; some ranks and owners are NULL.
inline auto open_seeded(const Operands &operands) -> Databases {
    constexpr std::size_t N = fuzz_where::RELATED;
    const auto numbers = fuzz_where::related_numbers(operands.x, operands.y);
    const auto reals = fuzz_where::related_numbers(operands.real_x, operands.real_y);
    const auto named = fuzz_where::related_rows(operands.text);

    auto dbs = fuzz_where::open_seeded<FuzzGroupModel, FuzzGroupOwner>({});
    std::vector<FuzzGroupOwner> owners;
    for (int id = 1; id <= 3; ++id) {
        owners.push_back({.id = id, .number = operands.x, .text = operands.text.text, .grade = id * 10});
        fuzz_where::insert(dbs, owners.back());
    }
    std::size_t n = 0;
    for (std::size_t i = 0; i < N; ++i) {
        for (std::size_t copy = 0; copy <= i % 3; ++copy, ++n) {
            FuzzGroupModel row{.id = static_cast<int>(n) + 1,
                               .number = numbers[i],
                               .text = named[(i + copy) % N].name,
                               .real = fuzz_where::or_zero(reals[(i + 2 * copy) % N]),
                               .big = operands.bigs[n % N]};
            if (n % 4 != 3) {
                row.rank = numbers[(i + 3 * copy) % N];
            }
            if (n % 5 != 4) {
                row.owner = owners[n % owners.size()];
            }
            fuzz_where::insert(dbs, row);
        }
    }
    return dbs;
}

// ---- Terms of a WHERE or HAVING --------------------------------------------------------------------

inline auto number_term(int op, int x, int y) -> Where {
    return fuzz_oracle::comparison(fields::FuzzGroupModel.number, R"(g."number")", op, x, y);
}

inline auto real_term(int op, double x, double y) -> Where {
    return fuzz_oracle::comparison(fields::FuzzGroupModel.real, R"(g."real")", op, x, y);
}

// `op` in [0, NULLABLE_COMPARISONS).
inline auto rank_term(int op, int x, int y) -> Where {
    return fuzz_oracle::nullable_comparison(fields::FuzzGroupModel.rank, R"(g."rank")", op, x, y);
}

// `op` in [0, TEXT_TERMS): the comparisons, then LIKE x.
inline constexpr int TEXT_TERMS = fuzz_oracle::COMPARISONS + 1;
inline auto text_term(int op, const std::string &x, const std::string &y) -> Where {
    if (op == fuzz_oracle::COMPARISONS) {
        return {fields::FuzzGroupModel.text.like(x), R"(g."text" LIKE ?)", {x}};
    }
    return fuzz_oracle::comparison(fields::FuzzGroupModel.text, R"(g."text")", op, x, y);
}

// Three terms over "text", joined by AND / OR and nested either way.
inline auto nested_text(const Operands &operands, ByteReader &in) -> Where {
    return fuzz_where::nested_terms(text_term, TEXT_TERMS, operands.text.text, operands.text.half(), std::string(), in);
}

// Three terms over any of the four columns, joined by AND / OR and nested either way.
inline auto any_expression(const Operands &operands, ByteReader &in) -> Where {
    const auto term = [&] {
        const std::uint8_t column = in.u8() % 4;
        const std::uint8_t op = in.u8();
        switch (column) {
        case 0:
            return number_term(op % fuzz_oracle::COMPARISONS, operands.x, operands.y);
        case 1:
            return text_term(op % TEXT_TERMS, operands.text.text, operands.text.half());
        case 2:
            return real_term(op % fuzz_oracle::COMPARISONS, operands.real_x, operands.real_y);
        default:
            return rank_term(op % fuzz_oracle::NULLABLE_COMPARISONS, operands.x, operands.y);
        }
    };
    Where first = term();
    Where second = term();
    Where third = term();
    return fuzz_oracle::nest(std::move(first), std::move(second), std::move(third), in.u8());
}

// ---- One query ---------------------------------------------------------------------------------------

enum class Join : std::uint8_t { None, Inner, Left };

// ORDER BY the keys. Descending applies to the last key only.
enum class Order : std::uint8_t { None, Ascending, Descending };

struct Clauses {
    Join join = Join::None;
    std::optional<Where> where{};
    // The rest applies to check_grouped() only.
    std::optional<Where> having{};
    bool having_first = false; // group_by().having().count(), else group_by().count().having()
    std::optional<int> limit{};
    std::optional<int> offset{};
    Order order = Order::None; // Ascending if None with a LIMIT or OFFSET, which are not defined without an order
};

// `apply` adds the aggregates to a QuerySet or a GroupByBuilder; `sql` is their SELECT list. Storm returns
// 0 for the SUM of no values, and AVG, MIN and MAX as std::optional<double>.
template <typename Apply> struct Aggregates {
    std::string_view sql;
    Apply apply;
};

template <auto... S> struct GroupKeys {
    std::string_view sql;
};

inline constexpr GroupKeys<fields::FuzzGroupModel.number> BY_NUMBER{R"(g."number")"};
inline constexpr GroupKeys<fields::FuzzGroupModel.text> BY_TEXT{R"(g."text")"};
inline constexpr GroupKeys<fields::FuzzGroupModel.real> BY_REAL{R"(g."real")"};
inline constexpr GroupKeys<fields::FuzzGroupModel.rank> BY_RANK{R"(g."rank")"};
inline constexpr GroupKeys<fields::FuzzGroupModel.number, fields::FuzzGroupModel.text> BY_NUMBER_AND_TEXT{
    R"(g."number", g."text")"};

// The cells of one result row, and which of its columns Storm returns as an integer.
template <typename Row> struct RowCells {
    static auto cells(const Row &value) -> std::vector<fuzz_oracle::Cell> {
        return {fuzz_oracle::to_cell(fuzz_oracle::to_raw(value))};
    }
    static auto integral() -> std::vector<bool> { return {std::integral<Row>}; }
};
template <typename... Columns> struct RowCells<std::tuple<Columns...>> {
    static auto cells(const std::tuple<Columns...> &row) -> std::vector<fuzz_oracle::Cell> {
        return std::apply(
            [](const auto &...values) { return std::vector{fuzz_oracle::to_cell(fuzz_oracle::to_raw(values))...}; },
            row);
    }
    static auto integral() -> std::vector<bool> { return {std::integral<Columns>...}; }
};

struct StormResult {
    Returned rows;
    std::vector<bool> integral;
};

inline constexpr std::string_view SUM_OVERFLOW = "integer overflow";

// What execute() returned: one row of a scalar query, or a container of rows, one per group.
template <typename Result> auto storm_result(const Result &result) -> StormResult {
    using Value = Result::value_type;
    const auto rows_of = [&]<typename Row>(std::type_identity<Row>, const auto &values) -> StormResult {
        if (!result) {
            // An overflow found by Storm (#1011) starts with SQLite's own text and adds to it.
            const std::string error(result.error().message());
            return {std::unexpected(error.starts_with(SUM_OVERFLOW) ? std::string(SUM_OVERFLOW) : error),
                    RowCells<Row>::integral()};
        }
        Rows rows;
        for (const Row &row : values()) {
            rows.push_back(RowCells<Row>::cells(row));
        }
        return {std::move(rows), RowCells<Row>::integral()};
    };
    // std::optional, what a scalar AVG, MIN or MAX returns, is a range too since C++26 (P3168).
    constexpr bool IS_OPTIONAL = requires(const Value &value) { value.has_value(); };
    if constexpr (!IS_OPTIONAL && std::ranges::range<const Value>) {
        return rows_of(std::type_identity<typename Value::value_type>{}, [&]() -> const Value & { return *result; });
    } else {
        return rows_of(std::type_identity<Value>{}, [&] { return std::span(&*result, 1); });
    }
}

// Passes `run` a QuerySet with the join and the WHERE of `clauses`.
template <typename Run> auto with_source(const Clauses &clauses, const Run &run) -> StormResult {
    const auto filtered = [&](auto source) { return run(clauses.where ? source.where(clauses.where->expr) : source); };
    const storm::QuerySet<FuzzGroupModel> all;
    switch (clauses.join) {
    case Join::Inner:
        return filtered(all.template join<fields::FuzzGroupModel.owner>());
    case Join::Left:
        return filtered(all.template left_join<fields::FuzzGroupModel.owner>());
    default:
        return filtered(all);
    }
}

// The hand-written SQL, grown clause by clause together with its binds.
struct Twin {
    std::string sql;
    std::vector<RawValue> binds{};

    auto add(std::initializer_list<std::string_view> parts) -> void {
        for (const std::string_view part : parts) {
            sql += part;
        }
    }
    auto add_expression(std::string_view keyword, const std::optional<Where> &expr) -> void {
        if (expr) {
            add({keyword, expr->sql});
            binds.insert(binds.end(), expr->binds.begin(), expr->binds.end());
        }
    }
};

inline auto select_from(std::string_view columns, const Clauses &clauses) -> Twin {
    Twin twin{.sql = "SELECT "};
    twin.add({columns, R"( FROM "fuzzgroupmodel" AS g)"});
    if (clauses.join != Join::None) {
        twin.add({clauses.join == Join::Inner ? " INNER JOIN " : " LEFT JOIN ",
                  R"("fuzzgroupowner" AS o ON g."owner_id" = o."id")"});
    }
    twin.add_expression(" WHERE ", clauses.where);
    return twin;
}

inline auto check(const Databases &dbs, const Twin &twin, StormResult storm, bool ordered) -> void {
    auto raw = fuzz_oracle::query_rows(dbs.b.get(), twin.sql, twin.binds);
    if (raw) {
        // a + b overflowing within one row makes SQLite continue in REAL instead of failing. The total
        // is then no int64_t, which Storm reports as an error (#1011).
        const auto is_real_sum = [&](const auto &row) {
            return std::ranges::any_of(std::views::zip(storm.integral, row), [](const auto &column) {
                return std::get<0>(column) && std::get<1>(column).type == SQLITE_FLOAT;
            });
        };
        if (std::ranges::any_of(*raw, is_real_sum)) {
            raw = std::unexpected(std::string(SUM_OVERFLOW));
        }
    }
    const std::string op = fuzz_oracle::describe(twin.sql, twin.binds);
    if (!raw && raw.error() != SUM_OVERFLOW) { // Storm failing the same way would hide a broken query
        std::string failure = op;
        failure += '\n';
        failure += raw.error();
        fuzz_oracle::fuzz_fail("the raw SQL failed with an error no input should cause", dbs.a, dbs.b.get(), failure);
    }
    if (!ordered) { // SQL promises no order of the groups
        for (Returned *rows : {&storm.rows, &raw}) {
            if (*rows) {
                std::ranges::sort(**rows);
            }
        }
    }
    std::vector<std::string> columns;
    for (std::size_t i = 1; i <= storm.integral.size(); ++i) {
        columns.emplace_back("column ") += std::to_string(i);
    }
    fuzz_oracle::check_returned(op, std::move(columns), {.storm = std::move(storm.rows), .raw = std::move(raw)}, dbs.a,
                                dbs.b.get());
}

// The aggregates over every row that the join and WHERE of `clauses` leave.
template <typename Apply>
auto check_scalar(const Databases &dbs, const Aggregates<Apply> &aggregates, const Clauses &clauses) -> void {
    auto storm = with_source(clauses, [&](auto source) { return storm_result(aggregates.apply(source).execute()); });
    check(dbs, select_from(aggregates.sql, clauses), std::move(storm), true);
}

// The aggregates per group, with every clause.
template <auto... S, typename Apply>
auto check_grouped(const Databases &dbs, const GroupKeys<S...> &keys, const Aggregates<Apply> &aggregates,
                   const Clauses &clauses) -> void {
    const bool ordered = clauses.order != Order::None || clauses.limit || clauses.offset;

    const auto grouped = [&](auto source) {
        auto groups = source.template group_by<S...>();
        if (clauses.having && clauses.having_first) {
            return storm_result(aggregates.apply(groups.having(clauses.having->expr)).execute());
        }
        auto statement = aggregates.apply(groups);
        return storm_result(clauses.having ? statement.having(clauses.having->expr).execute() : statement.execute());
    };
    const auto sliced = [&](auto sorted) {
        if (clauses.limit && clauses.offset) {
            return grouped(sorted.limit(*clauses.limit).offset(*clauses.offset));
        }
        if (clauses.limit) {
            return grouped(sorted.limit(*clauses.limit));
        }
        return clauses.offset ? grouped(sorted.offset(*clauses.offset)) : grouped(sorted);
    };
    auto storm = with_source(clauses, [&](auto source) {
        if (!ordered) {
            return grouped(source);
        }
        return clauses.order == Order::Descending ? sliced(source.template order_by<S..., false>())
                                                  : sliced(source.template order_by<S...>());
    });

    std::string columns(keys.sql);
    columns += ", ";
    columns += aggregates.sql;
    Twin twin = select_from(columns, clauses);
    twin.add({" GROUP BY ", keys.sql});
    twin.add_expression(" HAVING ", clauses.having);
    if (ordered) {
        twin.add({" ORDER BY ", keys.sql, clauses.order == Order::Descending ? " DESC" : ""});
    }
    if (clauses.limit || clauses.offset) {
        twin.sql += " LIMIT ? OFFSET ?";
        twin.binds.insert(twin.binds.end(), {fuzz_oracle::to_raw(clauses.limit.value_or(-1)),
                                             fuzz_oracle::to_raw(clauses.offset.value_or(0))});
    }
    check(dbs, twin, std::move(storm), ordered);
}

} // namespace fuzz_aggregate

// NOLINTEND(modernize-use-trailing-return-type,cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)
