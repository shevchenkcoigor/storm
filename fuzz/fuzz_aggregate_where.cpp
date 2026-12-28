/**
 * @file fuzz_aggregate_where.cpp
 * @brief libFuzzer harness — aggregates with WHERE, JOIN and HAVING, checked against hand-written SQL (#120).
 *
 * The input is the operands of fuzz_aggregate.h, then the bytes choosing the join (INNER or LEFT) and the
 * expressions. Each input runs every aggregate below four times, once per execution path of
 * AggregateStatement — plain, where(), join and both — and compares the results:
 *
 *   - count(), count<field>(), count_distinct(), sum(), avg(), min() and max() over int, int64_t, double
 *     and std::optional<int> columns, the SUM of two columns, and a chain of five aggregates;
 *   - the chain, an int64_t SUM and a count_distinct() per group, under a HAVING in either of its places.
 *
 * The WHERE is three nested terms over four columns; with a join, also a term on the joined table. One
 * input in four sums values near the limits of int64_t: both sides must then report the overflow, also
 * the one within a single row's a + b, which SQLite itself turns into a REAL (#1011).
 *
 * There is no catch(...): an exception escaping Storm is itself a finding.
 */

// NOLINTBEGIN(modernize-use-trailing-return-type,cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <meta> // BEFORE import std; — the fields:: block of the model uses std::meta::
#include <sqlite3.h>

import storm;
import std;

#include "fuzz_aggregate.h" // AFTER import storm;

namespace {

    using fuzz_aggregate::Aggregates;
    using fuzz_aggregate::Clauses;
    using fuzz_aggregate::Join;

    constexpr auto& F = fields::FuzzGroupModel;

    // Passes `check` the aggregates that a query may have without a GROUP BY.
    template <typename Check> auto each_aggregate(const Check& check) -> void {
        check(Aggregates{"COUNT(*)", [](auto q) { return q.count(); }});
        check(Aggregates{R"(COUNT(g."rank"))", [](auto q) { return q.template count<F.rank>(); }});
        check(Aggregates{R"(COUNT(DISTINCT g."number"))", [](auto q) {
                             return q.template count_distinct<F.number>();
                         }});
        check(Aggregates{R"(COALESCE(SUM(g."number"), 0))", [](auto q) { return q.template sum<F.number>(); }});
        check(Aggregates{R"(COALESCE(SUM(g."big"), 0))", [](auto q) { return q.template sum<F.big>(); }});
        check(Aggregates{R"(COALESCE(SUM(g."real"), 0.0))", [](auto q) { return q.template sum<F.real>(); }});
        check(Aggregates{R"(COALESCE(SUM(g."big" + g."rank"), 0))", [](auto q) {
                             return q.template sum<F.big, F.rank>();
                         }});
        check(Aggregates{R"(AVG(g."number"))", [](auto q) { return q.template avg<F.number>(); }});
        check(Aggregates{R"(CAST(MIN(g."big") AS REAL))", [](auto q) { return q.template min<F.big>(); }});
        check(Aggregates{R"(MAX(g."real"))", [](auto q) { return q.template max<F.real>(); }});
    }

    constexpr Aggregates CHAIN{
            R"(COUNT(*), COALESCE(SUM(g."number"), 0), AVG(g."real"), CAST(MIN(g."rank") AS REAL), CAST(MAX(g."big") AS REAL))",
            [](auto q) {
                return q.count()
                        .template sum<F.number>()
                        .template avg<F.real>()
                        .template min<F.rank>()
                        .template max<F.big>();
            }
    };

    constexpr Aggregates GROUP_SUM{R"(COALESCE(SUM(g."big"), 0))", [](auto groups) {
                                       return groups.template sum<F.big>();
                                   }};

    constexpr Aggregates GROUP_DISTINCT{R"(COUNT(DISTINCT g."number"))", [](auto groups) {
                                            return groups.template count_distinct<F.number>();
                                        }};

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    fuzz_oracle::ByteReader in(data, size);
    const auto              operands = fuzz_aggregate::read_operands(in);
    const auto              dbs      = fuzz_aggregate::open_seeded(operands);

    const Join join  = in.boolean() ? Join::Left : Join::Inner;
    const auto where = fuzz_aggregate::any_expression(operands, in);
    const int  grade = in.u8() % 4 * 10; // the owners' grades are 10, 20 and 30
    auto       owned = fuzz_oracle::comparison(
            fields::FuzzGroupOwner.grade, R"(o."grade")", in.u8() % fuzz_oracle::COMPARISONS, grade, 20
    );
    const auto joined_where = fuzz_oracle::combine(where, std::move(owned), in.boolean());

    const auto having = fuzz_aggregate::nested_text(operands, in);
    for (const Clauses& path :
         {Clauses{}, Clauses{.where = where}, Clauses{.join = join}, Clauses{.join = join, .where = joined_where}}) {
        const auto scalar = [&](const auto& aggregates) { fuzz_aggregate::check_scalar(dbs, aggregates, path); };
        each_aggregate(scalar);
        scalar(CHAIN);

        for (const bool first : {false, true}) {
            Clauses grouped      = path;
            grouped.having       = having;
            grouped.having_first = first;
            fuzz_aggregate::check_grouped(dbs, fuzz_aggregate::BY_TEXT, CHAIN, grouped);
            fuzz_aggregate::check_grouped(dbs, fuzz_aggregate::BY_TEXT, GROUP_SUM, grouped);
            fuzz_aggregate::check_grouped(dbs, fuzz_aggregate::BY_TEXT, GROUP_DISTINCT, grouped);
        }
    }
    return 0;
}

// NOLINTEND(modernize-use-trailing-return-type,cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)
