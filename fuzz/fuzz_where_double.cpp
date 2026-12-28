/**
 * @file fuzz_where_double.cpp
 * @brief libFuzzer harness — double and float WHERE filters, checked against hand-written SQL (#120).
 *
 * The input is two doubles and two floats (fuzz_where::read_real). Each input seeds rows at, next to and between
 * them into a fresh Storm database and its raw twin, then runs on both the filters of
 * fuzz_where_int against the double column and against the float one.
 *
 * An operand can be NaN, which SQLite binds as NULL: it matches no row, and IN still matches its
 * other value. A stored NaN would be a NULL in a NOT NULL column, so a row gets 0 instead.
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
    const auto              x        = fuzz_where::read_real<double>(in);
    const auto              y        = fuzz_where::read_real<double>(in);
    const auto              single_x = fuzz_where::read_real<float>(in);
    const auto              single_y = fuzz_where::read_real<float>(in);

    std::vector<FuzzScalarModel> rows;
    for (const auto [real, single] :
         std::views::zip(fuzz_where::related_numbers(x, y), fuzz_where::related_numbers(single_x, single_y))) {
        rows.push_back(
                {.id     = static_cast<int>(rows.size()) + 1,
                 .real   = fuzz_where::or_zero(real),
                 .single = fuzz_where::or_zero(single)}
        );
    }
    const auto dbs = fuzz_where::open_seeded(rows);
    fuzz_where::check_numeric(dbs, fields::FuzzScalarModel.real, R"("real")", x, y, in);
    fuzz_where::check_numeric(dbs, fields::FuzzScalarModel.single, R"("single")", single_x, single_y, in);
    return 0;
}

// NOLINTEND(modernize-use-trailing-return-type,cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)
