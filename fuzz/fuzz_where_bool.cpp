/**
 * @file fuzz_where_bool.cpp
 * @brief libFuzzer harness — bool WHERE filters, checked against hand-written SQL (#120).
 *
 * The input is two bools, x and y, then four bytes choosing a nested expression. Each input seeds a
 * true and a false row into a fresh Storm database and its raw twin, then runs on both and compares
 * the returned rows of ==, != and IN (x, y), and of three such terms joined by AND / OR and nested
 * either way. Those three are all the comparisons a bool column has: <, <=, >, >= and BETWEEN on one
 * are compile errors (#997).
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
    const bool              x = in.boolean();
    const bool              y = in.boolean();

    const auto dbs = fuzz_where::open_seeded<FuzzScalarModel>({{.id = 1, .flag = true}, {.id = 2, .flag = false}});
    const auto flag_term = [](int op, bool a, bool b) {
        return fuzz_oracle::equality(fields::FuzzScalarModel.flag, R"("flag")", op, a, b);
    };
    fuzz_where::check_terms(dbs, flag_term, fuzz_oracle::EQUALITIES, x, y, !x, in);
    return 0;
}

// NOLINTEND(modernize-use-trailing-return-type,cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)
