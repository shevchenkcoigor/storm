#pragma once

// Shared by the WHERE harnesses (fuzz_where_*, fuzz_like_pattern), fuzz_blob and, through
// fuzz_aggregate.h, the aggregate ones: the same rows in DB A and its raw twin, one SELECT ... WHERE through
// Storm on A and hand-written on B, and the comparison of the rows they return (fuzz_oracle.h).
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
template <typename Model, typename Row = Model> auto insert(const Databases<Model> &dbs, const Row &row) -> void {
    const auto values = Table<Row>::values(row);
    for (sqlite3 *db : {dbs.a, dbs.b.get()}) {
        fuzz_oracle::must_run(db, Table<Row>::INSERT, values);
    }
}

// Fresh databases for one input, both holding `rows` and an empty table of each Related model.
template <typename Model, typename... Related> auto open_seeded(const std::vector<Model> &rows) -> Databases<Model> {
    sqlite3 *const a = fuzz_oracle::open_storm_db<Model, Related...>();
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

    const auto to_rows = [](const auto &objects) {
        std::vector<Model> found(objects.begin(), objects.end());
        std::ranges::sort(found, {}, &Model::id);
        fuzz_oracle::Rows rows;
        for (const auto &row : found) {
            rows.push_back(Table<Model>::values(row) | std::views::transform(fuzz_oracle::to_cell) |
                           std::ranges::to<std::vector>());
        }
        return rows;
    };
    const auto storm = storm::QuerySet<Model>().where(where.expr).select().execute();
    fuzz_oracle::check_returned(fuzz_oracle::describe(sql, where.binds), Table<Model>::columns(),
                                {.storm = storm ? fuzz_oracle::Returned(to_rows(*storm))
                                                : std::unexpected(std::string(storm.error().message())),
                                 .raw = fuzz_oracle::query_rows(dbs.b.get(), sql, where.binds)},
                                dbs.a, dbs.b.get());
}

// Three terms, joined by AND / OR and nested either way, as the input chooses. `term(op, x, y)`
// builds one comparison, for `op` in [0, ops).
template <typename Term, typename V>
auto nested_terms(const Term &term, int ops, const V &x, const V &y, const V &z, fuzz_oracle::ByteReader &in) -> Where {
    const std::uint8_t shape = in.u8();
    Where first = term(in.u8() % ops, x, y);
    Where second = term(in.u8() % ops, y, x);
    Where third = term(in.u8() % ops, z, y);
    return fuzz_oracle::nest(std::move(first), std::move(second), std::move(third), shape);
}

// Passes each comparison of `term` to `check`, then nested_terms().
template <typename Check, typename Term, typename V>
    requires std::invocable<const Check &, Where>
auto check_terms(const Check &check, const Term &term, int ops, V x, V y, V z, fuzz_oracle::ByteReader &in) -> void {
    for (int op = 0; op < ops; ++op) {
        check(term(op, x, y));
    }
    check(nested_terms(term, ops, x, y, z, in));
}

// The same, each as the WHERE of a check_select().
template <typename Model, typename Term, typename V>
auto check_terms(const Databases<Model> &dbs, const Term &term, int ops, V x, V y, V z, fuzz_oracle::ByteReader &in)
    -> void {
    check_terms([&](const Where &where) { check_select(dbs, where); }, term, ops, std::move(x), std::move(y),
                std::move(z), in);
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

// Any bit pattern (one in four), a special value random bits rarely hit (one in four), or a small
// number with a fraction.
template <typename T> auto read_real(fuzz_oracle::ByteReader &in) -> T {
    using Limits = std::numeric_limits<T>;
    static constexpr auto SPECIAL =
        std::to_array<T>({Limits::quiet_NaN(), Limits::infinity(), -Limits::infinity(), T{-0.0}, T{0},
                          Limits::denorm_min(), Limits::min(), Limits::max()});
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

// A value a NOT NULL column can store: SQLite turns a NaN into NULL.
template <typename T> auto or_zero(T v) -> T { return std::isnan(v) ? T{} : v; }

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

    // The other operand of a text comparison.
    [[nodiscard]] auto half() const -> std::string { return text.substr(0, text.size() / 2); }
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
        input.half(),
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
