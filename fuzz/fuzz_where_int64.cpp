/**
 * @file fuzz_where_int64.cpp
 * @brief libFuzzer harness — std::int64_t WHERE filters, checked against hand-written SQL (#120).
 *
 * As fuzz_where_int, over the whole range of int64_t: the operands and the rows are bound and read
 * as 64-bit values, so one cut to 32 bits on the way matches other rows.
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
    const auto              x = static_cast<std::int64_t>(in.u64());
    const auto              y = static_cast<std::int64_t>(in.u64());

    std::vector<FuzzScalarModel> rows;
    for (const std::int64_t value : fuzz_where::related_numbers(x, y)) {
        rows.push_back({.id = static_cast<int>(rows.size()) + 1, .big = value});
    }
    const auto dbs = fuzz_where::open_seeded(rows);
    fuzz_where::check_numeric(dbs, fields::FuzzScalarModel.big, R"("big")", x, y, in);
    return 0;
}

// NOLINTEND(modernize-use-trailing-return-type,cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)
