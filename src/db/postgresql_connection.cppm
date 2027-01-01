module;

#include <libpq-fe.h>
#include <poll.h> // Issue #887: POSIX poll() for is_open()'s zero-timeout socket check

export module storm_db_postgresql_connection;

import std;
import storm_db_concept;
import storm_db_postgresql_error;
import storm_db_postgresql_statement;

export namespace storm::db::postgresql {

    // Custom deleter for PGconn
    struct PGconnDeleter {
        auto operator()(PGconn* conn) const noexcept -> void {
            if (conn != nullptr) {
                PQfinish(conn);
            }
        }
    };

    // Issue #787: compile-time API policy for the libpq calls a test may need to fail
    // or fake (mirrors sqlite's RealApi, #760). Every member is a static forwarder, so
    // BasicConnection<RealApi>/BasicStatement<RealApi> compile to the same direct PQ*
    // calls as before (no virtual, no std::function). Calls that cannot meaningfully
    // fail on a live handle (PQresultStatus, PQtransactionStatus, PQntuples, PQclear, PQfinish) and the
    // per-column reads (PQgetvalue, PQgetlength, PQgetisnull) stay direct.
    // The per-execute member is `template <typename = void>` on purpose: a non-template
    // function defined in a named module is not inlined into importing TUs even with
    // always_inline (#760 review).
    struct RealApi {
        [[nodiscard]] static auto connectdb(const char* conninfo) noexcept -> PGconn* {
            return PQconnectdb(conninfo);
        }
        static auto status(const PGconn* conn) noexcept -> ConnStatusType {
            return PQstatus(conn);
        }
        static auto error_message(const PGconn* conn) noexcept -> const char* {
            return PQerrorMessage(conn);
        }
        // Issue #887: is_open()'s dead-peer check (socket readable -> consume -> status).
        static auto socket(const PGconn* conn) noexcept -> int {
            return PQsocket(conn);
        }
        static auto consume_input(PGconn* conn) noexcept -> int {
            return PQconsumeInput(conn);
        }
        // Zero-timeout poll: true when the socket has data, EOF or an error pending.
        static auto poll_readable(int fd) noexcept -> bool {
            pollfd pfd{.fd = fd, .events = POLLIN, .revents = 0};
            return ::poll(&pfd, 1, 0) > 0;
        }
        [[nodiscard]] static auto prepare(PGconn* conn, const char* stmt_name, const char* query) noexcept
                -> PGresult* {
            return PQprepare(conn, stmt_name, query, 0, nullptr);
        }
        [[nodiscard]] static auto exec(PGconn* conn, const char* query) noexcept -> PGresult* {
            return PQexec(conn, query);
        }
        template <typename = void>
        [[nodiscard]] __attribute__((always_inline)) static auto exec_prepared(
                PGconn*            conn,
                const char*        stmt_name,
                int                n_params,
                const char* const* values,
                const int*         lengths,
                const int*         formats,
                int                result_format
        ) noexcept -> PGresult* {
            return PQexecPrepared(conn, stmt_name, n_params, values, lengths, formats, result_format);
        }
    };

    template <typename Api>
        requires storm::db::NothrowMovable<storm::db::StatementCacheState<BasicStatement<Api>>>
    class BasicConnection {
        using PGconnPtr = std::unique_ptr<PGconn, PGconnDeleter>;

        // Cache size constants
        static constexpr std::size_t STMT_CACHE_RESERVE = 32;
        // Issue #887: upper bound on is_open()'s poll/PQconsumeInput rounds.
        static constexpr int MAX_INPUT_DRAINS = 4;

      public:
        using Error     = postgresql::Error;
        using Statement = BasicStatement<Api>;

        // Dialect traits
        static constexpr bool supports_limit_all = true;
        static constexpr bool supports_returning = true;
        static constexpr bool uses_pg_dialect    = true;

        // Issue #273: per-Connection cache configuration (capacity 0 = unbounded).
        using Config = storm::db::StatementCacheConfig;

