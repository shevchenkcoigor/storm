module;

#include <sqlite3.h>

export module storm_db_sqlite;

import std;
import storm_db_concept;
export import storm_db_sqlite_statement; // Error, RealApi, BasicStatement<Api> (#760)

export namespace storm::db::sqlite {

    // Cache size constants
    namespace cache {
        constexpr std::size_t STMT_CACHE_RESERVE = 32; // Initial statement cache capacity
    } // namespace cache

    // Issue #410: SQLite journal mode. Re-exported from the backend-neutral
    // definition in storm_db_concept so callers can spell storm::db::sqlite::WAL.
    using storm::db::JournalMode;

    // Issue #410: SQLite connection tuning. SQLite-specific (PostgreSQL keeps the
    // shared StatementCacheConfig). The statement_cache_capacity field name is kept
    // identical to StatementCacheConfig so existing designated-init call sites
    // (Connection::open(":memory:", {.statement_cache_capacity = N})) keep compiling.
    struct Config {
        std::size_t statement_cache_capacity = 512;                  // Issue #273: 0 = unbounded
        int         busy_timeout_ms          = 5000;                 // Issue #410: 0 = no wait (legacy)
        JournalMode journal_mode             = JournalMode::Default; // Issue #410: WAL opt-in
    };

    // Custom deleter for sqlite3
    struct SqliteDeleter {
        auto operator()(sqlite3* db) const noexcept -> void {
            if (db != nullptr) {
                sqlite3_close_v2(db);
            }
        }
    };

    template <typename Api>
        requires storm::db::NothrowMovable<storm::db::StatementCacheState<BasicStatement<Api>>>
    class BasicConnection {
        using SqlitePtr = std::unique_ptr<sqlite3, SqliteDeleter>;

      public:
        using Error     = sqlite::Error;
        using Statement = BasicStatement<Api>;

        // Dialect traits (version-gated via CMake — see cmake/db.cmake)
        static constexpr bool supports_limit_all = false;
        static constexpr bool supports_returning = true; // SQLite 3.35+ required
#ifdef STORM_SQLITE_STRICT_TABLES
        static constexpr bool supports_strict_tables = true; // SQLite 3.37+
#else
        static constexpr bool supports_strict_tables = false;
#endif

        // Issue #410: per-Connection tuning (cache capacity + busy_timeout + WAL).
        using Config = sqlite::Config;

        // Factory method with error handling and thread-safe flags
        [[nodiscard]] static auto open(std::string_view db_path, Config config = {})
                -> std::expected<BasicConnection, Error> {
            sqlite3*          raw_db = nullptr;
            const std::string db_path_str(db_path); // Ensure null-termination
            // Add SQLITE_OPEN_FULLMUTEX for serialized mode (thread-safe)
            const int rc = Api::open_v2(
                    db_path_str.c_str(),
                    &raw_db,
                    SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_URI | SQLITE_OPEN_FULLMUTEX,
                    nullptr
            );

            if (rc != SQLITE_OK) {
                const auto error = Error{rc, sqlite3_errmsg(raw_db)};
                if (raw_db != nullptr) {
                    sqlite3_close_v2(raw_db);
                }
                return std::unexpected(error);
            }

            // Issue #410: apply connection tuning (busy_timeout, journal mode) and #412:
            // referential-integrity PRAGMA before handing the handle out.
            if (auto tuned = apply_tuning(raw_db, config); !tuned.has_value()) {
                sqlite3_close_v2(raw_db);
                return std::unexpected(tuned.error());
            }

            SqlitePtr db_ptr{raw_db}; // declared first, so it closes after the statements below
            auto      txn_statements = prepare_transaction_statements(raw_db);
            if (!txn_statements) {
                return std::unexpected(txn_statements.error());
            }
            return BasicConnection{std::move(db_ptr), std::move(*txn_statements), config};
        }

        // Destructor - unique_ptr handles cleanup via SqliteDeleter
        ~BasicConnection() = default;

        // Move semantics (smart pointer handles cleanup). cache_mutex_ is a
        // MovableSharedMutex (Issue #271) so these can stay defaulted: a moved
        // Connection gets a fresh, unlocked mutex.
        BasicConnection(BasicConnection&&) noexcept                    = default;
        auto operator=(BasicConnection&&) noexcept -> BasicConnection& = default;

