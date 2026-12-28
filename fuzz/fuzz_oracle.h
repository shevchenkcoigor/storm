#pragma once

// Differential oracle shared by the result-checking fuzz harnesses (#120).
//
// A harness runs one operation through Storm on DB A (the thread's DefaultConnection) and the
// equivalent hand-written SQL, with the same bound values, on DB B (a raw sqlite3 handle opened
// here). It then compares a full dump of both databases. SQLite itself is the reference: nothing
// here re-implements WHERE, collation or NULL semantics in C++.
//
//   - DB B's schema is copied from DB A's sqlite_master (open_twin), so it is exactly the DDL
//     Storm emitted and cannot drift from it.
//   - dump() reads every user table ordered by its primary key; first_difference() compares two
//     dumps cell by cell (type and bytes, so 1 vs 1.0 vs '1' all differ).
//   - A read harness compares the rows a SELECT returned instead: check_rows() sets Storm's
//     objects, as Cells, against the rows of the hand-written SELECT on DB B. check_returned() also
//     compares the errors when both sides fail.
//   - check_write() checks a write: both sides agree on success, Storm left no transaction open, and
//     both databases hold the same rows.
//   - Where / comparison() / null_test() / combine() / nest() build a Storm expression and its hand-written SQL
//     side by side, so a WHERE or HAVING harness cannot pair one with the other's text by accident.
//   - StatementLog records the SQL Storm actually ran on DB A; check_update_set_columns() fails
//     an UPDATE whose SET list is not exactly the expected columns, each once (a duplicate is
//     invisible in SQLite's rows - it keeps the rightmost - while PostgreSQL rejects it).
//   - NowWindow compares an auto_update column Storm stamped with now() (see below).
//   - check_refused() checks that an operation with no where() is refused and changes nothing.
//   - fuzz_fail() prints the reason and both dumps to stderr, then std::abort()s. The harnesses
//     have no catch(...) at all, so nothing can swallow it; libFuzzer records the abort as a crash
//     and keeps the input as a reproducer.
//
// Every harness rebuilds both databases at the start of EVERY input, so a crash file reproduces
// on its own, without the inputs that ran before it.
//
// IMPORTANT: include AFTER `import storm; import std;`, with <sqlite3.h>, <cstdio> and <cstdlib>
// already included textually BEFORE the imports (import std; cannot deliver the stderr / SQLITE_*
// macros). The includes below are then no-op re-includes, never a first textual pull after the
// module (COMPILER_ISSUES §9, Finding B).
//
// Deliberately std::format-free (building strings with += only), like the rest of the tree.

#include <cstdio>
#include <cstdlib>
#include <sqlite3.h>

// NOLINTBEGIN(modernize-use-trailing-return-type,cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)

namespace fuzz_oracle {

// ---- Input reader ----------------------------------------------------------------------
//
// A tiny stand-in for FuzzedDataProvider: <fuzzer/FuzzedDataProvider.h> ships with
// compiler-rt and is not installed in the native clang-p2996 toolchain's resource directory,
// so a harness cannot rely on it. Reads past the end yield zeros, so every input - the empty
// one included - decodes to a complete, valid operation.
class ByteReader {
  public:
    ByteReader(const std::uint8_t *data, std::size_t size) noexcept : data_(data), size_(size) {}

    auto u8() noexcept -> std::uint8_t { return pos_ < size_ ? data_[pos_++] : std::uint8_t{0}; }

    // Little-endian. Each part is read into a named local first: the operands of `|` are
    // unsequenced, so reading twice in one expression would leave the byte order unspecified.
    auto u16() noexcept -> std::uint16_t {
        const std::uint16_t low = u8();
        const std::uint16_t high = u8();
        return static_cast<std::uint16_t>(low | (high << 8U));
    }

    auto u32() noexcept -> std::uint32_t {
        const std::uint32_t low = u16();
        const std::uint32_t high = u16();
        return low | (high << 16U);
    }

    auto u64() noexcept -> std::uint64_t {
        const std::uint64_t low = u32();
        const std::uint64_t high = u32();
        return low | (high << 32U);
    }

    auto boolean() noexcept -> bool { return (u8() & 1U) != 0; }

    // Up to max_len raw bytes (embedded NULs and invalid UTF-8 included).
    auto bytes(std::size_t max_len) -> std::string {
        const std::size_t len = max_len == 0 ? 0 : u8() % (max_len + 1);
        std::string out;
        for (std::size_t i = 0; i < len; ++i) {
            out.push_back(static_cast<char>(u8()));
        }
        return out;
    }

    // Everything not read yet, as raw bytes.
    auto rest() -> std::string {
        std::string out;
        while (pos_ < size_) {
            out.push_back(static_cast<char>(u8()));
        }
        return out;
    }