        // Factory method with error handling
        [[nodiscard]] static auto open(std::string_view conninfo, Config config = {})
                -> std::expected<BasicConnection, Error> {
            const std::string conninfo_str(conninfo); // Ensure null-termination
            PGconn*           raw_conn = Api::connectdb(conninfo_str.c_str());

            if (raw_conn == nullptr) {
                return std::unexpected(Error{-1, "Failed to allocate PGconn"});
            }

            if (Api::status(raw_conn) != CONNECTION_OK) {
                const auto        status = static_cast<int>(Api::status(raw_conn));
                const std::string msg    = Api::error_message(raw_conn);
                PQfinish(raw_conn);
                return std::unexpected(Error{status, msg});
            }

            return BasicConnection{PGconnPtr{raw_conn}, config};
        }

        // Destructor - unique_ptr handles cleanup via PGconnDeleter
        ~BasicConnection() = default;

        // Move semantics. cache_mutex_ is a MovableSharedMutex (Issue #271) so
        // these can stay defaulted: a moved Connection gets a fresh mutex.
        BasicConnection(BasicConnection&&) noexcept                    = default;
        auto operator=(BasicConnection&&) noexcept -> BasicConnection& = default;

        // Delete copy operations
        BasicConnection(const BasicConnection&)                    = delete;
        auto operator=(const BasicConnection&) -> BasicConnection& = delete;

        // Connection state. Issue #887: a PGconn the server dropped keeps its non-null
        // handle and keeps reporting CONNECTION_OK until libpq reads the peer's EOF, so
        // neither the pointer nor PQstatus alone can tell. A zero-timeout poll() asks
        // the kernel whether the idle socket has anything pending (a server close leaves
        // the FATAL message, then EOF); if so PQconsumeInput reads it, and on EOF libpq
        // sets CONNECTION_BAD. No query is sent, so this is not a round trip. The drain
        // is bounded: a terminated backend needs two reads (message, then EOF), and a
        // stream of NOTIFYs must not hold the caller. A silent network loss (no FIN/RST)
        // stays undetected here — that needs TCP keepalives in the conninfo.
        // POSIX-only (<poll.h>), like the rest of this backend's build. A poll() error,
        // EINTR included, counts as "nothing pending": a failed probe must never report
        // a healthy connection dead — the next query surfaces a real fault anyway.
        // Logically const: the only state it changes is libpq's input buffer and status.
        // The pool's validate_on_checkout relies on this. The internal guards below test
        // only the handle: they sit on the prepare_cached hot path, and on a dead handle
        // libpq's own exec/prepare error is more precise than "Connection not open".
        [[nodiscard]] auto is_open() const noexcept -> bool {
            if (!conn_) {
                return false;
            }
            PGconn*   raw = conn_.get();
            const int fd  = Api::socket(raw);
            if (fd < 0) {
                return false;
            }
            for (int i = 0; i < MAX_INPUT_DRAINS && Api::status(raw) == CONNECTION_OK && Api::poll_readable(fd); ++i) {
                if (Api::consume_input(raw) == 0) {
                    break;
                }
            }
            return Api::status(raw) == CONNECTION_OK;
        }

        // Prepare a statement - translates ? placeholders to $1, $2, ...
        [[nodiscard]] auto prepare(std::string_view sql) -> std::expected<Statement, Error> {
            auto stmt_name = prepare_pg_statement(sql);
            if (!stmt_name) {
                return std::unexpected(stmt_name.error());
            }
            return Statement{conn_.get(), std::move(*stmt_name)};
        }

        // Prepare with caching - reuses prepared statements for identical SQL.
        // Lock discipline lives in storm_db_concept's cache_* helpers (Issue #271,
        // shared with the SQLite backend); only the backend-specific prepare step
        // (prepare_pg_statement + set_original_sql) differs. On a miss the lock is
        // dropped before PQprepare so the expensive syscall runs uncontended.
        // LIFETIME: the returned Statement* is a non-owning view valid only until the
        // next prepare_cached() on this Connection — at capacity that call may evict
        // the entry it points to (#728). Finish with it before preparing another.
        [[nodiscard]] auto prepare_cached(std::string_view sql) -> std::expected<Statement*, Error> {
            if (!conn_) {
                return std::unexpected(Error{-1, "Connection not open"});
            }

            if (auto* hit = storm::db::cache_find_hit(cache_, sql)) [[likely]] {
                return hit;
            }

            auto stmt_name = prepare_pg_statement(sql);
            if (!stmt_name) {
                return std::unexpected(stmt_name.error());
            }
            auto new_stmt = std::make_unique<Statement>(conn_.get(), std::move(*stmt_name));
            new_stmt->set_original_sql(std::string(sql)); // Store original SQL for expanded_sql()
            return storm::db::cache_try_insert(cache_, sql, std::move(new_stmt));
        }

