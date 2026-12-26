#pragma once

// Shared by the WHERE harnesses (fuzz_where_*, fuzz_like_pattern) and fuzz_blob: the same rows in DB A
// and its raw twin, one SELECT ... WHERE through Storm on A and hand-written on B, and the comparison of the
// rows they return (fuzz_oracle.h).
//
// Every input seeds rows derived from the values it then queries with. A random number or string
// would match no unrelated row, and a wrong operator or bound value would go unseen.
//
// IMPORTANT: include AFTER `import storm; import std;`, with <meta>, <sqlite3.h>, <cstdio> and
// <cstdlib> already included textually BEFORE the imports (see fuzz_models.h and fuzz_oracle.h).

#include "fuzz_models.h"
#include "fuzz_oracle.h"

// NOLINTBEGIN(modernize-use-trailing-return-type,cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)

namespace fuzz_where {

using fuzz_oracle::RawValue;
using fuzz_oracle::to_raw;
using fuzz_oracle::Where;

// The raw SQL of a model's table, and the column values of one of its rows. A harness that writes
// through Storm (open_inserted, check_updates) also needs UPDATE, which sets every column but the key
// and numbers its parameters in the order of values().
template <typename Model> struct Table;

template <> struct Table<FuzzModel> {
    static constexpr std::string_view INSERT = R"(INSERT INTO "fuzzmodel" ("id", "name", "value") VALUES (?, ?, ?))";
    static constexpr std::string_view SELECT = R"(SELECT "id", "name", "value" FROM "fuzzmodel" WHERE )";
    static auto columns() -> std::vector<std::string> { return {"id", "name", "value"}; }
    static auto values(const FuzzModel &row) -> std::vector<RawValue> {
        return {to_raw(row.id), to_raw(row.name), to_raw(row.value)};
    }
};

template <> struct Table<FuzzScalarModel> {
    static constexpr std::string_view INSERT =
        R"(INSERT INTO "fuzzscalarmodel" ("id", "real", "single", "flag", "big") VALUES (?, ?, ?, ?, ?))";
    static constexpr std::string_view SELECT =
        R"(SELECT "id", "real", "single", "flag", "big" FROM "fuzzscalarmodel" WHERE )";
    static auto columns() -> std::vector<std::string> { return {"id", "real", "single", "flag", "big"}; }
    static auto values(const FuzzScalarModel &row) -> std::vector<RawValue> {
        return {to_raw(row.id), to_raw(row.real), to_raw(row.single), to_raw(row.flag), to_raw(row.big)};
    }
};

template <typename Model> struct Databases {
    sqlite3 *a; // Storm's; owned by the thread's DefaultConnection
    fuzz_oracle::DbHandle b;
};

// The same row into both databases, by the same raw INSERT.
template <typename Model> auto insert(const Databases<Model> &dbs, const Model &row) -> void {
    const auto values = Table<Model>::values(row);
    for (sqlite3 *db : {dbs.a, dbs.b.get()}) {
        fuzz_oracle::must_run(db, Table<Model>::INSERT, values);
    }
}

// Fresh databases for one input, both holding `rows`.
template <typename Model> auto open_seeded(const std::vector<Model> &rows) -> Databases<Model> {
    sqlite3 *const a = fuzz_oracle::open_storm_db<Model>();
    Databases<Model> dbs{.a = a, .b = fuzz_oracle::open_twin(a)};
    for (const auto &row : rows) {
        insert(dbs, row);
    }
    return dbs;
}

// `storm` is what Storm returned for writing `rows` on A. Writes them on B, one `twin_sql` per row, and
// checks that both databases hold the same rows.
template <typename Model, typename Result>
auto check_rows_written(const Databases<Model> &dbs, std::string_view op, const Result &storm,
                        std::string_view twin_sql, std::span<const Model> rows) -> void {
    for (const auto &row : rows) {
        fuzz_oracle::must_run(dbs.b.get(), twin_sql, Table<Model>::values(row));
    }
    fuzz_oracle::check_write(op, storm, {}, dbs.a, dbs.b.get());
}

// open_seeded, with Storm writing the rows of DB A: the first `singles` one by one, the rest in bulk.
template <typename Model> auto open_inserted(const std::vector<Model> &rows, std::size_t singles) -> Databases<Model> {
    auto dbs = open_seeded<Model>({});
    const std::span<const Model> all(rows);
    for (const auto &row : all.first(singles)) {
        check_rows_written(dbs, "insert(obj)", storm::QuerySet<Model>().insert(row).execute(), Table<Model>::INSERT,
                           std::span(&row, 1));
    }
    const auto bulk = all.subspan(singles);
    check_rows_written(dbs, "insert(span)", storm::QuerySet<Model>().insert(bulk).execute(), Table<Model>::INSERT,
                       bulk);
    return dbs;
}

// The three ways to update rows, each checked: `changed()` returns the next new state of a row, and
// `update_columns(obj)` runs where(id == obj.id).update<every column but the key>(obj).
template <typename Model, typename Changed, typename UpdateColumns>
auto check_updates(const Databases<Model> &dbs, const Changed &changed, const UpdateColumns &update_columns) -> void {
    const auto check = [&](std::string_view op, const auto &storm, std::span<const Model> objs) {
        check_rows_written(dbs, op, storm, Table<Model>::UPDATE, objs);
    };
    const std::array<Model, 5> objs{changed(), changed(), changed(), changed(), changed()};
    const std::span<const Model> all(objs);
    check("update(obj)", storm::QuerySet<Model>().update(objs[0]).execute(), all.first(1));
    check("update(span)", storm::QuerySet<Model>().update(all.subspan(1, 3)).execute(), all.subspan(1, 3));
    check("where().update<>()", update_columns(objs[4]), all.last(1));
}

// Run `where` through Storm on A and as hand-written SQL on B: both must return the
// same rows, cell for cell, or both fail with the same SQLite message.
template <typename Model> auto check_select(const Databases<Model> &dbs, const Where &where) -> void {
    std::string sql(Table<Model>::SELECT);
    sql += where.sql;
    sql += R"( ORDER BY "id")";

    std::string op = sql;
    op += " -- binds:";
    for (const auto &value : where.binds) {
        op += ' ';
        op += fuzz_oracle::render_value(value);
    }

    auto storm = storm::QuerySet<Model>().where(where.expr).select().execute();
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

    std::vector<Model> found(storm->begin(), storm->end());
    std::ranges::sort(found, {}, &Model::id);
    fuzz_oracle::Rows rows;
    for (const auto &row : found) {
        rows.push_back(Table<Model>::values(row) | std::views::transform(fuzz_oracle::to_cell) |
                       std::ranges::to<std::vector>());
    }
    fuzz_oracle::check_rows(op, Table<Model>::columns(), {.storm = std::move(rows), .raw = std::move(*raw)}, dbs.a,
                            dbs.b.get());
}

// `term(op, x, y)` builds one comparison, for `op` in [0, ops). Checks each of them, then one
// expression of three such terms, joined by AND / OR and nested either way, as the input chooses.
template <typename Model, typename Term, typename V>
auto check_terms(const Databases<Model> &dbs, const Term &term, int ops, V x, V y, V z, fuzz_oracle::ByteReader &in)
    -> void {
    for (int op = 0; op < ops; ++op) {
        check_select(dbs, term(op, x, y));
    }
    const std::uint8_t shape = in.u8();
    Where first = term(in.u8() % ops, x, y);
    Where second = term(in.u8() % ops, y, x);
    Where third = term(in.u8() % ops, z, y);
    check_select(dbs, fuzz_oracle::nest(std::move(first), std::move(second), std::move(third), shape));
}

// ---- Numeric operands and the values they can match ---------------------------------------------

// The value next to v: an integer wraps at its limits, a floating value stops at infinity.
template <typename T> auto next_to(T v, bool above) -> T {
    if constexpr (std::floating_point<T>) {
        constexpr T INF = std::numeric_limits<T>::infinity();
        return std::nextafter(v, above ? INF : -INF);
    } else {
        const auto bits = static_cast<std::make_unsigned_t<T>>(v);
        return static_cast<T>(above ? bits + 1U : bits - 1U);
    }
}

// How many values related_numbers() and related_rows() return, so that a harness can pair them.
inline constexpr std::size_t RELATED = 10;

// Values at, next to and between x and y, zero and the limits of T.
template <typename T> auto related_numbers(T x, T y) -> std::array<T, RELATED> {
    return {x,
            y,
            next_to(x, true),
            next_to(x, false),
            next_to(y, true),
            next_to(y, false),
            std::midpoint(x, y),
            T{},
            std::numeric_limits<T>::lowest(),
            std::numeric_limits<T>::max()};
}

// Every comparison of a numeric column with x and y, and BETWEEN both ways round: one of the two
// ranges is valid, the other empty unless x == y.
template <typename Model, typename F, typename T>
auto check_numeric(const Databases<Model> &dbs, const F &field, std::string_view col, T x, T y,
                   fuzz_oracle::ByteReader &in) -> void {
    const auto term = [&](int op, T a, T b) { return fuzz_oracle::comparison(field, col, op, a, b); };
    check_terms(dbs, term, fuzz_oracle::COMPARISONS, x, y, next_to(x, true), in);
    check_select(dbs, term(fuzz_oracle::BETWEEN, y, x));
}

// ---- Text operands and the names they can match -------------------------------------------------

struct TextInput {
    std::uint8_t mode;
    std::string text;
};

// With an even mode the bytes are the text as they are (embedded NULs and invalid UTF-8 included);
// with an odd one each byte picks from an alphabet of what LIKE and text comparison treat specially,
// which random bytes rarely hit.
inline auto text_input(std::uint8_t mode, std::string bytes) -> TextInput {
    // The literal's terminating NUL is a member too.
    static constexpr auto ALPHABET = std::to_array("%_%_aAbBzZ09\\'\"[]*? \xC3\xA9\xC3\x89\xFF");
    TextInput input{.mode = mode, .text = std::move(bytes)};
    if (input.mode % 2 != 0) {
        for (char &c : input.text) {
            c = ALPHABET[static_cast<unsigned char>(c) % ALPHABET.size()];
        }
    }
    return input;
}

// Byte 0 is the mode, the rest of the input is the text.
inline auto read_text(fuzz_oracle::ByteReader &in) -> TextInput {
    const std::uint8_t mode = in.u8();
    return text_input(mode, in.rest());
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
    auto names = std::to_array<std::string>({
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
    });
    static_assert(names.size() == RELATED);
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