  private:
    const std::uint8_t *data_;
    std::size_t size_;
    std::size_t pos_ = 0;
};

// ---- Raw database handles and statements ------------------------------------------------

struct Sqlite3Closer {
    auto operator()(sqlite3 *db) const noexcept -> void { sqlite3_close(db); }
};
using DbHandle = std::unique_ptr<sqlite3, Sqlite3Closer>;

struct StmtFinalizer {
    auto operator()(sqlite3_stmt *stmt) const noexcept -> void { sqlite3_finalize(stmt); }
};
using StmtHandle = std::unique_ptr<sqlite3_stmt, StmtFinalizer>;

// One bound value of a raw statement. Storm binds int and int64 the same way SQLite stores
// them (INTEGER), so one integer alternative covers both.
using Blob = std::vector<std::uint8_t>;
using RawValue = std::variant<std::monostate, std::int64_t, double, std::string, Blob>;

// Bind `values` to `raw` (1-based, in order), checking every return code.
// Returns the SQLite error message on failure.
inline auto bind_all(sqlite3 *db, sqlite3_stmt *raw, std::span<const RawValue> values)
    -> std::expected<void, std::string> {
    int index = 1;
    for (const auto &value : values) {
        int rc = SQLITE_OK;
        if (const auto *i = std::get_if<std::int64_t>(&value)) {
            rc = sqlite3_bind_int64(raw, index, *i);
        } else if (const auto *d = std::get_if<double>(&value)) {
            rc = sqlite3_bind_double(raw, index, *d);
        } else if (const auto *s = std::get_if<std::string>(&value)) {
            rc = sqlite3_bind_text(raw, index, s->data(), static_cast<int>(s->size()), SQLITE_TRANSIENT);
        } else if (const auto *blob = std::get_if<Blob>(&value)) {
            // SQLite binds a null pointer as NULL, and an empty vector may have one.
            const void *bytes = blob->empty() ? static_cast<const void *>("") : blob->data();
            rc = sqlite3_bind_blob(raw, index, bytes, static_cast<int>(blob->size()), SQLITE_TRANSIENT);
        } else {
            rc = sqlite3_bind_null(raw, index);
        }
        if (rc != SQLITE_OK) {
            return std::unexpected(std::string(sqlite3_errmsg(db)));
        }
        ++index;
    }
    return {};
}

// Prepare `sql`, bind `values` and step to completion.
// Returns the SQLite error message on failure.
inline auto run(sqlite3 *db, std::string_view sql, std::span<const RawValue> values = {})
    -> std::expected<void, std::string> {
    sqlite3_stmt *raw = nullptr;
    if (sqlite3_prepare_v2(db, sql.data(), static_cast<int>(sql.size()), &raw, nullptr) != SQLITE_OK) {
        return std::unexpected(std::string(sqlite3_errmsg(db)));
    }
    const StmtHandle stmt(raw);
    if (auto bound = bind_all(db, raw, values); !bound) {
        return bound;
    }
    int rc = SQLITE_ROW;
    while (rc == SQLITE_ROW) {
        rc = sqlite3_step(raw);
    }
    if (rc != SQLITE_DONE) {
        return std::unexpected(std::string(sqlite3_errmsg(db)));
    }
    return {};
}

// ---- Dump ------------------------------------------------------------------------------

// One cell: SQLite storage class plus its exact value. Integers and reals are kept as their
// canonical decimal text (std::to_chars shortest form round-trips, so it is exact), text and
// blobs as their raw bytes. Comparing the storage class catches a value stored as the wrong
// class - within what column affinity allows: an INTEGER column, say, converts '1' to 1
// before storing it, so that pair is indistinguishable here.
struct Cell {
    int type = SQLITE_NULL;
    std::string bytes;
    // The order only puts two result sets into one sequence; it is not SQL's order of values.
    auto operator<=>(const Cell &) const = default;
};

using Rows = std::vector<std::vector<Cell>>;

struct TableDump {
    std::string name;
    std::vector<std::string> columns;
    Rows rows;
};

using Dump = std::vector<TableDump>;

inline auto quote_identifier(std::string_view name) -> std::string {
    std::string out = "\"";
    for (const char c : name) {
        if (c == '"') {
            out += '"';
        }
        out += c;
    }
    out += '"';
    return out;
}

inline auto integer_cell(std::int64_t value) -> Cell {
    return {.type = SQLITE_INTEGER, .bytes = std::to_string(value)};
}

inline auto real_cell(double value) -> Cell {
    std::array<char, 32> buf{};
    const auto res = std::to_chars(buf.data(), buf.data() + buf.size(), value);
    return {.type = SQLITE_FLOAT, .bytes = std::string(buf.data(), res.ptr)};
}

// Read a whole query result as rows of Cells. Returns the SQLite error message on failure.
inline auto query_rows(sqlite3 *db, std::string_view sql, std::span<const RawValue> values = {})
    -> std::expected<Rows, std::string> {
    sqlite3_stmt *raw = nullptr;
    if (sqlite3_prepare_v2(db, sql.data(), static_cast<int>(sql.size()), &raw, nullptr) != SQLITE_OK) {
        return std::unexpected(std::string(sqlite3_errmsg(db)));
    }
    const StmtHandle stmt(raw);
    if (auto bound = bind_all(db, raw, values); !bound) {
        return std::unexpected(std::move(bound.error()));
    }
    Rows rows;
    int rc = SQLITE_OK;
    while ((rc = sqlite3_step(raw)) == SQLITE_ROW) {
        const int ncol = sqlite3_column_count(raw);
        std::vector<Cell> row;
        row.reserve(static_cast<std::size_t>(ncol));
        for (int c = 0; c < ncol; ++c) {
            Cell cell{.type = sqlite3_column_type(raw, c), .bytes = {}};
            if (cell.type == SQLITE_INTEGER) {
                cell = integer_cell(sqlite3_column_int64(raw, c));
            } else if (cell.type == SQLITE_FLOAT) {
                cell = real_cell(sqlite3_column_double(raw, c));
            } else if (cell.type == SQLITE_TEXT || cell.type == SQLITE_BLOB) {
                const auto *p = static_cast<const char *>(cell.type == SQLITE_TEXT
                                                              ? static_cast<const void *>(sqlite3_column_text(raw, c))
                                                              : sqlite3_column_blob(raw, c));
                const int n = sqlite3_column_bytes(raw, c);
                if (p != nullptr && n > 0) {
                    cell.bytes.assign(p, static_cast<std::size_t>(n));
                }
            }
            row.push_back(std::move(cell));
        }
        rows.push_back(std::move(row));
    }
    if (rc != SQLITE_DONE) {
        return std::unexpected(std::string(sqlite3_errmsg(db)));
    }
    return rows;
}

inline auto render_cell(const Cell &cell) -> std::string {
    static constexpr std::string_view HEX = "0123456789abcdef";
    switch (cell.type) {
    case SQLITE_NULL:
        return "NULL";
    case SQLITE_INTEGER:
        return cell.bytes;
    case SQLITE_FLOAT: {
        std::string out = "real:";
        out += cell.bytes;
        return out;
    }
    case SQLITE_BLOB: {
        std::string out = "x'";
        for (const char c : cell.bytes) {
            out += HEX[(static_cast<unsigned char>(c) >> 4U) & 0xFU];
            out += HEX[static_cast<unsigned char>(c) & 0xFU];
        }
        out += '\'';
        return out;
    }
    default: { // TEXT: printable ASCII verbatim, everything else \xHH, so a dump is one line per row
        std::string out = "'";
        for (const char c : cell.bytes) {
            const auto u = static_cast<unsigned char>(c);
            if (u < 0x20 || u >= 0x7f || c == '\\' || c == '\'') {
                out += "\\x";
                out += HEX[(u >> 4U) & 0xFU];
                out += HEX[u & 0xFU];
            } else {
                out += c;
            }
        }
        out += '\'';
        return out;
    }
    }
}

inline auto to_cell(const RawValue &value) -> Cell {
    if (const auto *i = std::get_if<std::int64_t>(&value)) {
        return integer_cell(*i);
    }
    if (const auto *d = std::get_if<double>(&value)) {
        return real_cell(*d);
    }
    if (const auto *s = std::get_if<std::string>(&value)) {
        return {.type = SQLITE_TEXT, .bytes = *s};
    }
    if (const auto *blob = std::get_if<Blob>(&value)) {
        return {.type = SQLITE_BLOB, .bytes = std::string(blob->begin(), blob->end())};
    }
    return {};
}

inline auto render_value(const RawValue &value) -> std::string { return render_cell(to_cell(value)); }

inline auto render_row(const TableDump &table, const std::vector<Cell> &row) -> std::string {
    std::string out = "(";
    for (std::size_t c = 0; c < row.size(); ++c) {
        if (c > 0) {
            out += ", ";
        }
        out += c < table.columns.size() ? table.columns[c] : std::string("?");
        out += '=';
        out += render_cell(row[c]);
    }
    out += ')';
    return out;
}

inline auto render(const Dump &dump) -> std::string {
    std::string out;
    for (const auto &table : dump) {
        out += "  table ";
        out += table.name;
        out += " (";
        out += std::to_string(table.rows.size());
        out += " rows)\n";
        for (const auto &row : table.rows) {
            out += "    ";
            out += render_row(table, row);
            out += '\n';
        }
    }
    return out;
}

[[noreturn]] inline void fuzz_fail(std::string_view what, sqlite3 *a, sqlite3 *b, std::string_view detail = {});

// Every user table of `db`, each ordered by its primary key (rowid when it has none).
inline auto dump(sqlite3 *db) -> Dump {
    Dump out;
    const auto tables =
        query_rows(db, "SELECT name FROM sqlite_master WHERE type = 'table' AND name NOT LIKE 'sqlite\\_%' ESCAPE '\\' "
                       "ORDER BY name");
    if (!tables) {
        fuzz_fail("dump: cannot list tables", nullptr, nullptr, sqlite3_errmsg(db));
    }
    for (const auto &t : *tables) {
        TableDump table{.name = t[0].bytes, .columns = {}, .rows = {}};
        const std::array<RawValue, 1> arg{table.name};
        const auto cols = query_rows(db, "SELECT name, pk FROM pragma_table_info(?) ORDER BY cid", arg);
        if (!cols) {
            fuzz_fail("dump: cannot read table_info", nullptr, nullptr, table.name);
        }
        std::vector<std::pair<std::int64_t, int>> pk_order; // (pk position, column index)
        for (const auto &c : *cols) {
            const auto pk = std::stoll(c[1].bytes);
            if (pk > 0) {
                pk_order.emplace_back(pk, static_cast<int>(table.columns.size()));
            }
            table.columns.push_back(c[0].bytes);
        }
        std::ranges::sort(pk_order);
        std::string order_by;
        for (const auto &[pos, idx] : pk_order) {
            order_by += order_by.empty() ? "" : ", ";
            order_by += quote_identifier(table.columns[static_cast<std::size_t>(idx)]);
        }
        std::string sql = "SELECT * FROM ";
        sql += quote_identifier(table.name);
        sql += " ORDER BY ";
        sql += order_by.empty() ? std::string_view("rowid") : std::string_view(order_by);
        auto rows = query_rows(db, sql);
        if (!rows) {
            fuzz_fail("dump: cannot read rows", nullptr, nullptr, table.name);
        }
        table.rows = std::move(*rows);
        out.push_back(std::move(table));
    }
    return out;
}

// Cell equality used by first_difference: exact by default.
struct ExactCells {
    auto operator()(std::string_view /*column*/, const Cell &a, const Cell &b) const -> bool { return a == b; }
};

// First difference between two dumps (table set, column names, row count, then each cell
// through `eq(column, cell_a, cell_b)`), described in one line; nullopt when they agree.
template <typename CellEq = ExactCells>
auto first_difference(const Dump &a, const Dump &b, CellEq eq = {}) -> std::optional<std::string> {
    if (a.size() != b.size()) {
        return "different number of tables";
    }
    for (std::size_t t = 0; t < a.size(); ++t) {
        const auto &ta = a[t];
        const auto &tb = b[t];
        std::string out = "table ";
        out += ta.name;
        if (ta.name != tb.name || ta.columns != tb.columns) {
            out += ": different name or columns than ";
            out += tb.name;
            return out;
        }
        if (ta.rows.size() != tb.rows.size()) {
            out += ": ";
            out += std::to_string(ta.rows.size());
            out += " rows in A, ";
            out += std::to_string(tb.rows.size());
            out += " in B";
            return out;
        }
        for (std::size_t r = 0; r < ta.rows.size(); ++r) {
            for (std::size_t c = 0; c < ta.columns.size(); ++c) {
                if (!eq(ta.columns[c], ta.rows[r][c], tb.rows[r][c])) {
                    out += " row ";
                    out += std::to_string(r);
                    out += " column ";
                    out += ta.columns[c];
                    out += ": A=";
                    out += render_cell(ta.rows[r][c]);
                    out += " B=";
                    out += render_cell(tb.rows[r][c]);
                    out += "\n    A row: ";
                    out += render_row(ta, ta.rows[r]);
                    out += "\n    B row: ";
                    out += render_row(tb, tb.rows[r]);
                    return out;
                }
            }
        }
    }
    return std::nullopt;
}

// ---- Failure ---------------------------------------------------------------------------

inline auto write_stderr(std::string_view text) -> void { (void)std::fwrite(text.data(), 1, text.size(), stderr); }

// Print why the oracle failed and the dump of both databases (either may be null), then abort.
[[noreturn]] inline void fuzz_fail(std::string_view what, sqlite3 *a, sqlite3 *b, std::string_view detail) {
    std::string out = "\n==== fuzz oracle mismatch: ";
    out += what;
    out += " ====\n";
    if (!detail.empty()) {
        out += detail;
        out += '\n';
    }
    write_stderr(out);
    // Dump only after the reason is out: dump() can itself call fuzz_fail on a broken handle,
    // always with null handles, so that inner call prints its reason and aborts without looping.
    if (a != nullptr) {
        write_stderr("-- DB A (Storm):\n");
        write_stderr(render(dump(a)));
    }
    if (b != nullptr) {
        write_stderr("-- DB B (raw SQL twin):\n");
        write_stderr(render(dump(b)));
    }
    (void)std::fflush(stderr);
    std::abort();
}

// ---- Setup -------------------------------------------------------------------------------

// Run one setup statement that must succeed.
inline auto must_run(sqlite3 *db, std::string_view sql, std::span<const RawValue> values = {}) -> void {
    if (auto r = run(db, sql, values); !r) {
        std::string detail(sql);
        detail += '\n';
        detail += r.error();
        fuzz_fail("setup statement failed", nullptr, nullptr, detail);
    }
}

// A fresh in-memory DB A holding the table of each model. The thread's DefaultConnection owns the handle.
template <typename... Models> auto open_storm_db() -> sqlite3 * {
    if (auto set = storm::db::DefaultConnection<>::set(":memory:"); !set) {
        fuzz_fail("cannot open DB A", nullptr, nullptr, set.error().message());
    }
    const auto conn = storm::db::DefaultConnection<>::get();
    const auto must_create = [](const auto &created) {
        if (!created) {
            fuzz_fail("CREATE TABLE failed", nullptr, nullptr, created.error().message());
        }
    };
    (must_create(storm::orm::schema::SchemaStatement<Models>::create_table_if_not_exists(conn)), ...);
    return conn->get();
}

// ---- Twin database ---------------------------------------------------------------------

// A fresh in-memory database holding DB A's schema, copied statement by statement from
// A's sqlite_master (internal sqlite_* objects and auto-indexes, whose sql is NULL, skipped).
inline auto open_twin(sqlite3 *a) -> DbHandle {
    sqlite3 *raw = nullptr;
    if (sqlite3_open(":memory:", &raw) != SQLITE_OK) {
        sqlite3_close(raw);
        fuzz_fail("cannot open DB B", a, nullptr);
    }
    DbHandle b(raw);
    const auto ddl =
        query_rows(a, "SELECT sql FROM sqlite_master WHERE sql IS NOT NULL AND name NOT LIKE 'sqlite\\_%' ESCAPE '\\' "
                      "ORDER BY rowid");
    if (!ddl || ddl->empty()) {
        fuzz_fail("DB A has no schema to copy", a, nullptr);
    }
    for (const auto &row : *ddl) {
        if (auto r = run(b.get(), row[0].bytes); !r) {
            std::string detail = row[0].bytes;
            detail += '\n';
            detail += r.error();
            fuzz_fail("cannot replay DB A's DDL on DB B", a, b.get(), detail);
        }
    }
    return b;
}

// ---- Error agreement and rows affected --------------------------------------------------

// Storm failing while the raw SQL succeeds (or the reverse) is a finding; both failing is fine.
inline auto check_agreement(std::string_view op, bool storm_ok, std::string_view storm_error,
                            const std::expected<void, std::string> &raw, sqlite3 *a, sqlite3 *b) -> void {
    if (storm_ok == raw.has_value()) {
        return;
    }
    std::string detail = "Storm: ";
    detail += storm_ok ? std::string_view("ok") : storm_error;
    detail += "\nraw SQL: ";
    detail += raw ? std::string_view("ok") : std::string_view(raw.error());
    std::string what(op);
    what += ": Storm and the raw SQL disagree on success";
    fuzz_fail(what, a, b, detail);
}

// The checks of one write: `storm` is what Storm returned for it on A, `raw` its twin's result on B.
template <typename Result>
auto check_write(std::string_view op, const Result &storm, const std::expected<void, std::string> &raw, sqlite3 *a,
                 sqlite3 *b) -> void {
    if (sqlite3_get_autocommit(a) == 0) {
        fuzz_fail("Storm left a transaction open", a, b, op);
    }
    check_agreement(op, storm.has_value(), storm ? std::string() : std::string(storm.error().message()), raw, a, b);
    if (auto diff = first_difference(dump(a), dump(b))) {
        std::string what(op);
        what += ": DB A and DB B differ";
        fuzz_fail(what, a, b, *diff);
    }
}

// ---- Rows returned by a SELECT --------------------------------------------------------------

// The rows both sides returned.
struct Selected {
    Rows storm;
    Rows raw;
};

// Storm's rows against the hand-written SELECT's, cell by cell. Both must already be in one
// order: SQL promises none without ORDER BY, so the caller sorts Storm's rows by primary key and
// writes ORDER BY into the twin.
inline auto check_rows(std::string_view op, std::vector<std::string> columns, Selected rows, sqlite3 *a, sqlite3 *b)
    -> void {
    for (const auto &row : std::array{std::span(rows.storm), std::span(rows.raw)} | std::views::join) {
        if (row.size() != columns.size()) {
            fuzz_fail("a result row does not have the expected number of columns", a, b, op);
        }
    }
    const Dump result_a{{.name = "result", .columns = columns, .rows = std::move(rows.storm)}};
    const Dump result_b{{.name = "result", .columns = std::move(columns), .rows = std::move(rows.raw)}};
    if (auto diff = first_difference(result_a, result_b)) {
        std::string detail = std::move(*diff);
        detail += "\n-- rows Storm returned:\n";
        detail += render(result_a);
        detail += "-- rows the raw SQL returned:\n";
        detail += render(result_b);
        std::string what(op);
        what += ": Storm and the raw SQL returned different rows";
        fuzz_fail(what, a, b, detail);
    }
}

// What one side returned for a SELECT: its rows, or its error message.
using Returned = std::expected<Rows, std::string>;

struct Outcome {
    Returned storm;
    Returned raw;
};

// Both sides must return the same rows (see check_rows) or fail with the same message.
inline auto check_returned(std::string_view op, std::vector<std::string> columns, Outcome outcome, sqlite3 *a,
                           sqlite3 *b) -> void {
    auto &[storm, raw] = outcome;
    check_agreement(op, storm.has_value(), storm ? std::string() : storm.error(),
                    raw ? std::expected<void, std::string>{} : std::unexpected(raw.error()), a, b);
    if (storm) {
        check_rows(op, std::move(columns), {.storm = std::move(*storm), .raw = std::move(*raw)}, a, b);
    } else if (storm.error() != raw.error()) {
        std::string detail = "Storm: ";
        detail += storm.error();
        detail += "\nraw SQL: ";
        detail += raw.error();
        std::string what(op);
        what += ": Storm and the raw SQL failed with different errors";
        fuzz_fail(what, a, b, detail);
    }
}

// A hand-written SELECT and the values bound to it, to name the query in a report.
inline auto describe(std::string_view sql, std::span<const RawValue> binds) -> std::string {
    std::string out(sql);
    out += " -- binds:";
    for (const auto &value : binds) {
        out += ' ';
        out += render_value(value);
    }
    return out;
}

// ---- WHERE: the Storm expression and its SQL, built side by side ------------------------------

struct Where {
    storm::orm::where::Expr expr;
    std::string sql;
    std::vector<RawValue> binds;
};

inline constexpr int EQUALITIES = 3;  // how many `op`s equality() takes: ==, !=, IN
inline constexpr int BETWEEN = 7;     // the last `op` comparison() takes
inline constexpr int COMPARISONS = 8; // how many there are
inline constexpr int NULL_TESTS = 4;  // how many `op`s null_test() takes

// The value the twin binds for an operand of a Storm expression or a member of a model.
template <typename V> auto to_raw(const V &value) -> RawValue {
    if constexpr (std::integral<V>) {
        return static_cast<std::int64_t>(value);
    } else if constexpr (requires { value.has_value(); }) { // std::optional
        return value ? to_raw(*value) : RawValue{};
    } else {
        return value;
    }
}

// `col` followed by `tail`, the twin's text of one comparison.
inline auto column_sql(std::string_view col, std::string_view tail) -> std::string {
    std::string out(col);
    out += tail;
    return out;
}

// The comparisons every column type has, chosen by `op`: ==, !=, IN (x, y).
template <typename F, typename V>
auto equality(const F &field, std::string_view col, int op, const V &x, const V &y) -> Where {
    switch (op) {
    case 0:
        return {field == x, column_sql(col, " = ?"), {to_raw(x)}};
    case 1:
        return {field != x, column_sql(col, " != ?"), {to_raw(x)}};
    default:
        return {field.in(x, y), column_sql(col, " IN (?, ?)"), {to_raw(x), to_raw(y)}};
    }
}

// Those of equality(), then the ones an ordered column adds: <, <=, >, >=, BETWEEN x AND y.
template <typename F, typename V>
auto comparison(const F &field, std::string_view col, int op, const V &x, const V &y) -> Where {
    switch (op) {
    case EQUALITIES:
        return {field < x, column_sql(col, " < ?"), {to_raw(x)}};
    case EQUALITIES + 1:
        return {field <= x, column_sql(col, " <= ?"), {to_raw(x)}};
    case EQUALITIES + 2:
        return {field > x, column_sql(col, " > ?"), {to_raw(x)}};
    case EQUALITIES + 3:
        return {field >= x, column_sql(col, " >= ?"), {to_raw(x)}};
    case BETWEEN:
        return {field.between(x, y), column_sql(col, " BETWEEN ? AND ?"), {to_raw(x), to_raw(y)}};
    default:
        return equality(field, col, op, x, y);
    }
}

// The NULL tests of a std::optional column, in both spellings.
template <typename F> auto null_test(const F &field, std::string_view col, int op) -> Where {
    switch (op) {
    case 0:
        return {field.is_null(), column_sql(col, " IS NULL"), {}};
    case 1:
        return {field.is_not_null(), column_sql(col, " IS NOT NULL"), {}};
    case 2:
        return {field == std::nullopt, column_sql(col, " IS NULL"), {}};
    default:
        return {field != std::nullopt, column_sql(col, " IS NOT NULL"), {}};
    }
}

// The comparisons of a std::optional column, then its NULL tests.
inline constexpr int NULLABLE_COMPARISONS = COMPARISONS + NULL_TESTS;

template <typename F, typename V>
auto nullable_comparison(const F &field, std::string_view col, int op, const V &x, const V &y) -> Where {
    return op < COMPARISONS ? comparison(field, col, op, x, y) : null_test(field, col, op - COMPARISONS);
}

// `left AND right` / `left OR right`: Storm's tree from && / ||, the twin's text with both
// sides parenthesised, the binds in text order (Storm binds the left subtree first).
inline auto combine(Where left, Where right, bool is_and) -> Where {
    std::string sql = "(";
    sql += left.sql;
    sql += is_and ? ") AND (" : ") OR (";
    sql += right.sql;
    sql += ')';
    std::vector<RawValue> binds = std::move(left.binds);
    binds.insert(binds.end(), right.binds.begin(), right.binds.end());
    auto expr = is_and ? (left.expr && right.expr) : (left.expr || right.expr);
    return Where{std::move(expr), std::move(sql), std::move(binds)};
}

// Three terms nested either way - `(t1 op t2) op t3` or `t1 op (t2 op t3)` - so Storm emitting a
// nested AND/OR without its parentheses changes which rows match (AND binds tighter than OR).
// The low three bits of `shape` choose both operators and the side of the nested pair.
inline auto nest(Where first, Where second, Where third, unsigned shape) -> Where {
    const bool outer = (shape & 1U) != 0;     // the operator at the top of the tree
    const bool inner = (shape & 2U) != 0;     // the operator of the nested pair
    const bool nest_left = (shape & 4U) != 0; // nest on the left, else on the right
    if (nest_left) {
        return combine(combine(std::move(first), std::move(second), inner), std::move(third), outer);
    }
    return combine(std::move(first), combine(std::move(second), std::move(third), inner), outer);
}

// ---- auto_update timestamps --------------------------------------------------------------
//
// Storm stamps an auto_update column with now() at bind time, so the raw twin cannot write
// the same value. Instead the twin writes NOW_SENTINEL into that column, and the comparison
// accepts on A any timestamp between the clock read just before and just after the Storm
// call - where B holds the sentinel. Every other cell, including that column on
// rows the twin did not stamp (a caller-supplied value, an untouched row), stays exact.

inline constexpr std::string_view NOW_SENTINEL = "<now>";

// "YYYY-MM-DD HH:MM:SS" of `epoch_seconds`, by SQLite's own datetime() - the same text
// Storm stores for a system_clock::time_point.
inline auto sqlite_datetime(sqlite3 *db, std::int64_t epoch_seconds) -> std::string {
    const std::array<RawValue, 1> arg{epoch_seconds};
    const auto rows = query_rows(db, "SELECT datetime(?, 'unixepoch')", arg);
    if (!rows || rows->empty() || (*rows)[0][0].type != SQLITE_TEXT) {
        fuzz_fail("datetime() failed", nullptr, nullptr, sqlite3_errmsg(db));
    }
    return (*rows)[0][0].bytes;
}

inline auto epoch_seconds(std::chrono::system_clock::time_point tp) -> std::int64_t {
    return std::chrono::floor<std::chrono::seconds>(tp).time_since_epoch().count();
}

struct NowWindow {
    std::string column; // the auto_update column the window applies to
    std::string lo;     // datetime() of the clock read before the Storm call
    std::string hi;     // datetime() of the clock read after it (system_clock is not monotonic:
                        // it may be EARLIER than lo, so the window is [min, max] of the two)
    // The operation reads the clock once (one statement, one bind-time now()), so every
    // stamped cell must hold the SAME value, not merely one inside the window.
    bool one_clock_read = false;
    mutable std::optional<std::string> stamped{};