        // Clear the entire statement cache (useful for memory management or after
        // major schema changes). Callers must not retain `Statement*` obtained from
        // a prior prepare_cached() across this call — the entries are destroyed.
        auto clear_statement_cache() noexcept -> void {
            storm::db::cache_clear_all(cache_); // Issue #271
        }

        // Issue #215: drop cached entries whose SQL references the given table.
        // Ignores ASCII case (#882); word-boundary aware, so clearing "persons" does NOT touch
        // "person_addresses" or "persons_archive".
        auto clear_statement_cache(std::string_view table) -> void {
            storm::db::cache_clear_table(cache_, table); // Issue #271
        }

        [[nodiscard]] auto cached_statement_count() const noexcept -> std::size_t {
            return storm::db::cache_count(cache_); // Issue #271
        }

        // Issue #273: snapshot of hit/miss/eviction counters + current size.
        [[nodiscard]] auto cache_stats() const noexcept -> storm::db::CacheStats {
            return storm::db::cache_stats(cache_);
        }

        // Execute SQL directly (simple queries without parameters)
        [[nodiscard]] auto execute(std::string_view sql) -> std::expected<void, Error> {
            const std::string sql_str(sql); // Ensure null-termination
            return run_command(sql_str.c_str());
        }

        // Transaction control for the noexcept TransactionGuard (#742). execute() can throw
        // std::bad_alloc (it copies the SQL into a std::string); these pass a literal straight
        // to PQexec and allocate nothing on the C++ side.
        [[nodiscard]] auto begin_transaction() noexcept -> std::expected<void, Error> {
            return run_begin("BEGIN TRANSACTION");
        }
        // #1127: READ COMMITTED, the server default, takes a new snapshot for every statement.
        // REPEATABLE READ keeps the first one, and on a primary concurrent writes never make a
        // read-only transaction at that level fail with a serialization error (on a hot standby a
        // recovery conflict still can, 40001). Both modes end with the transaction.
        [[nodiscard]] auto begin_read_snapshot() noexcept -> std::expected<void, Error> {
            return run_begin("BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY");
        }
        [[nodiscard]] auto commit_transaction() noexcept -> std::expected<void, Error> {
            // #1075: PQexec("COMMIT") can return PGRES_COMMAND_OK for a transaction the server rolled
            // back (tag ROLLBACK): when a failed statement aborted it (INERROR), or when a raw COPY
            // FROM is still open (ACTIVE), because PQexec ends that COPY with an error first. So do
            // not send it; the transaction stays open until the caller's ROLLBACK, which
            // TransactionGuard sends. ACTIVE also refuses an open COPY TO, which could commit.
            // Reads libpq's local state, no round trip (PQTRANS_UNKNOWN without a connection).
            const PGTransactionStatusType state = PQtransactionStatus(conn_.get());
            if (state == PQTRANS_INERROR || state == PQTRANS_ACTIVE) {
                return std::unexpected(
                        Error{PGRES_FATAL_ERROR,
                              "COMMIT refused: a statement in the transaction failed or did not finish, roll it back"}
                );
            }
            // #1080: the transaction was ended behind the guard (a raw ROLLBACK or COMMIT). The server
            // answers this COMMIT with PGRES_COMMAND_OK and only a warning; SQLite returns an error.
            if (state == PQTRANS_IDLE) {
                return std::unexpected(Error{PGRES_FATAL_ERROR, "COMMIT refused: no transaction is active"});
            }
            return run_command("COMMIT");
        }
        [[nodiscard]] auto rollback_transaction() noexcept -> std::expected<void, Error> {
            return run_command("ROLLBACK");
        }

