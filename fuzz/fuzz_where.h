#pragma once

// Shared by the WHERE harnesses on FuzzModel (fuzz_where_int, fuzz_where_string,
// fuzz_like_pattern): the same rows in DB A and its raw twin, one SELECT ... WHERE through Storm on
// A and hand-written on B, and the comparison of the rows they return (fuzz_oracle.h).
//
// Every input seeds rows derived from the values it then queries with. A random int or string
// would match no unrelated row, and a wrong operator or bound value would go unseen.
//
// IMPORTANT: include AFTER `import storm; import std;`, with <meta>, <sqlite3.h>, <cstdio> and
// <cstdlib> already included textually BEFORE the imports (see fuzz_models.h and fuzz_oracle.h).

#include "fuzz_models.h"
#include "fuzz_oracle.h"

// NOLINTBEGIN(modernize-use-trailing-return-type,cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)

namespace fuzz_where {

using fuzz_oracle::RawValue;
using fuzz_oracle::Where;

struct Databases {
    sqlite3 *a; // Storm's; owned by the thread's DefaultConnection
    fuzz_oracle::DbHandle b;
};

// The same row into both databases, by the same raw INSERT.
inline auto insert(const Databases &dbs, const FuzzModel &row) -> void {
    const std::array<RawValue, 3> values{std::int64_t{row.id}, row.name, std::int64_t{row.value}};
    for (sqlite3 *db : {dbs.a, dbs.b.get()}) {
        fuzz_oracle::must_run(db, R"(INSERT INTO "fuzzmodel" ("id", "name", "value") VALUES (?, ?, ?))", values);
    }
}

// Fresh databases for one input, both holding `rows`.
inline auto open_seeded(std::span<const FuzzModel> rows) -> Databases {
    sqlite3 *const a = fuzz_oracle::open_storm_db<FuzzModel>();
    Databases dbs{.a = a, .b = fuzz_oracle::open_twin(a)};
    for (const auto &row : rows) {
        insert(dbs, row);
    }
    return dbs;
}

// Run `where` through Storm on A and as hand-written SQL on B: both must return the
// same rows, cell for cell, or both fail with the same SQLite message.
inline auto check_select(const Databases &dbs, const Where &where) -> void {
    std::string sql = R"(SELECT "id", "name", "value" FROM "fuzzmodel" WHERE )";
    sql += where.sql;
    sql += R"( ORDER BY "id")";

    std::string op = sql;
    op += " -- binds:";
    for (const auto &value : where.binds) {
        op += ' ';
        op += fuzz_oracle::render_value(value);
    }

    auto storm = storm::QuerySet<FuzzModel>().where(where.expr).select().execute();
    auto raw = fuzz_oracle::query_rows(dbs.b.get(), sql, where.binds);
    fuzz_oracle::check_agreement(op, storm.has_value(), storm ? std::string() : std::string(storm.error().message()),
                                 raw ? std::expected<void, std::string>{} : std::unexpected(raw.error()), dbs.a,
                                 dbs.b.get());
    if (!storm) {
        if (storm.error().message() != raw.error()) {
            std::string detail = "Storm: ";
            detail += storm.error().message();
            detail += "\nraw SQL: ";
            detail += raw.error();
            op += ": Storm and the raw SQL failed with different errors";
            fuzz_oracle::fuzz_fail(op, dbs.a, dbs.b.get(), detail);
        }
        return;
    }

    std::vector<FuzzModel> found(storm->begin(), storm->end());
    std::ranges::sort(found, {}, &FuzzModel::id);
    fuzz_oracle::Rows rows;
    for (auto &row : found) {
        rows.push_back({fuzz_oracle::integer_cell(row.id),
                        {.type = SQLITE_TEXT, .bytes = std::move(row.name)},
                        fuzz_oracle::integer_cell(row.value)});
    }
    fuzz_oracle::check_rows(op, {"id", "name", "value"}, {.storm = std::move(rows), .raw = std::move(*raw)}, dbs.a,
                            dbs.b.get());
}

// ---- Text operands and the names they can match -------------------------------------------------

struct TextInput {
    std::uint8_t mode;
    std::string text;
};

// Byte 0 is the mode, the rest of the input is the text. With an even mode the bytes are taken as
// they are (embedded NULs and invalid UTF-8 included); with an odd one each byte picks from an
// alphabet of what LIKE and text comparison treat specially, which random bytes rarely hit.
inline auto read_text(fuzz_oracle::ByteReader &in) -> TextInput {
    // The literal's terminating NUL is a member too.
    static constexpr auto ALPHABET = std::to_array("%_%_aAbBzZ09\\'\"[]*? \xC3\xA9\xC3\x89\xFF");
    TextInput input{.mode = in.u8(), .text = in.rest()};
    if (input.mode % 2 != 0) {
        for (char &c : input.text) {
            c = ALPHABET[static_cast<unsigned char>(c) % ALPHABET.size()];
        }
    }
    return input;
}

// `pattern` with each LIKE wildcard replaced by a text: a name the pattern can match.
inline auto expand(std::string_view pattern, std::string_view percent, std::string_view underscore) -> std::string {
    std::string out;
    for (const char c : pattern) {
        if (c == '%') {
            out += percent;
        } else if (c == '_') {
            out += underscore;
        } else {
            out += c;
        }
    }
    return out;
}

inline auto swap_ascii_case(std::string text) -> std::string {
    for (char &c : text) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) {
            c = static_cast<char>(c ^ 0x20);
        }
    }
    return text;
}

// One row per way a name can equal, nearly equal, or match `input.text` as a pattern.
inline auto related_rows(const TextInput &input) -> std::vector<FuzzModel> {
    const std::string &text = input.text;
    std::string longer = text;
    longer += static_cast<char>(input.mode / 2); // NUL for modes 0 and 1
    std::string altered = text;
    if (!altered.empty()) {
        char &c = altered[input.mode % altered.size()];
        c = static_cast<char>(c ^ 1);
    }
    std::vector<std::string> names{
        text,
        text.substr(0, text.size() / 2),
        std::move(longer),
        std::move(altered),
        swap_ascii_case(text),
        text.substr(0, text.find('\0')), // what a C-string bind or read would leave
        expand(text, "", "x"),
        expand(text, "a%b", "\xC3\xA9"), // '_' matches one character, here two bytes
        "",
        "seed",
    };
    std::vector<FuzzModel> rows;
    for (auto &name : names) {
        const int id = static_cast<int>(rows.size()) + 1;
        rows.push_back({.id = id, .name = std::move(name), .value = id * 10});
    }
    return rows;
}

// fields::FuzzModel.name.like(pattern) and its SQL.
inline auto name_like(const std::string &pattern) -> Where {
    return {fields::FuzzModel.name.like(pattern), R"("name" LIKE ?)", {pattern}};
}

} // namespace fuzz_where

// NOLINTEND(modernize-use-trailing-return-type,cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)