    auto operator()(std::string_view col, const Cell &a, const Cell &b) const -> bool {
        if (col != column || b.type != SQLITE_TEXT || b.bytes != NOW_SENTINEL) {
            return a == b;
        }
        // Same fixed-width text for both bounds and the value, so text order is time order.
        const auto &[first, last] = std::minmax(lo, hi);
        if (a.type != SQLITE_TEXT || a.bytes.size() != first.size() || a.bytes < first || a.bytes > last) {
            return false;
        }
        if (one_clock_read) {
            if (stamped && *stamped != a.bytes) {
                return false;
            }
            stamped = a.bytes;
        }
        return true;
    }
};

// ---- Statement shape -------------------------------------------------------------------
//
// Records the text of every statement DB A runs (sqlite3_trace_v2), so a harness can check
// the SQL Storm actually executed - not a separately built to_sql() string.
class StatementLog {
  public:
    explicit StatementLog(sqlite3 *db) : db_(db) {
        sqlite3_trace_v2(db_, SQLITE_TRACE_STMT, &StatementLog::on_statement, this);
    }
    ~StatementLog() { sqlite3_trace_v2(db_, 0, nullptr, nullptr); }
    StatementLog(const StatementLog &) = delete;
    auto operator=(const StatementLog &) -> StatementLog & = delete;
    StatementLog(StatementLog &&) = delete;
    auto operator=(StatementLog &&) -> StatementLog & = delete;