        // Delete copy operations
        BasicConnection(const BasicConnection&)                    = delete;
        auto operator=(const BasicConnection&) -> BasicConnection& = delete;

        // DatabaseConnection concept implementation
        [[nodiscard]] constexpr auto is_open() const noexcept -> bool {
            return static_cast<bool>(db);
        }

        [[nodiscard]] auto prepare(std::string_view sql) -> std::expected<Statement, Error> {
            if (!is_open()) {
                return std::unexpected(Error{SQLITE_MISUSE, "Connection not open"});
            }
            return prepare_raw(db.get(), sql);
        }

        // Prepare statement with caching - reuses statements for identical SQL.
        // Hot path (cache hit) + insert lock discipline live in storm_db_concept's
        // cache_* helpers (Issue #271, shared with the PostgreSQL backend); only the
        // backend-specific prepare_raw() call differs. On a miss the lock is dropped
        // before prepare_raw() so the expensive syscall runs uncontended.
        // LIFETIME: the returned Statement* is a non-owning view valid only until the
        // next prepare_cached() on this Connection — at capacity that call may evict
        // the entry it points to (#728). Finish with it before preparing another.
        [[nodiscard]] auto prepare_cached(std::string_view sql) -> std::expected<Statement*, Error> {
            if (!is_open()) {
                return std::unexpected(Error{SQLITE_MISUSE, "Connection not open"});
            }

            if (auto* hit = storm::db::cache_find_hit(cache_, sql)) [[likely]] {
                return hit;
            }

            auto prepared = prepare_raw(db.get(), sql);
            if (!prepared.has_value()) {
                return std::unexpected(prepared.error());
            }
            return storm::db::cache_try_insert(cache_, sql, std::make_unique<Statement>(std::move(*prepared)));
        }

        // Clear the entire statement cache (useful for memory management or after
        // major schema changes). Callers must not retain `Statement*` obtained from
        // a prior prepare_cached() across this call — the entries are destroyed.
        auto clear_statement_cache() noexcept -> void {
            storm::db::cache_clear_all(cache_); // Issue #271
        }

        // Issue #215: drop cached entries whose SQL references the given table.
        // Used after targeted DDL (ALTER TABLE persons …) when other tables'
        // cached statements should be preserved. Matching ignores ASCII case (#882)
        // and is word-boundary aware, so clearing "persons" does NOT touch "person_addresses".
        auto clear_statement_cache(std::string_view table) -> void {
            storm::db::cache_clear_table(cache_, table); // Issue #271
        }

        // Get cache statistics
        [[nodiscard]] auto cached_statement_count() const noexcept -> std::size_t {
            return storm::db::cache_count(cache_); // Issue #271
        }

        // Issue #273: snapshot of hit/miss/eviction counters + current size.
        [[nodiscard]] auto cache_stats() const noexcept -> storm::db::CacheStats {
            return storm::db::cache_stats(cache_);
        }

        [[nodiscard]] auto execute(std::string_view sql) -> std::expected<void, Error> {
            if (!is_open()) {
                return std::unexpected(Error{SQLITE_MISUSE, "Connection not open"});
            }

            // sqlite3_exec requires null-terminated string
            const std::string sql_str(sql);
            char*             errmsg = nullptr;
            const int         rc     = Api::exec(db.get(), sql_str.c_str(), &errmsg);

            if (rc != SQLITE_OK) {
                const Error error{rc, errmsg != nullptr ? errmsg : "Unknown error"};
                sqlite3_free(errmsg);
                return std::unexpected(error);
            }

            return {};
        }

        // Transaction control for the noexcept TransactionGuard (#742). execute() and
        // prepare_cached() can throw std::bad_alloc; these only step a statement open()
        // prepared, so they allocate nothing on the C++ side and parse nothing.
        [[nodiscard]] auto begin_transaction() noexcept -> std::expected<void, Error> {
            return step_and_reset(txn_statements_.begin);
        }
        // A SQLite transaction already reads one snapshot, so this is a plain BEGIN (#1127).
        [[nodiscard]] auto begin_read_snapshot() noexcept -> std::expected<void, Error> {
            return begin_transaction();
        }
        [[nodiscard]] auto commit_transaction() noexcept -> std::expected<void, Error> {
            return step_and_reset(txn_statements_.commit);
        }
        [[nodiscard]] auto rollback_transaction() noexcept -> std::expected<void, Error> {
            return step_and_reset(txn_statements_.rollback);
        }