        // PoolableConnection (#1137). Judges by libpq's transaction state, not by the ROLLBACK's
        // result. Not reusable: a COPY or query still running (PQTRANS_ACTIVE), a lost or
        // moved-from connection (PQTRANS_UNKNOWN), a transaction the ROLLBACK did not end.
        [[nodiscard]] auto end_open_transaction() noexcept -> bool {
            txn_depth_                          = 0;
            const PGTransactionStatusType state = PQtransactionStatus(conn_.get());
            if (state == PQTRANS_INTRANS || state == PQTRANS_INERROR) {
                (void)rollback_transaction();
            }
            return PQtransactionStatus(conn_.get()) == PQTRANS_IDLE;
        }

        [[nodiscard]] auto get() const noexcept -> PGconn* {
            return conn_.get();
        }

        // Transaction-nesting state (#415). The public transaction guard calls
        // enter_transaction() after a successful BEGIN and leave_transaction()
        // after COMMIT/ROLLBACK; batch ops query in_transaction() and skip their
        // own inner BEGIN/COMMIT when an outer scope is already active (fixes #9).
        [[nodiscard]] constexpr auto in_transaction() const noexcept -> bool {
            return txn_depth_ > 0;
        }
        constexpr auto enter_transaction() noexcept -> void {
            ++txn_depth_;
        }
        constexpr auto leave_transaction() noexcept -> void {
            if (txn_depth_ > 0) {
                --txn_depth_;
            }
        }

      private:
        explicit BasicConnection(PGconnPtr conn_ptr, Config config) : conn_(std::move(conn_ptr)) {
            cache_.capacity = config.statement_cache_capacity; // Issue #273
            cache_.map.reserve(STMT_CACHE_RESERVE);
        }

        // #1134: Storm's depth counter does not see a raw BEGIN. The server answers a second BEGIN
        // with PGRES_COMMAND_OK and only a warning, so Storm's COMMIT would commit the caller's
        // transaction. Refuse without sending anything, which leaves that transaction (or an open
        // COPY) as it was. PQTRANS_UNKNOWN means no connection: PQexec reports that.
        [[nodiscard]] auto run_begin(const char* sql) noexcept -> std::expected<void, Error> {
            const PGTransactionStatusType state = PQtransactionStatus(conn_.get());
            if (state != PQTRANS_IDLE && state != PQTRANS_UNKNOWN) {
                return std::unexpected(
                        Error{PGRES_FATAL_ERROR,
                              "BEGIN refused: a transaction or COPY started with raw SQL is still open, end it first"}
                );
            }
            return run_command(sql);
        }

        // Single source of truth for PQexec + error wrapping. Error stores its message
        // inline, so nothing here allocates through C++; it is built before PQclear.
        [[nodiscard]] auto run_command(const char* sql) noexcept -> std::expected<void, Error> {
            if (!conn_) {
                return std::unexpected(Error{-1, "Connection not open"});
            }
            PGresult* res = Api::exec(conn_.get(), sql);
            if (res == nullptr) {
                return std::unexpected(Error{-1, Api::error_message(conn_.get())});
            }
            const ExecStatusType status = PQresultStatus(res);
            if (status != PGRES_COMMAND_OK && status != PGRES_TUPLES_OK) {
                const Error error{static_cast<int>(status), Api::error_message(conn_.get())};
                PQclear(res);
                return std::unexpected(error);
            }
            PQclear(res);
            return {};
        }

        // A `?` opening one of these literal/comment regions is copied verbatim
        // until the region's terminator, so any `?` inside is never rewritten to
        // a $N placeholder. Each skipper starts at the opener and returns the
        // index just past the terminator. See translate_placeholders (#418).

        // True when the quote at sql[pos] opens an E'...' escape string: it is directly
        // preceded by an `e`/`E` that is not the tail of a longer identifier (#744).
        static auto opens_escape_string(std::string_view sql, std::size_t pos) -> bool {
            if (pos == 0 || (sql[pos - 1] != 'e' && sql[pos - 1] != 'E')) {
                return false;
            }
            const char before = pos >= 2 ? sql[pos - 2] : ' '; // start of text counts as a boundary
            return std::isalnum(static_cast<unsigned char>(before)) == 0 && before != '_' && before != '$';
        }

