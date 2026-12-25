/**
 * @file fuzz_where_string.cpp
 * @brief libFuzzer harness — string WHERE filters, checked against hand-written SQL (#120).
 *
 * The input is one text (fuzz_where::read_text). Each input seeds names related to it — equal, cut,
 * longer by one byte, one bit apart, in the other case, ... (fuzz_where::related_rows) — into a
 * fresh Storm database and its raw twin, then runs on both and compares the returned rows of:
 *
 *   - ==, !=, <, <=, >, >= against the text; IN and BETWEEN with the text and its first half, the
 *     range both ways round;
 *   - LIKE with the text as the pattern (fuzz_like_pattern goes deeper).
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
    const auto                  dbs   = fuzz_where::open_seeded(fuzz_where::related_rows(input));

    const auto name_term = [](int op, const std::string& x, const std::string& y) {
        return fuzz_oracle::comparison(fields::FuzzModel.name, R"("name")", op, x, y);
    };
    const std::string& text = input.text;
    const std::string  half = text.substr(0, text.size() / 2);
    for (int op = 0; op < fuzz_oracle::COMPARISONS; ++op) {
        fuzz_where::check_select(dbs, name_term(op, text, half));
    }
    fuzz_where::check_select(dbs, name_term(fuzz_oracle::BETWEEN, half, text)); // the non-empty range
    fuzz_where::check_select(dbs, fuzz_where::name_like(text));
    return 0;
}

// NOLINTEND(modernize-use-trailing-return-type,cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)