        // PoolableConnection (#1137). Autocommit is off while an explicit transaction is open, so
        // it is checked again after the ROLLBACK. The implicit read transaction of a statement
        // stepped but not reset is not detected. A moved-from connection is not reusable.
        [[nodiscard]] auto end_open_transaction() noexcept -> bool {
            txn_depth_ = 0;
            if (!is_open()) {
                return false;
            }
            if (sqlite3_get_autocommit(db.get()) == 0) {
                (void)rollback_transaction();
            }
            return sqlite3_get_autocommit(db.get()) != 0;
        }

        [[nodiscard]] auto get() const noexcept -> sqlite3* {
            return db.get();
        }

        // The rowid of the last row a successful INSERT on this connection wrote (#968).
        // Per connection, which matches the one-connection-per-thread rule; read it
        // right after the step that reported SQLITE_DONE. The step and this read are two
        // calls, so a connection shared between threads (already unsupported) can return
        // the other thread's id.
        template <typename = void>
        [[nodiscard]] __attribute__((always_inline)) auto last_insert_rowid() const noexcept -> std::int64_t {
            return Api::last_insert_rowid(db.get());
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
        // Prepared once by open() and owned by the connection, outside the statement
        // cache: never evicted, not dropped by clear_statement_cache() (#742).
        struct TransactionStatements {
            Statement begin;
            Statement commit;
            Statement rollback;
        };

        explicit BasicConnection(SqlitePtr db_ptr, TransactionStatements txn_statements, Config config)
            : db(std::move(db_ptr)), txn_statements_(std::move(txn_statements)) {
            cache_.capacity = config.statement_cache_capacity; // Issue #273
            // Reserve to keep early inserts on the same rehash bucket. Pointer
            // stability across rehash is guaranteed by the unique_ptr in CacheEntry
            // (Issue #215).
            cache_.map.reserve(cache::STMT_CACHE_RESERVE);
        }

        // Issue #410: apply connection tuning (busy_timeout, journal_mode) to a
        // freshly opened raw handle. busy_timeout uses the dedicated C API;
        // journal_mode goes through a PRAGMA. WAL is silently ignored by SQLite on
        // :memory:/temp databases, so a non-WAL result there is not an error.
        [[nodiscard]] static auto apply_tuning(sqlite3* raw_db, const Config& config) -> std::expected<void, Error> {
            if (config.busy_timeout_ms > 0) {
                const int rc = Api::busy_timeout(raw_db, config.busy_timeout_ms);
                if (rc != SQLITE_OK) {
                    return std::unexpected(Error{rc, sqlite3_errmsg(raw_db)});
                }
            }

            if (config.journal_mode == JournalMode::WAL) {
                const int rc = Api::exec(raw_db, "PRAGMA journal_mode=WAL", nullptr);
                if (rc != SQLITE_OK) {
                    return std::unexpected(Error{rc, sqlite3_errmsg(raw_db)});
                }
            }

            // Reject a double-quoted name that matches no column (#828). Storm quotes every
            // identifier, and stock SQLite resolves an unknown double-quoted name as a
            // STRING LITERAL: a model field the table lacks would read back as its own
            // name, and `WHERE "missing" != ?` would match every row — silently, where the
            // unquoted spelling used to fail with "no such column" and PostgreSQL still
            // does. Storm itself only ever emits single-quoted literals.
            if (const int rc = Api::reject_unknown_quoted_names(raw_db); rc != SQLITE_OK) {
                return std::unexpected(Error{rc, sqlite3_errmsg(raw_db)});
            }

            // Enforce referential integrity (#412). SQLite parses FK syntax always but
            // ignores it unless this PRAGMA is set, per connection — the docs recommend
            // applications turn it on. PG enforces FKs natively, so no equivalent there.
            if (const int rc = Api::exec(raw_db, "PRAGMA foreign_keys = ON", nullptr); rc != SQLITE_OK) {
                return std::unexpected(Error{rc, sqlite3_errmsg(raw_db)});
            }

            return {};
        }

        [[nodiscard]] static auto prepare_transaction_statements(sqlite3* raw_db)
                -> std::expected<TransactionStatements, Error> {
            auto begin = prepare_raw(raw_db, "BEGIN TRANSACTION");
            if (!begin) {
                return std::unexpected(begin.error());
            }
            auto commit = prepare_raw(raw_db, "COMMIT");
            if (!commit) {
                return std::unexpected(commit.error());
            }
            auto rollback = prepare_raw(raw_db, "ROLLBACK");
            if (!rollback) {
                return std::unexpected(rollback.error());
            }
            return TransactionStatements{std::move(*begin), std::move(*commit), std::move(*rollback)};
        }

        // Always resets: a COMMIT that returned SQLITE_BUSY stays active until then. The
        // error is copied first, because the reset may replace sqlite3_errmsg().
        [[nodiscard]] auto step_and_reset(Statement& stmt) noexcept -> std::expected<void, Error> {
            if (!is_open()) {
                return std::unexpected(Error{SQLITE_MISUSE, "Connection not open"});
            }
            const int rc = Api::step(stmt.handle());
            if (rc != SQLITE_DONE) {
                const Error error{rc, sqlite3_errmsg(db.get())};
                stmt.reset();
                return std::unexpected(error);
            }
            stmt.reset();
            return {};
        }

        // Single source of truth for sqlite3_prepare_v2 + error wrapping.
        [[nodiscard]] static auto prepare_raw(sqlite3* raw_db, std::string_view sql)
                -> std::expected<Statement, Error> {
            sqlite3_stmt* stmt = nullptr;
            const int     rc   = Api::prepare_v2(raw_db, sql.data(), static_cast<int>(sql.size()), &stmt);
            if (rc != SQLITE_OK) {
                return std::unexpected(Error{rc, sqlite3_errmsg(raw_db)});
            }
            return Statement{stmt};
        }

        // Declared before every statement member, so destruction finalizes them first and
        // closes last. The defaulted move-assignment goes the other way: it closes the old
        // handle while its statements are open, and sqlite3_close_v2 defers that close until
        // the last of them is finalized.
        SqlitePtr             db;
        TransactionStatements txn_statements_;
        // Issue #271/#273: the L3 cache, its shared_mutex, stat counters, and
        // capacity in one movable bundle. shared_lock on the hit path, unique_lock
        // for insert/clear/evict. mutable so const accessors (cached_statement_count,
        // cache_stats) can take a shared_lock.
        mutable storm::db::StatementCacheState<Statement> cache_;

        // Transaction-nesting depth (#415). 0 = autocommit; >0 = inside a guard.
        int txn_depth_ = 0;
    };