        // Single- or double-quoted string starting at sql[pos] (a ' or "). A backslash
        // escapes the next char ONLY inside an E'...' escape string (e.g. E'it\'s');
        // in a plain '...' string — with PostgreSQL's default standard_conforming_strings —
        // and in a double-quoted identifier it is an ordinary character, so 'C:\' is a
        // complete string (#744). Assumes standard_conforming_strings=on (the PG default and
        // what Storm's own generated SQL relies on); a session with it off treats a backslash
        // as an escape in plain strings too, which only raw caller SQL could observe.
        // Copies through the closing quote.
        static auto skip_quoted(std::string_view sql, std::size_t pos, std::string& out) -> std::size_t {
            const char quote            = sql[pos];
            const bool backslash_escape = quote == '\'' && opens_escape_string(sql, pos);
            out += sql[pos++];
            while (pos < sql.size()) {
                const char ch = sql[pos];
                out += ch;
                ++pos;
                if (backslash_escape && ch == '\\' && pos < sql.size()) {
                    out += sql[pos++]; // escaped char — never a terminator
                } else if (ch == quote) {
                    break;
                }
            }
            return pos;
        }

        // Dollar-quoted body starting at sql[pos] (a '$'). Reads the tag up to the
        // next '$' ($$ or $name$), then copies through the matching closing tag.
        // If no closing '$' forms a valid tag, treats '$' as an ordinary char.
        static auto skip_dollar_quote(std::string_view sql, std::size_t pos, std::string& out) -> std::size_t {
            const std::size_t tag_close = sql.find('$', pos + 1);
            if (tag_close == std::string_view::npos) {
                out += sql[pos];
                return pos + 1;
            }
            const std::string_view tag = sql.substr(pos, tag_close - pos + 1); // includes both $
            const std::size_t      end = sql.find(tag, tag_close + 1);
            if (end == std::string_view::npos) {
                out += sql[pos];
                return pos + 1; // unterminated — treat opener as a plain char
            }
            out += sql.substr(pos, end - pos + tag.size());
            return end + tag.size();
        }

        // Line comment (-- ...) starting at sql[pos]. Copies through end of line.
        static auto skip_line_comment(std::string_view sql, std::size_t pos, std::string& out) -> std::size_t {
            const std::size_t newline = sql.find('\n', pos);
            const std::size_t end     = (newline == std::string_view::npos) ? sql.size() : newline + 1;
            out += sql.substr(pos, end - pos);
            return end;
        }

        // C-style block comment starting at sql[pos] (the slash-star opener).
        // PostgreSQL block comments nest, so track depth across nested openers
        // and closers and only stop when depth returns to zero.
        static auto skip_block_comment(std::string_view sql, std::size_t pos, std::string& out) -> std::size_t {
            int depth = 0;
            while (pos < sql.size()) {
                if (sql.substr(pos, 2) == "/*") {
                    ++depth;
                    out += "/*";
                    pos += 2;
                } else if (sql.substr(pos, 2) == "*/") {
                    --depth;
                    out += "*/";
                    pos += 2;
                    if (depth == 0) {
                        break;
                    }
                } else {
                    out += sql[pos++];
                }
            }
            return pos;
        }

