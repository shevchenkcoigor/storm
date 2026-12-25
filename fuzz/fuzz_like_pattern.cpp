/**
 * @file fuzz_like_pattern.cpp
 * @brief libFuzzer harness — LIKE patterns, checked against hand-written SQL (#120).
 *
 * The input is one pattern (fuzz_where::read_text): raw bytes, or bytes mapped to an alphabet of
 * wildcards, quotes, backslashes, both cases, NUL and pieces of UTF-8. Each input seeds names the
 * pattern can match or just miss (fuzz_where::related_rows) into a fresh Storm database and its raw
 * twin, then runs LIKE with the pattern on both and compares the returned rows. SQLite decides what
 * matches: its case folding, its reading of invalid UTF-8 and its stop at an embedded NUL.
 *
 * SQLite refuses a pattern over SQLITE_LIMIT_LIKE_PATTERN_LENGTH bytes while it steps the query. A
 * few inputs repeat their pattern up to that limit or one byte past it: both sides must accept the
 * first and fail alike on the second. Those inputs also seed a name the whole long pattern matches,
 * so a pattern cut short on its way to SQLite loses that row.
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
    fuzz_oracle::ByteReader     in(data, size);
    const fuzz_where::TextInput input = fuzz_where::read_text(in);
    const auto                  rows  = fuzz_where::related_rows(input);
    const auto                  dbs   = fuzz_where::open_seeded(rows);

    std::string pattern = input.text;
    if (input.mode >= 248 && !pattern.empty()) {
        const int         limit       = sqlite3_limit(dbs.b.get(), SQLITE_LIMIT_LIKE_PATTERN_LENGTH, -1);
        const std::size_t size_wanted = static_cast<std::size_t>(limit) + ((input.mode / 2) % 2);
        while (pattern.size() < size_wanted) {
            pattern += input.text;
        }
        pattern.resize(size_wanted);
        fuzz_where::insert(
                dbs,
                {.id = static_cast<int>(rows.size()) + 1, .name = fuzz_where::expand(pattern, "a", "x"), .value = 0}
        );
    }
    fuzz_where::check_select(dbs, fuzz_where::name_like(pattern));
    return 0;
}

// NOLINTEND(modernize-use-trailing-return-type,cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)
