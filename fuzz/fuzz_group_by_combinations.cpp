/**
 * @file fuzz_group_by_combinations.cpp
 * @brief libFuzzer harness — the optional clauses of a GROUP BY query, checked against hand-written SQL (#120).
 *
 * Byte 0 is a bitmask: WHERE, HAVING, LIMIT, OFFSET, ORDER BY, having() before or after the aggregates, and
 * the ORDER BY descending in its last key.
 * The next two choose the join (none, INNER, LEFT) and the keys (an int, a text, a std::optional<int>, or
 * the int and the text). Then come the operands of fuzz_aggregate.h, the terms of the WHERE (any column)
 * and of the HAVING (the keys), and the LIMIT and OFFSET: small, INT_MAX, or any int from 0 up.
 *
 * Each input runs its query twice, the second time with the operands swapped. The SQL is the same, so
 * the second run binds other values to the cached statement. LIMIT and OFFSET order by the keys, and
 * the rows are then compared in the order returned. Only the descending form shows a lost ORDER BY: SQLite
 * returns the groups in ascending order of the keys anyway.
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

    using fuzz_aggregate::Operands;
    using fuzz_oracle::ByteReader;
    using fuzz_oracle::Where;

    constexpr fuzz_aggregate::Aggregates AGGREGATES{
            R"(COUNT(*), COALESCE(SUM(g."number"), 0), MAX(g."real"))", [](auto groups) {
                constexpr auto& f = fields::FuzzGroupModel;
                return groups.count().template sum<f.number>().template max<f.real>();
            }
    };

    // A LIMIT or OFFSET: small enough to cut the groups, INT_MAX, or anything between.
    auto read_count(ByteReader& in) -> int {
        switch (in.u8() % 4) {
        case 0:
            return std::numeric_limits<int>::max();
        case 1:
            return static_cast<int>(in.u32() >> 1U);
        default:
            return in.u8() % 12;
        }
    }

    auto number_having(const Operands& operands, ByteReader& in) -> Where {
        return fuzz_where::nested_terms(
                fuzz_aggregate::number_term, fuzz_oracle::COMPARISONS, operands.x, operands.y, 0, in
        );
    }

    auto rank_having(const Operands& operands, ByteReader& in) -> Where {
        return fuzz_where::nested_terms(
                fuzz_aggregate::rank_term, fuzz_oracle::NULLABLE_COMPARISONS, operands.x, operands.y, 0, in
        );
    }

    auto number_and_text_having(const Operands& operands, ByteReader& in) -> Where {
        auto number = number_having(operands, in);
        auto text   = fuzz_aggregate::nested_text(operands, in);
        return fuzz_oracle::combine(std::move(number), std::move(text), in.boolean());
    }

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    using fuzz_aggregate::Join;

    ByteReader         in(data, size);
    const std::uint8_t mask     = in.u8();
    const Join         join     = std::array{Join::None, Join::Inner, Join::Left}[in.u8() % 3];
    const std::uint8_t keys     = in.u8() % 4;
    const Operands     operands = fuzz_aggregate::read_operands(in);
    const auto         dbs      = fuzz_aggregate::open_seeded(operands);

    // `bytes` is a copy, so both runs read the same terms and counts.
    const auto run = [&](const auto& by, const auto& having, const Operands& values, ByteReader bytes) {
        fuzz_aggregate::Clauses clauses{.join = join};
        if ((mask & 64U) != 0) {
            clauses.order = fuzz_aggregate::Order::Descending;
        } else if ((mask & 16U) != 0) {
            clauses.order = fuzz_aggregate::Order::Ascending;
        }
        clauses.having_first = (mask & 32U) != 0;
        if ((mask & 1U) != 0) {
            clauses.where = fuzz_aggregate::any_expression(values, bytes);
        }
        if ((mask & 2U) != 0) {
            clauses.having = having(values, bytes);
        }
        if ((mask & 4U) != 0) {
            clauses.limit = read_count(bytes);
        }
        if ((mask & 8U) != 0) {
            clauses.offset = read_count(bytes);
        }
        fuzz_aggregate::check_grouped(dbs, by, AGGREGATES, clauses);
    };
    Operands swapped = operands;
    std::swap(swapped.x, swapped.y);
    std::swap(swapped.real_x, swapped.real_y);
    swapped.text.text = operands.text.half();
    const auto twice  = [&](const auto& by, const auto& having) {
        run(by, having, operands, in);
        run(by, having, swapped, in);
    };

    switch (keys) {
    case 0:
        twice(fuzz_aggregate::BY_NUMBER, number_having);
        break;
    case 1:
        twice(fuzz_aggregate::BY_TEXT, fuzz_aggregate::nested_text);
        break;
    case 2:
        twice(fuzz_aggregate::BY_RANK, rank_having);
        break;
    default:
        twice(fuzz_aggregate::BY_NUMBER_AND_TEXT, number_and_text_having);
        break;
    }
    return 0;
}

// NOLINTEND(modernize-use-trailing-return-type,cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)
