/**
 * @file fuzz_where_optional.cpp
 * @brief libFuzzer harness — std::optional columns holding NULLs, checked against raw SQL (#120).
 *
 * Each input writes rows with a std::optional<int> and a std::optional<std::string> column through
 * Storm and through hand-written SQL, and compares the two databases after every write:
 *
 *   - insert(obj) for the first rows, insert(span) for the rest;
 *   - update(obj), update(span) and where().update<cols...>(), each moving values and NULLs between
 *     rows, so a value becomes NULL and a NULL a value.
 *
 * The values derive from the operands, as in fuzz_where_int and fuzz_where_string. It then compares
 * the rows returned by, on each column: every comparison, is_null(), is_not_null(), == and !=
 * std::nullopt, and three such terms nested with AND / OR; LIKE on the text; and one term of each
 * column joined. std::nullopt is an operand of == and != only, and a std::optional value is never
 * one: anything else is a compile error (#625, #997).
 *
 * There is no catch(...): an exception escaping Storm is itself a finding.
 */

// NOLINTBEGIN(modernize-use-trailing-return-type,cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <meta> // BEFORE import std; — the fields:: block below uses std::meta::
#include <sqlite3.h>

import storm;
import std;

#include "fuzz_where.h" // AFTER import storm;

struct FuzzOptionalModel {
    [[= storm::primary_assigned]] int id{};
    std::optional<int>                number;
    std::optional<std::string>        text;
};

// Field selectors (#518). The two-line form, like fuzz_models.h.
namespace fields {
    struct FuzzOptionalModelT;
    consteval {
        std::meta::define_aggregate(^^FuzzOptionalModelT, storm::field_specs_for(^^FuzzOptionalModel));
    }
    inline constexpr FuzzOptionalModelT FuzzOptionalModel{};
} // namespace fields

template <> struct fuzz_where::Table<FuzzOptionalModel> {
    static constexpr std::string_view INSERT =
            R"(INSERT INTO "fuzzoptionalmodel" ("id", "number", "text") VALUES (?, ?, ?))";
    static constexpr std::string_view UPDATE =
            R"(UPDATE "fuzzoptionalmodel" SET "number" = ?2, "text" = ?3 WHERE "id" = ?1)";
    static constexpr std::string_view SELECT = R"(SELECT "id", "number", "text" FROM "fuzzoptionalmodel" WHERE )";
    static auto                       columns() -> std::vector<std::string> {
        return {"id", "number", "text"};
    }
    static auto values(const FuzzOptionalModel& row) -> std::vector<RawValue> {
        return {to_raw(row.id), to_raw(row.number), to_raw(row.text)};
    }
};

namespace {

    using Model = FuzzOptionalModel;

    constexpr int TERMS = fuzz_oracle::COMPARISONS + fuzz_oracle::NULL_TESTS;

    // The comparisons of a nullable column, then its NULL tests.
    template <typename F, typename V>
    auto term(const F& field, std::string_view col, int op, const V& x, const V& y) -> fuzz_oracle::Where {
        return op < fuzz_oracle::COMPARISONS ? fuzz_oracle::comparison(field, col, op, x, y)
                                             : fuzz_oracle::null_test(field, col, op - fuzz_oracle::COMPARISONS);
    }

    // Both columns set in ten rows, then a NULL in both, in the text and in the number.
    auto related_rows(int x, int y, const fuzz_where::TextInput& input) -> std::vector<Model> {
        std::vector<Model> rows;
        for (const auto& [number, named] :
             std::views::zip(fuzz_where::related_numbers(x, y), fuzz_where::related_rows(input))) {
            rows.push_back({.id = named.id, .number = number, .text = named.name});
        }
        const int next = static_cast<int>(rows.size()) + 1;
        rows.push_back({.id = next});
        rows.push_back({.id = next + 1, .number = x});
        rows.push_back({.id = next + 2, .text = input.text});
        return rows;
    }

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    fuzz_oracle::ByteReader     in(data, size);
    const auto                  x     = static_cast<int>(in.u32());
    const auto                  y     = static_cast<int>(in.u32());
    const std::uint8_t          mode  = in.u8();
    const fuzz_where::TextInput input = fuzz_where::text_input(mode, in.bytes(24));
    const std::vector<Model>    rows  = related_rows(x, y, input);
    const auto                  dbs   = fuzz_where::open_inserted(rows, in.u8() % (rows.size() + 1));

    // One row's id with the number of a second row and the text of a third.
    const auto changed = [&] {
        Model obj{.id = rows[in.u8() % rows.size()].id};
        obj.number = rows[in.u8() % rows.size()].number;
        obj.text   = rows[in.u8() % rows.size()].text;
        return obj;
    };
    const auto& f = fields::FuzzOptionalModel;
    fuzz_where::check_updates(dbs, changed, [&](const Model& obj) {
        return storm::QuerySet<Model>().where(f.id == obj.id).update<f.number, f.text>(obj).execute();
    });

    const auto number_term = [&](int op, int a, int b) { return term(f.number, R"("number")", op, a, b); };
    const auto text_term   = [&](int op, const std::string& a, const std::string& b) {
        return term(f.text, R"("text")", op, a, b);
    };
    const std::string& text = input.text;
    const std::string  half = text.substr(0, text.size() / 2);
    fuzz_where::check_terms(dbs, number_term, TERMS, x, y, fuzz_where::next_to(x, true), in);
    fuzz_where::check_select(dbs, number_term(fuzz_oracle::BETWEEN, y, x));
    fuzz_where::check_terms(dbs, text_term, TERMS, text, half, std::string(), in);
    fuzz_where::check_select(dbs, text_term(fuzz_oracle::BETWEEN, half, text));
    fuzz_where::check_select(dbs, {f.text.like(text), R"("text" LIKE ?)", {text}});

    auto       number = number_term(in.u8() % TERMS, x, y);
    auto       words  = text_term(in.u8() % TERMS, text, half);
    const bool is_and = in.boolean();
    fuzz_where::check_select(dbs, fuzz_oracle::combine(std::move(number), std::move(words), is_and));
    return 0;
}

// NOLINTEND(modernize-use-trailing-return-type,cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)