    [[nodiscard]] auto statements() const noexcept -> const std::vector<std::string> & { return statements_; }

  private:
    static auto on_statement(unsigned /*type*/, void *self, void *stmt, void * /*text*/) -> int {
        const char *sql = sqlite3_sql(static_cast<sqlite3_stmt *>(stmt));
        static_cast<StatementLog *>(self)->statements_.emplace_back(sql != nullptr ? sql : "");
        return 0;
    }

    sqlite3 *db_;
    std::vector<std::string> statements_;
};

// The columns assigned by the SET list of an UPDATE statement, in order: every `"identifier"`
// directly followed by `=` (spaces allowed) between " SET " and " WHERE " (or the end). Storm
// binds every value, so that segment holds no user data. nullopt when the statement has no
// " SET " or no assignment parses out of it - so a change in Storm's spacing or quoting makes
// the check fail loudly instead of passing with nothing compared.
inline auto update_set_columns(std::string_view sql) -> std::optional<std::vector<std::string>> {
    const std::size_t set = sql.find(" SET ");
    if (set == std::string_view::npos) {
        return std::nullopt;
    }
    const std::size_t from = set + 5;
    const std::string_view segment = sql.substr(from, sql.find(" WHERE ", from) - from);
    std::vector<std::string> columns;
    for (std::size_t i = 0; i < segment.size(); ++i) {
        if (segment[i] != '"') {
            continue;
        }
        const std::size_t close = segment.find('"', i + 1);
        if (close == std::string_view::npos) {
            break;
        }
        std::size_t next = close + 1;
        while (next < segment.size() && segment[next] == ' ') {
            ++next;
        }
        if (next < segment.size() && segment[next] == '=') {
            columns.emplace_back(segment.substr(i + 1, close - i - 1));
        }
        i = close;
    }
    if (columns.empty()) {
        return std::nullopt;
    }
    return columns;
}

// Every UPDATE statement in `log` must assign exactly `expected`, each column once (order free).
// An extra column (a primary key, a relation, a stray auto_update tail entry), a missing one or
// a duplicate fails - SQLite would silently keep the rightmost of two assignments to one column,
// PostgreSQL rejects the statement, so a duplicate is a bug even when SQLite's rows look right.
// With `require_statement`, at least one UPDATE must have run at all.
inline auto check_update_set_columns(std::string_view op, const StatementLog &log, std::vector<std::string> expected,
                                     bool require_statement, sqlite3 *a, sqlite3 *b) -> void {
    std::ranges::sort(expected);
    std::string what(op);
    bool saw_update = false;
    for (const auto &sql : log.statements()) {
        if (!sql.starts_with("UPDATE ")) {
            continue;
        }
        saw_update = true;
        auto columns = update_set_columns(sql);
        if (!columns) {
            what += ": no SET column parses out of Storm's UPDATE (did the SQL spelling change?)";
            fuzz_fail(what, a, b, sql);
        }
        std::ranges::sort(*columns);
        if (*columns != expected) {
            std::string detail = sql;
            detail += "\n  expected SET columns:";
            for (const auto &column : expected) {
                detail += ' ';
                detail += column;
            }
            what += ": the UPDATE's SET list is not exactly the expected columns, each once";
            fuzz_fail(what, a, b, detail);
        }
    }
    if (require_statement && !saw_update) {
        what += ": Storm reported success but ran no UPDATE";
        fuzz_fail(what, a, b);
    }
}

// An update<>() / erase() with no where() must fail with Storm's own refusal (not just any error),
// run no statement at all and leave DB A as seeded.
inline auto check_refused(std::string_view op, const std::expected<void, std::string> &storm, const StatementLog &log,
                          const Dump &seeded, sqlite3 *a, sqlite3 *b) -> void {
    std::string what(op);
    if (storm || !storm.error().contains("requires a WHERE clause")) {
        what += " without where() was not refused";
        fuzz_fail(what, a, b, storm ? std::string_view("Storm: ok") : std::string_view(storm.error()));
    }
    if (!log.statements().empty()) {
        what += " was refused but still ran a statement";
        fuzz_fail(what, a, b, log.statements().front());
    }
    if (auto diff = first_difference(seeded, dump(a))) {
        what += " was refused but still changed DB A";
        fuzz_fail(what, a, b, *diff);
    }
}

} // namespace fuzz_oracle

// NOLINTEND(modernize-use-trailing-return-type,cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)
