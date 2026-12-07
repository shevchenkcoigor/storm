/**
 * @file fuzz_update.cpp
 * @brief libFuzzer harness — UPDATE, checked against a hand-written SQL twin (#120).
 *
 * Each input seeds 1-8 rows into a fresh Storm database (DB A) and the same rows into a raw
 * twin (DB B, schema copied from A's sqlite_master — see fuzz_oracle.h), then runs ONE of:
 *
 *   0  single-object update      QuerySet::update(obj)
 *   1  bulk update               QuerySet::update(std::span<const T>)   (0-5 objects)
 *   2  conditional update        where(expr).update<cols...>(proto) — or no where() at all
 *   3  full-table update         update_all<cols...>(proto)
 *
 * through Storm on A and its hand-written SQL equivalent, with the same bound values, on B. It
 * then checks: Storm and the raw SQL agree on success; on success they changed the same number
 * of rows (sqlite3_total_changes delta); both databases hold the same rows, cell for cell — the
 * twin never writes a key, so every primary key is unchanged and a row the WHERE did not match
 * is byte-identical to its seed; and an update<>() with no where() is refused, runs no UPDATE and
 * leaves A untouched. The WHERE nests up to three terms either way, so lost parentheses show.
 *
 * auto_update: Storm stamps `updated_at` with now() whenever it writes a row — the whole-row
 * paths always, and the column-list paths whether or not the caller lists the column (a listed
 * auto_update member is stamped too, not given the caller's value: bind_conditional_set in
 * update.cppm). The twin writes fuzz_oracle::NOW_SENTINEL there, and the comparison accepts on A
 * a timestamp read between the clock before and after the Storm call — the same one in every
 * row when the operation reads the clock once. Every other cell is compared exactly.
 *
 * Statement shape: every SQL statement Storm runs on A is recorded, and each UPDATE's SET list
 * must assign exactly the expected columns, each once — the listed pack plus an unlisted
 * updated_at, or every non-PK column for a whole-row update (so a key in SET fails too). That is
 * how mutant M16 of #937 (`&&` -> `||` in UpdateGrammar::is_unlisted_auto_update) is caught: it
 * appends a LISTED auto_update column a second time (`SET value=?, updated_at=?, updated_at=?`).
 * On SQLite both placeholders get the same now(), so the stored rows are identical and no row
 * comparison can see it; PostgreSQL rejects the statement outright.
 *
 * There is no catch(...): Storm reports errors through std::expected, so an exception escaping
 * here is itself a finding, and a mismatch std::abort()s through fuzz_oracle::fuzz_fail.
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

#include "fuzz_oracle.h" // AFTER import storm;

struct FuzzUpdateModel {
    [[= storm::primary]] int id{};
    // unique + max_length give UPDATE two ways to fail (a duplicate name, a name over 12
    // characters), so error agreement is exercised, not only the happy path.
    [[ = storm::unique, = storm::max_length<12> ]] std::string     name;
    int                                                            value{};
    double                                                         score{};
    std::optional<int>                                             rank;
    [[= storm::auto_update]] std::chrono::system_clock::time_point updated_at{};
};

// Field selectors (#518). The two-line form, like fuzz_models.h.
namespace fields {
    struct FuzzUpdateModelT;
    consteval {
        std::meta::define_aggregate(^^FuzzUpdateModelT, storm::field_specs_for(^^FuzzUpdateModel));
    }
    inline constexpr FuzzUpdateModelT FuzzUpdateModel{};
} // namespace fields

namespace {

    using fuzz_oracle::ByteReader;
    using fuzz_oracle::RawValue;
    using Model = FuzzUpdateModel;
    using Expr  = decltype(fields::FuzzUpdateModel.value == 0);
    using Raw   = std::expected<void, std::string>;

    // Quoted and lowercased, as Storm emits every identifier (#828). Spelled out here rather than
    // read back from Storm: if Storm's naming changed, the seed INSERT fails loudly on DB A.
    constexpr std::string_view TABLE = R"("fuzzupdatemodel")";

    // Seeded ids are odd, so an even id is a row that does not exist.
    constexpr int MAX_ROWS = 8;

    // ---- Values -------------------------------------------------------------------------------

    // Mostly small finite values; one in eight is raw IEEE bits (NaN, +-inf, denormals), which
    // SQLite stores as NULL for NaN — a NOT NULL violation both sides must agree on.
    auto read_double(ByteReader& in) -> double {
        if (in.u8() % 8 == 0) {
            return std::bit_cast<double>(in.u64());
        }
        return static_cast<double>(static_cast<std::int16_t>(in.u16())) / 8.0;
    }

    // [1970, ~2255) with a sub-second part, which Storm floors to whole seconds. The upper bound
    // keeps the value representable for any system_clock period down to nanoseconds.
    auto read_time(ByteReader& in) -> std::chrono::system_clock::time_point {
        const auto secs   = static_cast<std::int64_t>(in.u64() % 9'000'000'000ULL);
        const auto micros = static_cast<std::int64_t>(in.u32() % 1'000'000U);
        return std::chrono::system_clock::time_point{std::chrono::duration_cast<std::chrono::system_clock::duration>(
                std::chrono::seconds{secs} + std::chrono::microseconds{micros}
        )};
    }

    auto read_object(ByteReader& in, int id) -> Model {
        Model m;
        m.id    = id;
        m.name  = in.bytes(15); // up to 15 bytes: past max_length<12> now and then
        m.value = static_cast<int>(in.u32());
        m.score = read_double(in);
        if (in.boolean()) {
            m.rank = static_cast<int>(in.u16()) - 32768;
        }
        m.updated_at = read_time(in);
        return m;
    }

    auto ts_raw(std::chrono::system_clock::time_point tp) -> RawValue {
        return fuzz_oracle::epoch_seconds(tp);
    }

    auto rank_raw(const std::optional<int>& rank) -> RawValue {
        return rank ? RawValue{std::int64_t{*rank}} : RawValue{};
    }

    // ---- Seed ---------------------------------------------------------------------------------

    // The same `rows` rows into both databases, by the same raw INSERT, so the seed itself does
    // not go through Storm (an INSERT would stamp updated_at with now()). The seed reads the
    // input's LAST bytes: an input that runs out leaves zero values and "#<n>" names, still valid.
    auto seed(ByteReader& in, int rows, sqlite3* a, sqlite3* b) -> void {
        std::string sql = "INSERT INTO ";
        sql += TABLE;
        sql += R"( ("id", "name", "value", "score", "rank", "updated_at") VALUES (?, ?, ?, ?, ?, datetime(?, 'unixepoch')))";
        for (int i = 0; i < rows; ++i) {
            // A unique name within max_length: at most 6 fuzz bytes + "#" + the row digit.
            std::string name = in.bytes(6);
            name += '#';
            name += static_cast<char>('0' + i);
            const auto         score = static_cast<double>(static_cast<std::int16_t>(in.u16())) / 4.0;
            std::optional<int> rank;
            if (in.boolean()) {
                rank = static_cast<int>(in.u8());
            }
            const std::array<RawValue, 6> values{
                    std::int64_t{(2 * i) + 1},
                    std::move(name),
                    std::int64_t{static_cast<std::int32_t>(in.u32())},
                    score,
                    rank_raw(rank),
                    ts_raw(read_time(in)),
            };
            for (sqlite3* db : {a, b}) {
                if (auto r = fuzz_oracle::run(db, sql, values); !r) {
                    std::string detail = sql;
                    detail += '\n';
                    detail += r.error();
                    fuzz_oracle::fuzz_fail("seed INSERT failed", a, b, detail);
                }
            }
        }
    }

    // ---- Raw twin helpers ---------------------------------------------------------------------

    enum class Col : std::uint8_t { Name, Value, Score, Rank, UpdatedAt };

    template <Col C> consteval auto selector() {
        if constexpr (C == Col::Name) {
            return fields::FuzzUpdateModel.name;
        } else if constexpr (C == Col::Value) {
            return fields::FuzzUpdateModel.value;
        } else if constexpr (C == Col::Score) {
            return fields::FuzzUpdateModel.score;
        } else if constexpr (C == Col::Rank) {
            return fields::FuzzUpdateModel.rank;
        } else {
            return fields::FuzzUpdateModel.updated_at;
        }
    }

    // The column name, as Storm emits it (unquoted here).
    constexpr auto column_name(Col c) -> std::string_view {
        switch (c) {
        case Col::Name:
            return "name";
        case Col::Value:
            return "value";
        case Col::Score:
            return "score";
        case Col::Rank:
            return "rank";
        case Col::UpdatedAt:
            break;
        }
        return "updated_at";
    }

    // The SET targets an UPDATE of `cols` must emit: `cols` plus updated_at when it is unlisted
    // (Storm appends an unlisted auto_update column), each exactly once.
    auto with_stamp(std::span<const Col> cols) -> std::vector<Col> {
        std::vector<Col> out(cols.begin(), cols.end());
        if (std::ranges::find(out, Col::UpdatedAt) == out.end()) {
            out.push_back(Col::UpdatedAt);
        }
        return out;
    }

    auto column_names(std::span<const Col> cols) -> std::vector<std::string> {
        std::vector<std::string> out;
        for (const Col c : cols) {
            out.emplace_back(column_name(c));
        }
        return out;
    }

    // Every non-PK column: what a whole-row UPDATE sets.
    constexpr std::array<Col, 5> WHOLE_ROW{Col::Name, Col::Value, Col::Score, Col::Rank, Col::UpdatedAt};

    // Append `"col"=?` for one SET target, binding the caller's value from `m`.
    auto append_set(Col c, const Model& m, std::string& sql, std::vector<RawValue>& binds) -> void {
        sql += '"';
        sql += column_name(c);
        sql += "\"=";
        switch (c) {
        case Col::Name:
            binds.emplace_back(m.name);
            break;
        case Col::Value:
            binds.emplace_back(std::int64_t{m.value});
            break;
        case Col::Score:
            binds.emplace_back(m.score);
            break;
        case Col::Rank:
            binds.push_back(rank_raw(m.rank));
            break;
        case Col::UpdatedAt: // listed or not, Storm stamps an auto_update column with now()
            sql += '\'';
            sql += fuzz_oracle::NOW_SENTINEL;
            sql += '\'';
            return;
        }
        sql += '?';
    }

    // "UPDATE t SET <cols>, updated_at=<now>": updated_at is stamped exactly once, listed or not.
    auto set_clause_sql(std::span<const Col> cols, const Model& m, std::vector<RawValue>& binds) -> std::string {
        std::string sql = "UPDATE ";
        sql += TABLE;
        sql += " SET ";
        const std::vector<Col> targets = with_stamp(cols);
        for (std::size_t i = 0; i < targets.size(); ++i) {
            sql += i == 0 ? "" : ", ";
            append_set(targets[i], m, sql, binds);
        }
        return sql;
    }

    // Whole-row UPDATE of one object: every non-PK column, updated_at always stamped.
    auto whole_row_twin(sqlite3* b, const Model& m) -> Raw {
        std::vector<RawValue> binds;
        std::string           sql = set_clause_sql(WHOLE_ROW, m, binds);
        sql += R"( WHERE "id"=?)";
        binds.emplace_back(std::int64_t{m.id});
        return fuzz_oracle::run(b, sql, binds);
    }

    // Storm wraps a bulk update of two or more objects in one transaction and stops at the first
    // failing row, so the twin does the same: BEGIN, each row, then COMMIT or ROLLBACK.
    auto bulk_twin(sqlite3* b, std::span<const Model> objs) -> Raw {
        if (objs.size() < 2) {
            return objs.empty() ? Raw{} : whole_row_twin(b, objs[0]);
        }
        if (auto r = fuzz_oracle::run(b, "BEGIN"); !r) {
            return r;
        }
        for (const auto& m : objs) {
            if (auto r = whole_row_twin(b, m); !r) {
                (void)fuzz_oracle::run(b, "ROLLBACK");
                return r;
            }
        }
        return fuzz_oracle::run(b, "COMMIT");
    }

    // ---- WHERE: the Storm expression and its SQL, built side by side --------------------------

    struct Where {
        Expr                  expr;
        std::string           sql;
        std::vector<RawValue> binds;
    };

    // One comparison on `field`, chosen by `op`: the six operators, IN (a, b), BETWEEN a AND b.
    template <typename F, typename V>
    auto comparison(const F& field, std::string_view col, int op, const V& x, const V& y, RawValue rx, RawValue ry)
            -> Where {
        const auto sql = [col](std::string_view tail) {
            std::string out(col);
            out += tail;
            return out;
        };
        switch (op) {
        case 0:
            return {field == x, sql(" = ?"), {rx}};
        case 1:
            return {field != x, sql(" != ?"), {rx}};
        case 2:
            return {field < x, sql(" < ?"), {rx}};
        case 3:
            return {field <= x, sql(" <= ?"), {rx}};
        case 4:
            return {field > x, sql(" > ?"), {rx}};
        case 5:
            return {field >= x, sql(" >= ?"), {rx}};
        case 6:
            return {field.in(x, y), sql(" IN (?, ?)"), {std::move(rx), std::move(ry)}};
        default:
            return {field.between(x, y), sql(" BETWEEN ? AND ?"), {std::move(rx), std::move(ry)}};
        }
    }

    auto read_term(ByteReader& in) -> Where {
        const int which = in.u8() % 6;
        const int op    = in.u8() % 8;
        switch (which) {
        case 0: { // id: small, so it hits seeded (odd) and missing (even) rows
            const int x = in.u8() % (2 * MAX_ROWS + 2);
            const int y = in.u8() % (2 * MAX_ROWS + 2);
            return comparison(fields::FuzzUpdateModel.id, R"("id")", op, x, y, std::int64_t{x}, std::int64_t{y});
        }
        case 1: {
            const auto x = static_cast<int>(in.u32());
            const auto y = static_cast<int>(in.u32());
            return comparison(fields::FuzzUpdateModel.value, R"("value")", op, x, y, std::int64_t{x}, std::int64_t{y});
        }
        case 2: {
            std::string x = in.bytes(8);
            std::string y = in.bytes(8);
            return comparison(fields::FuzzUpdateModel.name, R"("name")", op, x, y, x, y);
        }
        case 3: {
            const double x = read_double(in);
            const double y = read_double(in);
            return comparison(fields::FuzzUpdateModel.score, R"("score")", op, x, y, x, y);
        }
        case 4: {
            const int x = static_cast<int>(in.u8()) - 8;
            const int y = static_cast<int>(in.u8()) - 8;
            return comparison(fields::FuzzUpdateModel.rank, R"("rank")", op, x, y, std::int64_t{x}, std::int64_t{y});
        }
        default:
            if (op % 2 == 0) {
                return {fields::FuzzUpdateModel.rank.is_null(), R"("rank" IS NULL)", {}};
            }
            return {fields::FuzzUpdateModel.rank.is_not_null(), R"("rank" IS NOT NULL)", {}};
        }
    }

    // `left AND right` / `left OR right`: Storm's tree from && / ||, the twin's text with both
    // sides parenthesised, the binds in text order (Storm binds the left subtree first).
    auto combine(Where left, Where right, bool is_and) -> Where {
        std::string sql = "(";
        sql += left.sql;
        sql += is_and ? ") AND (" : ") OR (";
        sql += right.sql;
        sql += ')';
        std::vector<RawValue> binds = std::move(left.binds);
        binds.insert(binds.end(), right.binds.begin(), right.binds.end());
        Expr expr = is_and ? (left.expr && right.expr) : (left.expr || right.expr);
        return Where{std::move(expr), std::move(sql), std::move(binds)};
    }

    // nullopt = no where() at all (the refusal path). Otherwise one term, two joined by AND / OR,
    // or three nested either way - `(t1 op t2) op t3` or `t1 op (t2 op t3)` - so Storm emitting a
    // nested AND/OR without its parentheses changes which rows match (AND binds tighter than OR).
    auto read_where(ByteReader& in) -> std::optional<Where> {
        const int mode = in.u8() % 8;
        if (mode == 0) {
            return std::nullopt;
        }
        Where first = read_term(in);
        if (mode <= 2) {
            return first;
        }
        if (mode <= 4) {
            return combine(std::move(first), read_term(in), /*is_and=*/mode == 3);
        }
        const std::uint8_t shape   = in.u8();
        const bool         outer   = (shape & 1U) != 0; // the operator at the top of the tree
        const bool         inner   = (shape & 2U) != 0; // the operator of the nested pair
        const bool         nest_lt = (shape & 4U) != 0; // nest on the left, else on the right
        Where              second  = read_term(in);
        Where              third   = read_term(in);
        if (nest_lt) {
            return combine(combine(std::move(first), std::move(second), inner), std::move(third), outer);
        }
        return combine(std::move(first), combine(std::move(second), std::move(third), inner), outer);
    }

    // ---- One checked operation -----------------------------------------------------------------

    // What the Storm side of one operation produced, plus the clock read around it.
    struct StormRun {
        bool                                  ok;
        std::string                           error;
        std::chrono::system_clock::time_point before;
        std::chrono::system_clock::time_point after;
    };

    template <typename Fn> auto run_storm(Fn&& fn) -> StormRun {
        StormRun run{.ok = false, .error = {}, .before = std::chrono::system_clock::now(), .after = {}};
        auto     result = std::forward<Fn>(fn)();
        run.after       = std::chrono::system_clock::now();
        run.ok          = result.has_value();
        if (!result) {
            run.error = result.error().message();
        }
        return run;
    }

    // One input's two databases, DB A's seeded state, and the log of what Storm ran on A.
    struct Context {
        sqlite3*                         a;
        sqlite3*                         b;
        const fuzz_oracle::Dump&         seeded;
        const fuzz_oracle::StatementLog& log;
    };

    // fuzz_fail with "<op>: <what>", followed by the SQL Storm ran on DB A.
    [[noreturn]] auto
    fail_op(std::string_view op, std::string_view what, const Context& ctx, std::string_view detail = {}) -> void {
        std::string message(op);
        message += ": ";
        message += what;
        std::string full(detail);
        full += "\n-- SQL Storm ran on DB A:";
        for (const auto& sql : ctx.log.statements()) {
            full += "\n  ";
            full += sql;
        }
        fuzz_oracle::fuzz_fail(message, ctx.a, ctx.b, full);
    }

    // The checks shared by every operation (see the file comment). `twin` runs the raw SQL on B;
    // `set_columns` is exactly what each UPDATE Storm runs must assign (empty: none may run); `one_clock_read`: the
    // Storm call reads now() once, so every stamped row holds one value.
    template <typename Twin>
    auto
    check(std::string_view     op,
          const StormRun&      storm,
          const Context&       ctx,
          std::int64_t         changes_a,
          std::span<const Col> set_columns,
          bool                 one_clock_read,
          Twin&&               twin) -> void {
        sqlite3* const a = ctx.a;
        sqlite3* const b = ctx.b;
        // An empty `set_columns` means no UPDATE may run at all (a bulk update of zero objects).
        fuzz_oracle::check_update_set_columns(
                op, ctx.log, column_names(set_columns), storm.ok && !set_columns.empty(), a, b
        );
        const std::int64_t changes_b = sqlite3_total_changes(b);
        const Raw          raw       = std::forward<Twin>(twin)();
        fuzz_oracle::check_agreement(op, storm.ok, storm.error, raw, a, b);

        const std::int64_t delta_a = sqlite3_total_changes(a) - changes_a;
        const std::int64_t delta_b = sqlite3_total_changes(b) - changes_b;
        if (storm.ok && delta_a != delta_b) {
            std::string detail = "Storm changed ";
            detail += std::to_string(delta_a);
            detail += " rows, the raw SQL ";
            detail += std::to_string(delta_b);
            fail_op(op, "rows affected differ", ctx, detail);
        }

        // Cell by cell against the twin, which never writes a key, so this also proves every
        // primary key is unchanged and every row the WHERE did not match is byte-identical.
        const fuzz_oracle::NowWindow window{
                .column         = "updated_at",
                .lo             = fuzz_oracle::sqlite_datetime(b, fuzz_oracle::epoch_seconds(storm.before)),
                .hi             = fuzz_oracle::sqlite_datetime(b, fuzz_oracle::epoch_seconds(storm.after)),
                .one_clock_read = one_clock_read,
        };
        if (auto diff = fuzz_oracle::first_difference(fuzz_oracle::dump(a), fuzz_oracle::dump(b), window)) {
            fail_op(op, "DB A and DB B differ", ctx, *diff);
        }
    }

    // Column-list update (conditional or full-table) for one compile-time SET pack. One statement,
    // one bind-time now(): every stamped row must hold the same timestamp.
    template <Col... Cs>
    auto run_column_update(bool all, const std::optional<Where>& where, const Model& proto, const Context& ctx)
            -> void {
        constexpr std::array<Col, sizeof...(Cs)> COLS{Cs...};
        const std::vector<Col>                   targets        = with_stamp(COLS);
        constexpr bool                           ONE_CLOCK_READ = true;
        const std::int64_t                       changes_a      = sqlite3_total_changes(ctx.a);
        if (all) {
            const auto storm = run_storm([&] {
                return storm::QuerySet<Model>().template update_all<selector<Cs>()...>(proto).execute();
            });
            check("update_all<>()", storm, ctx, changes_a, targets, ONE_CLOCK_READ, [&] {
                std::vector<RawValue> binds;
                return fuzz_oracle::run(ctx.b, set_clause_sql(COLS, proto, binds), binds);
            });
            return;
        }
        if (!where) {
            // update<>() with no where(): must be refused, and DB A left exactly as seeded.
            const auto storm = run_storm([&] {
                return storm::QuerySet<Model>().template update<selector<Cs>()...>(proto).execute();
            });
            if (storm.ok) {
                fuzz_oracle::fuzz_fail("update<>() without where() was not refused", ctx.a, ctx.b);
            }
            for (const auto& sql : ctx.log.statements()) {
                if (sql.starts_with("UPDATE ")) {
                    fuzz_oracle::fuzz_fail("refused update<>() still ran an UPDATE", ctx.a, ctx.b, sql);
                }
            }
            if (auto diff = fuzz_oracle::first_difference(ctx.seeded, fuzz_oracle::dump(ctx.a))) {
                fuzz_oracle::fuzz_fail("refused update<>() still changed DB A", ctx.a, ctx.b, *diff);
            }
            return;
        }
        const auto storm = run_storm([&] {
            return storm::QuerySet<Model>().where(where->expr).template update<selector<Cs>()...>(proto).execute();
        });
        check("where().update<>()", storm, ctx, changes_a, targets, ONE_CLOCK_READ, [&] {
            std::vector<RawValue> binds;
            std::string           sql = set_clause_sql(COLS, proto, binds);
            sql += " WHERE ";
            sql += where->sql;
            binds.insert(binds.end(), where->binds.begin(), where->binds.end());
            return fuzz_oracle::run(ctx.b, sql, binds);
        });
    }

    // The SET packs. The first one lists updated_at next to another column, so even an input
    // too short to choose a pack exercises the listed-auto_update path (M16 of #937).
    auto run_column_update_pack(
            int pack, bool all, const std::optional<Where>& where, const Model& proto, const Context& ctx
    ) -> void {
        using enum Col;
        switch (pack) {
        case 0:
            return run_column_update<Value, UpdatedAt>(all, where, proto, ctx);
        case 1:
            return run_column_update<Name>(all, where, proto, ctx);
        case 2:
            return run_column_update<UpdatedAt>(all, where, proto, ctx);
        case 3:
            return run_column_update<Score, Rank>(all, where, proto, ctx);
        case 4:
            return run_column_update<UpdatedAt, Name, Rank>(all, where, proto, ctx);
        case 5:
            return run_column_update<Rank>(all, where, proto, ctx);
        default:
            return run_column_update<Name, Value, Score, Rank, UpdatedAt>(all, where, proto, ctx);
        }
    }

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    // Decode the operation BEFORE the seed, so the bytes libFuzzer mutates first choose what runs.
    ByteReader in(data, size);
    const int  op     = in.u8() % 4;
    const int  rows   = 1 + (in.u8() % MAX_ROWS);
    const int  max_id = (2 * rows) + 1; // seeded ids are 1, 3, ..., 2*rows-1; even ones are missing

    std::vector<Model>   objs; // op 0: one object, op 1: 0-5 (repeated and missing ids allowed)
    int                  pack = 0;
    std::optional<Where> where;
    Model                proto;
    if (op == 0) {
        objs.push_back(read_object(in, in.u8() % (max_id + 1)));
    } else if (op == 1) {
        const int count = in.u8() % 6;
        for (int i = 0; i < count; ++i) {
            objs.push_back(read_object(in, in.u8() % (max_id + 1)));
        }
    } else {
        pack = in.u8() % 7;
        if (op == 2) {
            where = read_where(in);
        }
        proto = read_object(in, 0);
    }

    // A fresh DB A (Storm) and DB B (twin) for every input, so a crash file reproduces alone.
    if (auto set = storm::db::DefaultConnection<>::set(":memory:"); !set) {
        fuzz_oracle::fuzz_fail("cannot open DB A", nullptr, nullptr, set.error().message());
    }
    const auto conn = storm::db::DefaultConnection<>::get();
    if (auto created = storm::orm::schema::SchemaStatement<Model>::create_table_if_not_exists(conn); !created) {
        fuzz_oracle::fuzz_fail("CREATE TABLE failed", nullptr, nullptr, created.error().message());
    }
    sqlite3* const              a    = conn->get();
    const fuzz_oracle::DbHandle twin = fuzz_oracle::open_twin(a);
    sqlite3* const              b    = twin.get();
    seed(in, rows, a, b);
    const fuzz_oracle::Dump seeded = fuzz_oracle::dump(a);
    // Installed after the seed, so it records only what Storm runs.
    const fuzz_oracle::StatementLog log(a);
    const Context                   ctx{.a = a, .b = b, .seeded = seeded, .log = log};

    const std::int64_t changes_a = sqlite3_total_changes(a);
    if (op == 0) {
        const Model& obj   = objs.front();
        const auto   storm = run_storm([&] { return storm::QuerySet<Model>().update(obj).execute(); });
        check("update(obj)", storm, ctx, changes_a, WHOLE_ROW, /*one_clock_read=*/true, [&] {
            return whole_row_twin(b, obj);
        });
    } else if (op == 1) { // now() is read once per object
        const auto storm =
                run_storm([&] { return storm::QuerySet<Model>().update(std::span<const Model>(objs)).execute(); });
        check("update(span)",
              storm,
              ctx,
              changes_a,
              objs.empty() ? std::span<const Col>{} : std::span<const Col>{WHOLE_ROW},
              /*one_clock_read=*/false,
              [&] { return bulk_twin(b, objs); });
    } else { // 2: where(...).update<cols...>(proto), or no where() at all; 3: update_all<cols...>(proto)
        run_column_update_pack(pack, /*all=*/op == 3, where, proto, ctx);
    }
    return 0;
}

// NOLINTEND(modernize-use-trailing-return-type,cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)
