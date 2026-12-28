/**
 * @file fuzz_having.cpp
 * @brief libFuzzer harness — HAVING filters on GROUP BY queries, checked against hand-written SQL (#120).
 *
 * The input is the operands of fuzz_aggregate.h (two ints, a text, two doubles, the values to sum) and the
 * bytes choosing the nested expressions. Each input seeds groups of rows whose keys are related to the
 * operands, then compares group_by<key>().count() under each of these HAVINGs, on an int, a std::string,
 * a double and a std::optional<int> key:
 *
 *   - ==, !=, <, <=, >, >=, IN, BETWEEN both ways round; LIKE on the text key; is_null(), is_not_null()
 *     and == / != std::nullopt on the optional one;
 *   - one expression of three such terms, joined by AND / OR and nested either way;
 *   - with two keys, a term of each joined by AND / OR.
 *
 * having() alternates between its two places, before and after count(). Its operand is always a grouped
 * column: Storm has no expression for an aggregate, so HAVING COUNT(*) > n cannot be written.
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

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    using fuzz_oracle::BETWEEN;
    using fuzz_oracle::COMPARISONS;
    using fuzz_where::check_terms;

    fuzz_oracle::ByteReader in(data, size);
    const auto              operands = fuzz_aggregate::read_operands(in);
    const auto              dbs      = fuzz_aggregate::open_seeded(operands);
    const auto              x        = operands.x;
    const auto              y        = operands.y;
    const auto              real_x   = operands.real_x;
    const auto              real_y   = operands.real_y;
    const std::string&      text     = operands.text.text;
    const std::string       half     = operands.text.half();

    // having(keys)(expr) checks the groups by `keys` that `expr` keeps.
    bool       first  = in.boolean();
    const auto having = [&](auto keys) {
        return [&, keys](const fuzz_oracle::Where& expr) {
            const fuzz_aggregate::Aggregates count{"COUNT(*)", [](auto groups) { return groups.count(); }};
            fuzz_aggregate::check_grouped(dbs, keys, count, {.having = expr, .having_first = first});
            first = !first;
        };
    };

    const auto by_number = having(fuzz_aggregate::BY_NUMBER);
    check_terms(by_number, fuzz_aggregate::number_term, COMPARISONS, x, y, fuzz_where::next_to(x, true), in);
    by_number(fuzz_aggregate::number_term(BETWEEN, y, x));

    const auto by_text = having(fuzz_aggregate::BY_TEXT);
    check_terms(by_text, fuzz_aggregate::text_term, fuzz_aggregate::TEXT_TERMS, text, half, std::string(), in);
    by_text(fuzz_aggregate::text_term(BETWEEN, half, text));

    const auto by_real = having(fuzz_aggregate::BY_REAL);
    check_terms(by_real, fuzz_aggregate::real_term, COMPARISONS, real_x, real_y, 0.0, in);
    by_real(fuzz_aggregate::real_term(BETWEEN, real_y, real_x));

    const auto by_rank = having(fuzz_aggregate::BY_RANK);
    check_terms(by_rank, fuzz_aggregate::rank_term, fuzz_oracle::NULLABLE_COMPARISONS, x, y, 0, in);
    by_rank(fuzz_aggregate::rank_term(BETWEEN, y, x));

    auto       number = fuzz_aggregate::number_term(in.u8() % COMPARISONS, x, y);
    auto       words  = fuzz_aggregate::text_term(in.u8() % fuzz_aggregate::TEXT_TERMS, text, half);
    const bool is_and = in.boolean();
    having(fuzz_aggregate::BY_NUMBER_AND_TEXT)(fuzz_oracle::combine(std::move(number), std::move(words), is_and));
    return 0;
}

// NOLINTEND(modernize-use-trailing-return-type,cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)
