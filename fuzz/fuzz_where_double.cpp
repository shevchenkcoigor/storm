/**
 * @file fuzz_where_double.cpp
 * @brief libFuzzer harness — double and float WHERE filters, checked against hand-written SQL (#120).
 *
 * The input is two doubles and two floats (read_real). Each input seeds rows at, next to and between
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

namespace {

    // Any bit pattern (one in four), a special value random bits rarely hit (one in four), or a small
    // number with a fraction.
    template <typename T> auto read_real(fuzz_oracle::ByteReader& in) -> T {
        using Limits                  = std::numeric_limits<T>;
        static constexpr auto SPECIAL = std::to_array<T>(
                {Limits::quiet_NaN(),
                 Limits::infinity(),
                 -Limits::infinity(),
                 T{-0.0},
                 T{0},
                 Limits::denorm_min(),
                 Limits::min(),
                 Limits::max()}
        );
        switch (in.u8() % 4) {
        case 0:
            if constexpr (std::same_as<T, float>) {
                return std::bit_cast<float>(in.u32());
            } else {
                return std::bit_cast<double>(in.u64());
            }
        case 1:
            return SPECIAL[in.u8() % SPECIAL.size()];
        default:
            return static_cast<T>(static_cast<std::int16_t>(in.u16())) / T{10};
        }
    }

    template <typename T> auto or_zero(T v) -> T {
        return std::isnan(v) ? T{} : v;
    }

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    fuzz_oracle::ByteReader in(data, size);
    const auto              x        = read_real<double>(in);
    const auto              y        = read_real<double>(in);
    const auto              single_x = read_real<float>(in);
    const auto              single_y = read_real<float>(in);

    std::vector<FuzzScalarModel> rows;
    for (const auto [real, single] :
         std::views::zip(fuzz_where::related_numbers(x, y), fuzz_where::related_numbers(single_x, single_y))) {
        rows.push_back({.id = static_cast<int>(rows.size()) + 1, .real = or_zero(real), .single = or_zero(single)});
    }
    const auto dbs = fuzz_where::open_seeded(rows);
    fuzz_where::check_numeric(dbs, fields::FuzzScalarModel.real, R"("real")", x, y, in);
    fuzz_where::check_numeric(dbs, fields::FuzzScalarModel.single, R"("single")", single_x, single_y, in);
    return 0;
}

// NOLINTEND(modernize-use-trailing-return-type,cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)
