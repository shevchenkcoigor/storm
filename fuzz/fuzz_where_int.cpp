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

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    fuzz_oracle::ByteReader in(data, size);
    const int               x = static_cast<int>(in.u32());
    const int               y = static_cast<int>(in.u32());

    std::vector<FuzzModel> rows;
    for (const int value : fuzz_where::related_numbers(x, y)) {
        rows.push_back({.id = static_cast<int>(rows.size()) + 1, .name = "row", .value = value});
    }
    const auto dbs = fuzz_where::open_seeded(rows);
    fuzz_where::check_numeric(dbs, fields::FuzzModel.value, R"("value")", x, y, in);
    return 0;
}

// NOLINTEND(modernize-use-trailing-return-type,cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)
