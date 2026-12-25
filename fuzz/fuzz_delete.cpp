/**
 * @file fuzz_delete.cpp
 * @brief libFuzzer harness — DELETE, checked against a hand-written SQL twin (#120).
 *
 * Each input seeds the same rows into a fresh Storm database (DB A) and its raw twin (DB B, see
 * fuzz_oracle.h), then runs ONE of:
 *
 *   0  single-object erase       QuerySet::erase(obj)
 *   1  bulk erase                QuerySet::erase(std::span<const T>)
 *   2  conditional erase         where(expr).erase() — or no where() at all
 *   3  full-table erase          erase_all()
 *
 * through Storm on A and one hand-written DELETE, with the same bound values, on B. It then
 * checks that both agree on success, that both tables hold the same rows, cell for cell, that
 * Storm left no transaction open, and that an erase() with no where() is refused without running
 * any SQL.
 *
 * Chunking: Storm splits a bulk erase into IN lists of at most CHUNK keys inside one transaction,
 * so the span sizes are 0-7 or one or two whole chunks -3..+4. The twin deletes every key
 * with one statement, which is what the chunks together must amount to.
 *
 * Errors: a trigger (copied to the twin with the rest of the schema) refuses to delete a row whose
 * value is BLOCKED. A refusal in a later chunk must undo the chunks before it.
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
import storm_orm_statements_erase_grammar; // MAX_CHUNK_ROWS
import std;

#include "fuzz_oracle.h" // AFTER import storm;

struct FuzzDeleteModel {
    [[= storm::primary]] int id{};
    std::string              name;
    int                      value{};
};

// Field selectors (#518). The two-line form, like fuzz_models.h.
namespace fields {
    struct FuzzDeleteModelT;
    consteval {
        std::meta::define_aggregate(^^FuzzDeleteModelT, storm::field_specs_for(^^FuzzDeleteModel));
    }
    inline constexpr FuzzDeleteModelT FuzzDeleteModel{};
} // namespace fields

namespace {

    using fuzz_oracle::ByteReader;
    using fuzz_oracle::RawValue;
    using Model = FuzzDeleteModel;
    using Expr  = decltype(fields::FuzzDeleteModel.value == 0);

    constexpr int CHUNK = static_cast<int>(storm::orm::statements::EraseGrammar<Model>::MAX_CHUNK_ROWS);

    constexpr int BLOCKED = -1; // the trigger refuses to delete a row holding this value

    // What one input seeds and, for a bulk erase, how many objects it passes.
    struct Shape {
        int         rows;    // ids 1..rows
        int         count;   // objects in the span
        int         blocked; // id of the row that cannot be deleted, 0: none
        std::string prefix;  // of every name
    };

    // One input's two databases.
    struct Context {
        sqlite3* a;
        sqlite3* b;
    };

    // Shape::rows rows, by one raw INSERT.
    auto seed(sqlite3* db, const Shape& shape) -> void {
        const std::array<RawValue, 4> values{
                std::int64_t{shape.rows}, shape.prefix, std::int64_t{shape.blocked}, std::int64_t{BLOCKED}
        };
        fuzz_oracle::must_run(
                db,
                "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < ?1) "
                R"(INSERT INTO "fuzzdeletemodel" ("id", "name", "value") )"
                "SELECT i, ?2 || (i % 4), iif(i = ?3, ?4, i % 7) FROM n",
                values
        );
    }

    // The checks shared by every operation that is not refused.
    template <typename Result>
    auto
    check(std::string_view          op,
          const Result&             storm,
          const Context&            ctx,
          std::string_view          twin_sql,
          std::span<const RawValue> binds = {}) -> void {
        if (sqlite3_get_autocommit(ctx.a) == 0) {
            fuzz_oracle::fuzz_fail("Storm left a transaction open", ctx.a, ctx.b, op);
        }
        const auto raw = fuzz_oracle::run(ctx.b, twin_sql, binds);
        fuzz_oracle::check_agreement(
                op, storm.has_value(), storm ? std::string() : std::string(storm.error().message()), raw, ctx.a, ctx.b
        );
        if (auto diff = fuzz_oracle::first_difference(fuzz_oracle::dump(ctx.a), fuzz_oracle::dump(ctx.b))) {
            std::string what(op);
            what += ": DB A and DB B differ";
            fuzz_oracle::fuzz_fail(what, ctx.a, ctx.b, *diff);
        }
    }

    auto run_single(ByteReader& in, const Shape& shape, const Context& ctx) -> void {
        const std::uint8_t            pick = in.u8(); // mostly a seeded or just-missing id, else any int
        const Model                   obj{.id = pick < 224 ? pick % (shape.rows + 2) : static_cast<int>(in.u32())};
        const std::array<RawValue, 1> binds{std::int64_t{obj.id}};
        check("erase(obj)",
              storm::QuerySet<Model>().erase(obj).execute(),
              ctx,
              R"(DELETE FROM "fuzzdeletemodel" WHERE "id" = ?)",
              binds);
    }

    // Shape::count ids walking 1..rows+1 (the last one is missing) by a fuzzed step: step 1 deletes
    // distinct rows, step 0 repeats one id. Up to three ids are then replaced by any int.
    auto run_bulk(ByteReader& in, const Shape& shape, const Context& ctx) -> void {
        const int          start = in.u16();
        const int          step  = 1 - (in.u8() % 4);
        std::vector<Model> objs(static_cast<std::size_t>(shape.count));
        const int          span = shape.rows + 1;
        for (int i = 0; i < shape.count; ++i) {
            objs[static_cast<std::size_t>(i)].id = 1 + ((((start + (i * step)) % span) + span) % span);
        }
        for (int patches = in.u8() % 4; patches > 0 && !objs.empty(); --patches) {
            const std::size_t at = in.u16() % objs.size();
            objs[at].id          = static_cast<int>(in.u32());
        }

        std::string           sql = R"(DELETE FROM "fuzzdeletemodel" WHERE "id" IN ()";
        std::vector<RawValue> binds;
        for (const auto& obj : objs) {
            sql += binds.empty() ? "?" : ",?";
            binds.emplace_back(std::int64_t{obj.id});
        }
        sql += ')';
        check("erase(span)", storm::QuerySet<Model>().erase(std::span<const Model>(objs)).execute(), ctx, sql, binds);
    }

    // erase() with no where(): must be refused, run no SQL and leave DB A as seeded.
    auto run_refused(const Context& ctx) -> void {
        const fuzz_oracle::StatementLog log(ctx.a);
        const auto                      storm = storm::QuerySet<Model>().erase().execute();
        fuzz_oracle::check_refused(
                "erase()",
                storm ? std::expected<void, std::string>{} : std::unexpected(std::string(storm.error().message())),
                log,
                fuzz_oracle::dump(ctx.b),
                ctx.a,
                ctx.b
        );
    }

    // The WHERE grammar itself is fuzz_update's job; these shapes check that DELETE appends and
    // binds one: each operand type, more than one bind, and a nested OR that needs its parentheses.
    auto run_where(ByteReader& in, const Shape& shape, const Context& ctx) -> void {
        const int form = in.u8() % 5;
        if (form == 0) {
            run_refused(ctx);
            return;
        }
        const int   x = in.u8() % (shape.rows + 2);
        const int   y = in.u8() % (shape.rows + 2);
        const int   v = (in.u8() % 9) - 1; // BLOCKED, a seeded value, or one past them
        std::string s = shape.prefix;
        s += static_cast<char>('0' + (in.u8() % 5));

        const auto erase = [&](const Expr& expr, std::string_view where, std::initializer_list<RawValue> binds) {
            std::string sql = R"(DELETE FROM "fuzzdeletemodel" WHERE )";
            sql += where;
            check("where().erase()", storm::QuerySet<Model>().where(expr).erase().execute(), ctx, sql, binds);
        };
        const RawValue rx{std::int64_t{x}};
        const RawValue ry{std::int64_t{y}};
        const RawValue rv{std::int64_t{v}};
        const auto&    f = fields::FuzzDeleteModel;
        switch (form) {
        case 1:
            return erase(f.id.between(x, y), R"("id" BETWEEN ? AND ?)", {rx, ry});
        case 2:
            return erase(f.name == s, R"("name" = ?)", {s});
        case 3:
            return erase(f.id.in(x, y) || f.value > v, R"("id" IN (?, ?) OR "value" > ?)", {rx, ry, rv});
        default:
            return erase(
                    (f.id <= x || f.value == v) && f.name != s,
                    R"(("id" <= ? OR "value" = ?) AND "name" != ?)",
                    {rx, rv, s}
            );
        }
    }

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    ByteReader in(data, size);
    const int  op    = in.u8() % 4;
    const int  sized = in.u8();
    int        count = sized % 8;  // every operation seeds at least this many rows; bulk also erases this many
    if (op == 1 && sized >= 128) { // bulk only: one or two whole chunks, -3..+4
        count += (sized % 16 < 8 ? CHUNK : 2 * CHUNK) - 3;
    }
    const int   rows    = 1 + count + (in.u8() % 8); // at least one row survives a full walk
    const int   blocked = in.boolean() ? 1 + (in.u16() % rows) : 0;
    const Shape shape{.rows = rows, .count = count, .blocked = blocked, .prefix = in.bytes(6)};

    // A fresh DB A (Storm) and DB B (twin) for every input, so a crash file reproduces alone.
    sqlite3* const a       = fuzz_oracle::open_storm_db<Model>();
    std::string    trigger = R"(CREATE TRIGGER guard BEFORE DELETE ON "fuzzdeletemodel" WHEN old."value" = )";
    trigger += std::to_string(BLOCKED);
    trigger += " BEGIN SELECT RAISE(ABORT, 'blocked row'); END";
    fuzz_oracle::must_run(a, trigger);
    const fuzz_oracle::DbHandle twin = fuzz_oracle::open_twin(a);
    const Context               ctx{.a = a, .b = twin.get()};
    seed(ctx.a, shape);
    seed(ctx.b, shape);

    if (op == 0) {
        run_single(in, shape, ctx);
    } else if (op == 1) {
        run_bulk(in, shape, ctx);
    } else if (op == 2) {
        run_where(in, shape, ctx);
    } else {
        check("erase_all()", storm::QuerySet<Model>().erase_all().execute(), ctx, R"(DELETE FROM "fuzzdeletemodel")");
    }
    return 0;
}

// NOLINTEND(modernize-use-trailing-return-type,cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)