        // Translate ? placeholders to $1, $2, ... for PostgreSQL.
        //
        // Supported input contract (#418): general SQL. `?` is rewritten to a $N
        // placeholder only when it is NOT inside a single-/double-quoted string,
        // an E'...' escape string, a $tag$ dollar-quoted body, or a SQL comment
        // (line comments and C-style block comments) — those regions are copied
        // verbatim by the skip_* helpers above. Storm itself only emits plain `?`
        // SQL today; the richer handling is here for future raw-SQL / UDF (#89) /
        // FTS (#208) paths.
        [[nodiscard]] static auto translate_placeholders(std::string_view sql) -> std::string {
            std::string result;
            result.reserve(sql.size() + 16); // Extra space for $N expansions
            int         param_index = 0;
            std::size_t pos         = 0;

            while (pos < sql.size()) {
                const char ch = sql[pos];
                if (ch == '\'' || ch == '"') {
                    pos = skip_quoted(sql, pos, result);
                } else if (ch == '$') {
                    pos = skip_dollar_quote(sql, pos, result);
                } else if (sql.substr(pos, 2) == "--") {
                    pos = skip_line_comment(sql, pos, result);
                } else if (sql.substr(pos, 2) == "/*") {
                    pos = skip_block_comment(sql, pos, result);
                } else if (ch == '?') {
                    ++param_index;
                    result += '$';
                    result += std::to_string(param_index);
                    ++pos;
                } else {
                    result += ch;
                    ++pos;
                }
            }

            return result;
        }

        // Generate unique prepared statement names
        [[nodiscard]] auto next_stmt_name() -> std::string {
            std::string name{"_storm_"};
            name += std::to_string(stmt_counter_++);
            return name;
        }

        // Shared body of prepare() and prepare_cached(): translates placeholders,
        // calls PQprepare, returns the generated statement name on success.
        [[nodiscard]] auto prepare_pg_statement(std::string_view sql) -> std::expected<std::string, Error> {
            if (!conn_) {
                return std::unexpected(Error{-1, "Connection not open"});
            }
            const std::string pg_sql    = translate_placeholders(sql);
            std::string       stmt_name = next_stmt_name();
            PGresult*         res       = Api::prepare(conn_.get(), stmt_name.c_str(), pg_sql.c_str());
            if (res == nullptr || PQresultStatus(res) != PGRES_COMMAND_OK) {
                const std::string msg = Api::error_message(conn_.get());
                if (res != nullptr) {
                    PQclear(res);
                }
                return std::unexpected(Error{-1, msg});
            }
            PQclear(res);
            return stmt_name;
        }

        PGconnPtr conn_;
        // Issue #271/#273: L3 cache + mutex + stat counters + capacity in one
        // movable bundle. mutable so const accessors take a shared_lock.
        mutable storm::db::StatementCacheState<Statement> cache_;
        std::uint64_t                                     stmt_counter_ = 0; // #892: one per prepare, never wraps
        // Transaction-nesting depth (#415). 0 = autocommit; >0 = inside a guard.
        int txn_depth_ = 0;
    };

    // The production backend: the real libpq API (issue #787). A real class, NOT
    // `using Connection = BasicConnection<RealApi>`: a namespace-scope alias of a
    // class-template specialization exported from a module is "ambiguous" across the
    // PCH + `import` paths (COMPILER_ISSUES.md section 14). A class merges fine.
    class Connection final : public BasicConnection<RealApi> {
        using Base = BasicConnection<RealApi>;

      public:
        explicit Connection(Base&& base) : Base(std::move(base)) {}

        [[nodiscard]] static auto open(std::string_view conninfo, Config config = {})
                -> std::expected<Connection, Error> {
            auto opened = Base::open(conninfo, config);
            if (!opened.has_value()) {
                return std::unexpected(opened.error());
            }
            return Connection{std::move(*opened)};
        }
    };

    // Verify concepts are satisfied
    static_assert(storm::db::DatabaseConnection<Connection>);
    static_assert(storm::db::CachedDatabaseConnection<Connection>);
    static_assert(storm::db::PoolableConnection<Connection>);
    static_assert(storm::db::DatabaseStatement<Connection::Statement>);
    static_assert(storm::db::DatabaseError<Error>);

    // Dialect-support concepts (#477). PostgreSQL uses the PG dialect, declares
    // supports_limit_all, and is transaction-capable.
    static_assert(storm::db::SupportsPgDialect<Connection>);
    static_assert(storm::db::SupportsLimitAll<Connection>);
    static_assert(storm::db::TransactionCapable<Connection>);
    static_assert(!storm::db::SupportsLastInsertRowid<Connection>); // keeps INSERT ... RETURNING (#968)

} // namespace storm::db::postgresql
