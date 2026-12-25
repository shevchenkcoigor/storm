/**
 * @file fuzz_where_int.cpp
 * @brief libFuzzer harness — int WHERE filters, checked against hand-written SQL (#120).
 *
 * The input is two ints, x and y, then four bytes choosing a nested expression. Each input seeds
 * rows at, next to and between x and y (and at 0 and the limits of int) into a fresh Storm
 * database and its raw twin, then runs on both and compares the returned rows of:
 *
 *   - ==, !=, <, <=, >, >= against x; IN (x, y); BETWEEN x AND y; BETWEEN y AND x — one of the two
 *     ranges is valid, the other empty unless x == y;
 *   - one expression of three such terms, joined by AND / OR and nested either way.
 *
 * There is no catch(...): an exception escaping Storm is itself a finding.
 */

// NOLINTBEGIN(modernize-use-trailing-return-type,cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <meta> // BEFORE import std; — import std; does not export std::meta::
#include <sqlite3.h>

import storm;
import std;

#include "fuzz_where.h" // AFTER import storm;

namespace {

    using fuzz_oracle::Where;

    auto value_term(int op, int x, int y) -> Where {
        return fuzz_oracle::comparison(fields::FuzzModel.value, R"("value")", op, x, y);
    }

    // v + delta, wrapping at the limits of int.
    auto offset(int v, std::int64_t delta) -> int {
        return static_cast<int>(v + delta);
    }

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    fuzz_oracle::ByteReader in(data, size);
    const int               x = static_cast<int>(in.u32());
    const int               y = static_cast<int>(in.u32());

    std::vector<FuzzModel> rows;
    for (const int value :
         {x,
          y,
          offset(x, 1),
          offset(x, -1),
          offset(y, 1),
          offset(y, -1),
          std::midpoint(x, y),
          0,
          std::numeric_limits<int>::min(),
          std::numeric_limits<int>::max()}) {
        rows.push_back({.id = static_cast<int>(rows.size()) + 1, .name = "row", .value = value});
    }
    const auto dbs = fuzz_where::open_seeded(rows);

    for (int op = 0; op < fuzz_oracle::COMPARISONS; ++op) {
        fuzz_where::check_select(dbs, value_term(op, x, y));
    }
    fuzz_where::check_select(dbs, value_term(fuzz_oracle::BETWEEN, y, x));

    const std::uint8_t shape  = in.u8();
    Where              first  = value_term(in.u8() % fuzz_oracle::COMPARISONS, x, y);
    Where              second = value_term(in.u8() % fuzz_oracle::COMPARISONS, y, x);
    Where              third  = value_term(in.u8() % fuzz_oracle::COMPARISONS, offset(x, 1), y);
    fuzz_where::check_select(dbs, fuzz_oracle::nest(std::move(first), std::move(second), std::move(third), shape));
    return 0;
}

// NOLINTEND(modernize-use-trailing-return-type,cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)
