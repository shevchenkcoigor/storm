module;

// The one textual include of zmij.h (#1094). Only constant evaluation is used here: the run-time
// write() of zmij lives in zmij.cc, which is not built.
#include <zmij.h>

export module storm_zmij;

import std;

export namespace storm::orm::utilities {

    // Appends the shortest decimal number that reads back as the finite `value` ("0.3333333333333333",
    // "2.5e-07"). std::to_chars is not constexpr for double in this toolchain.
    template <typename SqlT> consteval void append_shortest(SqlT& col, double value) {
        std::array<char, 32> text{}; // the longest, "-2.2250738585072014e-308", has 24 characters
        const char* const    end = zmij::write(text.data(), text.size(), value);
        col.append(std::string_view{text.data(), end});
    }

} // namespace storm::orm::utilities