    // The production backend: the real sqlite3_* API (issue #760). A real class,
    // NOT `using Connection = BasicConnection<RealApi>`: a namespace-scope alias
    // exported from a module does not merge across the PCH + `import` paths, so
    // every `sqlite::Connection` spelling became "reference is ambiguous" (the
    // #464 / COMPILER_ISSUES.md section 11 failure class). A class merges fine.
    class Connection final : public BasicConnection<RealApi> {
        using Base = BasicConnection<RealApi>;

      public:
        explicit Connection(Base&& base) : Base(std::move(base)) {}

        [[nodiscard]] static auto open(std::string_view db_path, Config config = {})
                -> std::expected<Connection, Error> {
            auto opened = Base::open(db_path, config);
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
    static_assert(storm::db::DatabaseStatement<BasicStatement<RealApi>>);
    static_assert(storm::db::DatabaseError<Error>);

    // Dialect-support concepts (#477). SQLite uses its own dialect (no
    // uses_pg_dialect), declares supports_limit_all, and is transaction-capable.
    static_assert(!storm::db::SupportsPgDialect<Connection>);
    static_assert(storm::db::SupportsLimitAll<Connection>);
    static_assert(storm::db::TransactionCapable<Connection>);
    static_assert(storm::db::SupportsLastInsertRowid<Connection>);

} // namespace storm::db::sqlite
