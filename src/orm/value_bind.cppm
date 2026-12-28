module;

// Value binding (#671): the UUID type, optional/chrono traits, chrono_conv and the
// bind_parameter_value dispatcher, split out of storm_orm_utilities, which
// re-exports this module so existing importers are unchanged.

#include <pthread.h> // pthread_atfork (POSIX, not in `import std;`)
#include <uuid.h>

export module storm_orm_value_bind;

import std;

// fork() copies the UUID engine of the forking thread, so the child would repeat its parent's UUIDs (#1055).
namespace {

    // How many forks lie between this process and the one that registered the handler. An engine seeded
    // under another number was copied by fork().
    constinit std::atomic<std::uint64_t> fork_generation{0};
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free, "the handler must not take a lock after fork()");

    // LCOV_EXCL_START — runs only in a forked child, which leaves a test with _exit() and writes no profile
    auto count_fork_in_child() noexcept -> void {
        fork_generation.fetch_add(1, std::memory_order_relaxed);
    }
    // LCOV_EXCL_STOP

    // Makes every later fork() change fork_generation in the child; false when the handler could not be
    // registered (out of memory). Threads racing here may register it twice, which only counts a fork twice.
    // Not a function-local static: a fork while another thread initializes one would leave the child
    // waiting for that thread forever.
    [[nodiscard]] auto watch_forks() noexcept -> bool {
        static constinit std::atomic<bool> registered{false};
        if (!registered.load(std::memory_order_acquire)) {
            const int error = ::pthread_atfork(nullptr, nullptr, count_fork_in_child);
            registered.store(error == 0, std::memory_order_release);
        }
        return registered.load(std::memory_order_acquire);
    }

} // namespace

export namespace storm::orm::utilities {

    // ============================================================================
    // Parameter Binding Utilities
    // ============================================================================

    // Helper trait to detect std::optional types
    template <typename T> struct is_optional : std::false_type {};
    template <typename TValue> struct is_optional<std::optional<TValue>> : std::true_type {};
    template <typename TValue> constexpr bool is_optional_v = is_optional<TValue>::value;

    // Unwrap std::optional<T> → T; pass-through for non-optional types
    template <typename T> struct optional_inner_type {
        using type = T;
    };
    template <typename TValue> struct optional_inner_type<std::optional<TValue>> {
        using type = TValue;
    };
    template <typename T> using optional_inner_type_t = typename optional_inner_type<T>::type;

    // Helper trait to detect std::chrono::duration types
    template <typename T> struct is_chrono_duration : std::false_type {};
    template <typename Rep, typename Period>
    struct is_chrono_duration<std::chrono::duration<Rep, Period>> : std::true_type {};
    template <typename T> constexpr bool is_chrono_duration_v = is_chrono_duration<T>::value;

    // The engine behind UUID::generate(), seeded with as many device words as the engine holds (#921):
    // one 32-bit word allows only 2^32 distinct UUID sequences. `device` is a parameter only so a test can pass a fake.
    template <std::uniform_random_bit_generator Device> auto seeded_mt19937(Device device) -> std::mt19937 {
        std::array<std::seed_seq::result_type, std::mt19937::state_size> words{};
        std::ranges::generate(words, std::ref(device));
        std::seed_seq seed(words.begin(), words.end());
        return std::mt19937{seed};
    }

    // UUID type — thin wrapper for RFC 4122 UUID strings stored as TEXT in SQLite. `value` keeps the
    // caller's spelling; a bind writes canonical(), and == and std::hash compare the UUID itself (#922).
    struct UUID {
        std::string value;

        UUID() = default;
        explicit UUID(std::string v) : value(std::move(v)) {}
        explicit UUID(const char* v) : value(v) {}
        explicit UUID(std::string_view v) : value(v) {}

        // Two spellings of one UUID are equal; text that is not a UUID equals only itself.
        auto operator==(const UUID& other) const noexcept -> bool {
            if (value == other.value) {
                return true;
            }
            const auto parsed = uuids::uuid::from_string(value);
            return parsed.has_value() && parsed == uuids::uuid::from_string(other.value);
        }
        // Intentionally IMPLICIT (C.164, #454): is_text_source_v routes UUID to the
        // text-bind path via is_convertible_v<UUID, string_view>; explicit breaks it.
        operator std::string_view() const noexcept {
            return value;
        } // NOLINT(google-explicit-constructor)

        // Validate UUID using stduuid library (checks RFC 4122 compliance)
        [[nodiscard]] static auto is_valid(std::string_view sv) -> bool {
            return uuids::uuid::from_string(sv).has_value();
        }

        // The one spelling written to the database: lower case, 8-4-4-4-12, no braces — what PostgreSQL's
        // uuid type returns. from_string also takes {braces}, upper case and hyphens anywhere or nowhere.
        // nullopt when `sv` is not a UUID. A stack buffer, not uuids::to_string: this runs on every bind.
        [[nodiscard]] static auto canonical(std::string_view sv) noexcept -> std::optional<std::array<char, 36>> {
            const auto parsed = uuids::uuid::from_string(sv);
            if (!parsed) {
                return std::nullopt;
            }
            constexpr std::string_view HEX = "0123456789abcdef";
            std::array<char, 36>       text{};
            std::size_t                pos = 0;
            for (const std::byte byte : parsed->as_bytes()) {
                if (pos == 8 || pos == 13 || pos == 18 || pos == 23) {
                    text[pos++] = '-';
                }
                const auto bits = std::to_integer<std::size_t>(byte);
                text[pos++]     = HEX[bits >> 4U];
                text[pos++]     = HEX[bits & 0xFU];
            }
            return text;
        }

        // Generate a random RFC 4122 v4 UUID using stduuid. One engine per thread, seeded on the thread's
        // first call and again on the first call after a fork (#1055).
        static auto generate() -> UUID {
            static constinit thread_local std::optional<std::mt19937> gen;
            static constinit thread_local std::uint64_t               seeded_in{0};

            const std::uint64_t generation = fork_generation.load(std::memory_order_relaxed);
            if (!gen || seeded_in != generation) [[unlikely]] {
                const bool forks_watched = watch_forks(); // before seeding: covers a fork right after it
                gen                      = seeded_mt19937(std::random_device{});
                // Without the handler a fork goes unnoticed, so no value matches and every call reseeds.
                seeded_in = forks_watched ? generation : ~generation;
            }
            uuids::uuid_random_generator gen_uuid{*gen};
            return UUID{uuids::to_string(gen_uuid())};
        }
    };

    // ============================================================================
    // Chrono / String Conversion Helpers (ISO-8601 format)
    // ============================================================================

    // Append `value` in decimal, left-padded with zeros to at least `width` digits.
    // Character arithmetic rather than std::format("{:0N}"): a single std::format call
    // reachable from an importing TU makes that TU generate the whole formatting stack.
    inline auto append_zero_padded(std::string& out, std::uint64_t value, std::size_t width) -> void {
        constexpr std::size_t               MAX_UINT64_DIGITS = 20;
        std::array<char, MAX_UINT64_DIGITS> digits{};
        std::size_t                         count = 0;
        for (; value != 0; value /= 10) {
            digits[count++] = static_cast<char>('0' + (value % 10));
        }
        if (count == 0) { // value == 0 has no digits above; it still prints as one "0"
            digits[count++] = '0';
        }
        if (count < width) {
            out.append(width - count, '0');
        }
        while (count > 0) {
            out.push_back(digits[--count]);
        }
    }

    inline auto zero_padded(std::uint64_t value, std::size_t width) -> std::string {
        std::string out;
        append_zero_padded(out, value, width);
        return out;
    }

    // The stored form of a storm::full_unsigned value (#436): 20 digits, zero-padded, so every
    // value has the same width and lexicographic order == numeric order (SQLite TEXT); PG
    // NUMERIC(20,0) parses the same string. The one spelling shared by the INSERT/SET bind
    // (BaseStatement) and the WHERE/HAVING operand (#924), which must agree byte for byte.
    inline auto full_unsigned_text(std::uint64_t value) -> std::string {
        constexpr std::size_t FULL_UNSIGNED_DIGITS = 20; // "0".."18446744073709551615"
        return zero_padded(value, FULL_UNSIGNED_DIGITS);
    }

    namespace chrono_conv {

        // year_month_day → "YYYY-MM-DD"
        inline auto ymd_to_string(std::chrono::year_month_day ymd) -> std::string {
            // The sign counts toward the 4-character year field, as "{:04d}" rendered it.
            constexpr std::size_t YEAR_WIDTH = 4;
            const std::int64_t    year       = static_cast<int>(ymd.year());
            const bool            negative   = year < 0;
            std::string           out;
            if (negative) {
                out.push_back('-');
            }
            append_zero_padded(
                    out, static_cast<std::uint64_t>(negative ? -year : year), negative ? YEAR_WIDTH - 1 : YEAR_WIDTH
            );
            out.push_back('-');
            append_zero_padded(out, static_cast<unsigned>(ymd.month()), 2);
            out.push_back('-');
            append_zero_padded(out, static_cast<unsigned>(ymd.day()), 2);
            return out;
        }

        // Reads exactly Width ASCII digits at `pos`; nullopt when one is not a digit. The caller
        // guarantees s.size() >= pos + Width (read_ymd / string_to_tp check the whole length first).
        // These readers sit on the noexcept extract path, so they must never throw (#920).
        template <std::size_t Width>
        [[nodiscard]] inline auto read_digits(std::string_view s, std::size_t pos) noexcept -> std::optional<int> {
            int val = 0;
            for (std::size_t i = pos; i < pos + Width; ++i) {
                if (s[i] < '0' || s[i] > '9') {
                    return std::nullopt;
                }
                val = (val * 10) + (s[i] - '0');
            }
            return val;
        }

        // "YYYY-MM-DD" at the start of `s` → a valid date; nullopt for anything else.
        [[nodiscard]] inline auto read_ymd(std::string_view s) noexcept -> std::optional<std::chrono::year_month_day> {
            constexpr std::size_t DATE_LEN = 10; // "YYYY-MM-DD"; the separator reads below stay in bounds
            if (s.size() < DATE_LEN || s[4] != '-' || s[7] != '-') {
                return std::nullopt;
            }
            const auto year_val  = read_digits<4>(s, 0);
            const auto month_val = read_digits<2>(s, 5);
            const auto day_val   = read_digits<2>(s, 8);
            if (!year_val || !month_val || !day_val) {
                return std::nullopt;
            }
            const std::chrono::year_month_day ymd{
                    std::chrono::year{*year_val},
                    std::chrono::month{static_cast<unsigned>(*month_val)},
                    std::chrono::day{static_cast<unsigned>(*day_val)}
            };
            return ymd.ok() ? std::optional{ymd} : std::nullopt;
        }

        // "YYYY-MM-DD" → year_month_day; malformed text yields the default value, never an exception.
        inline auto string_to_ymd(std::string_view s) noexcept -> std::chrono::year_month_day {
            return read_ymd(s).value_or(std::chrono::year_month_day{});
        }

        // system_clock::time_point → "YYYY-MM-DD HH:MM:SS"
        inline auto tp_to_string(std::chrono::system_clock::time_point tp) -> std::string {
            auto        dp            = std::chrono::floor<std::chrono::days>(tp);
            auto        ymd           = std::chrono::year_month_day{dp};
            auto        time_since_dp = std::chrono::floor<std::chrono::seconds>(tp) - dp;
            auto        h             = std::chrono::duration_cast<std::chrono::hours>(time_since_dp);
            auto        m             = std::chrono::duration_cast<std::chrono::minutes>(time_since_dp - h);
            auto        s             = time_since_dp - h - m;
            std::string out           = ymd_to_string(ymd);
            out.push_back(' ');
            append_zero_padded(out, static_cast<std::uint64_t>(h.count()), 2);
            out.push_back(':');
            append_zero_padded(out, static_cast<std::uint64_t>(m.count()), 2);
            out.push_back(':');
            append_zero_padded(out, static_cast<std::uint64_t>(s.count()), 2);
            return out;
        }

        // "YYYY-MM-DD HH:MM:SS" → system_clock::time_point. Text after the seconds (a PG fraction
        // or zone) is ignored; malformed text yields the default value, never an exception.
        inline auto string_to_tp(std::string_view s) noexcept -> std::chrono::system_clock::time_point {
            constexpr std::size_t DATE_TIME_LEN = 19; // "YYYY-MM-DD HH:MM:SS"
            constexpr int         HOURS_PER_DAY = 24;
            constexpr int         SIXTY         = 60;
            if (s.size() < DATE_TIME_LEN || s[10] != ' ' || s[13] != ':' || s[16] != ':') {
                return {};
            }
            const auto ymd    = read_ymd(s);
            const auto hour   = read_digits<2>(s, 11);
            const auto minute = read_digits<2>(s, 14);
            const auto second = read_digits<2>(s, 17);
            if (!ymd || !hour || !minute || !second || *hour >= HOURS_PER_DAY || *minute >= SIXTY || *second >= SIXTY) {
                return {};
            }
            return std::chrono::sys_days{*ymd} + std::chrono::hours{*hour} + std::chrono::minutes{*minute} +
                   std::chrono::seconds{*second};
        }

    } // namespace chrono_conv

    // ---- Source-type predicates for bind_parameter_value ------------------------------
    // Group every supported C++ field type by the bind_* backend call it dispatches to.
    // Collapsing the source-type fan-out into named constexpr bools lets the top-level
    // dispatcher carry one branch per storage class instead of per source type.

    template <typename T>
    constexpr bool is_int_source_v =
            std::is_same_v<T, int> || std::is_same_v<T, short> || std::is_same_v<T, unsigned short> ||
            std::is_same_v<T, signed char> || std::is_same_v<T, unsigned char> || std::is_same_v<T, char>;

    // unsigned int is bound 64-bit: its range above INT_MAX does not fit bind_int, and a signed
    // 32-bit bind wraps it negative so SQL-side comparison/ordering/aggregation go wrong (#729).
    template <typename T>
    constexpr bool is_int64_source_v =
            std::is_same_v<T, std::int64_t> || std::is_same_v<T, long> || std::is_same_v<T, long long> ||
            std::is_same_v<T, std::uint64_t> || std::is_same_v<T, unsigned long> ||
            std::is_same_v<T, unsigned long long> || std::is_same_v<T, unsigned int>;

    template <typename T> constexpr bool is_integer_source_v = is_int_source_v<T> || is_int64_source_v<T>;

    // True for a type holding values above INT64_MAX: an unsigned 64-bit integer (#1051), or an enum
    // whose underlying type is one (#1103).
    template <typename T> [[nodiscard]] consteval auto can_exceed_int64() noexcept -> bool {
        if constexpr (std::is_enum_v<T>) {
            return can_exceed_int64<std::underlying_type_t<T>>();
        } else {
            return std::unsigned_integral<T> && sizeof(T) == sizeof(std::int64_t);
        }
    }

    // True for a value above INT64_MAX: bound as int64_t it becomes a negative number (#1051, #1103).
    // Constant false for every type that cannot hold one.
    template <typename T> [[nodiscard]] constexpr auto exceeds_int64([[maybe_unused]] const T& value) noexcept -> bool {
        if constexpr (can_exceed_int64<T>()) {
            return static_cast<std::uint64_t>(value) > std::uint64_t{std::numeric_limits<std::int64_t>::max()};
        } else {
            return false;
        }
    }

    // The error of a write or a comparison with such a value, whatever the column's type. ErrorType copies the text
    // into its own buffer.
    template <typename ErrorType>
    [[nodiscard]] __attribute__((cold, noinline)) auto exceeds_int64_error() noexcept -> std::unexpected<ErrorType> {
        return std::unexpected(
                ErrorType{
                        -1, "unsigned value above INT64_MAX (9223372036854775807) does not fit a signed 64-bit integer"
                }
        );
    }

    // An enum is stored 64-bit when its underlying type's range does not fit int: anything wider
    // than int, and a 32-bit UNSIGNED type (uint32_t, char32_t), whose values above INT_MAX a
    // 32-bit bind wraps negative — the #729 rule for unsigned int, applied to enums (#973).
    // Shared by bind_enum, normalize_operand (WHERE) and ColumnExtractor::extract_enum so the
    // three always agree.
    template <typename E>
        requires std::is_enum_v<E>
    constexpr bool enum_stored_as_int64_v = sizeof(std::underlying_type_t<E>) > sizeof(int) ||
                                            (sizeof(std::underlying_type_t<E>) == sizeof(int) &&
                                             std::is_unsigned_v<std::underlying_type_t<E>>);

    template <typename T>
    constexpr bool is_blob_source_v =
            std::is_same_v<T, std::vector<std::uint8_t>> || std::is_same_v<T, std::vector<unsigned char>> ||
            std::is_same_v<T, std::vector<std::byte>>;

    // ---- Per-storage-class bind helpers -----------------------------------------------
    // Each helper handles one storage class. bind_parameter_value dispatches to exactly
    // one helper per ValueType. Keeping them small + non-template-on-ValueType where
    // possible lets the compiler fold them back into the call site.

    template <typename T, typename StmtType, typename ErrorType>
    [[nodiscard]] auto bind_int_like(StmtType& stmt, int param_index, T value) -> std::expected<void, ErrorType> {
        if constexpr (is_int64_source_v<T>) {
            if (exceeds_int64(value)) [[unlikely]] {
                return exceeds_int64_error<ErrorType>();
            }
            return stmt.bind_int64(param_index, static_cast<std::int64_t>(value));
        } else {
            static_assert(is_int_source_v<T>, "bind_int_like: caller must pre-check storage class");
            return stmt.bind_int(param_index, static_cast<int>(value));
        }
    }

    template <typename T, typename StmtType, typename ErrorType>
    [[nodiscard]] auto bind_enum(StmtType& stmt, int param_index, T value) -> std::expected<void, ErrorType> {
        using Underlying = std::underlying_type_t<T>;
        if constexpr (enum_stored_as_int64_v<T>) {
            if (exceeds_int64(value)) [[unlikely]] {
                return exceeds_int64_error<ErrorType>();
            }
            return stmt.bind_int64(param_index, static_cast<std::int64_t>(static_cast<Underlying>(value)));
        } else {
            return stmt.bind_int(param_index, static_cast<int>(static_cast<Underlying>(value)));
        }
    }

    template <typename T, typename StmtType, typename ErrorType> // NOSONAR(cpp:S6024) — already a free function;
                                                                 // SonarCloud's C++ parser misclassifies
                                                                 // namespace-scope module templates
    [[nodiscard]] auto bind_blob_like(StmtType& stmt, int param_index, const T& value)
            -> std::expected<void, ErrorType> {
        // An empty value may have data() == nullptr; every backend binds that as an
        // empty BLOB, not NULL (#881).
        return stmt.bind_blob(param_index, value.data(), value.size());
    }

    template <typename T> constexpr bool is_floating_source_v = std::is_same_v<T, double> || std::is_same_v<T, float>;

    // A std::chrono::duration column holds the count in its own unit: an integer for an integer rep,
    // a floating number for a floating one (#1065). The long double of the literal 1.5s is bound as a
    // double: it is an operand only, duration_rep_fits_column_v keeps it out of a column.
    template <typename T> constexpr bool is_integer_duration_v = false;
    template <typename Rep, typename Period>
    constexpr bool is_integer_duration_v<std::chrono::duration<Rep, Period>> = is_integer_source_v<Rep>;

    template <typename T> constexpr bool is_floating_duration_v = false;
    template <typename Rep, typename Period>
    constexpr bool is_floating_duration_v<std::chrono::duration<Rep, Period>> = std::is_floating_point_v<Rep>;

    // False for a duration that cannot be a COLUMN because some count does not fit the stored type:
    // long double, or an unsigned 64-bit rep, whose upper half would become a negative int64_t.
    // True for every other type.
    template <typename T> constexpr bool duration_rep_fits_column_v = true;
    template <typename Rep, typename Period>
    constexpr bool duration_rep_fits_column_v<std::chrono::duration<Rep, Period>> =
            is_floating_source_v<Rep> ||
            (is_integer_source_v<Rep> && (std::is_signed_v<Rep> || sizeof(Rep) < sizeof(std::int64_t)));

    template <typename T>
    constexpr bool is_chrono_text_v =
            std::is_same_v<T, std::chrono::year_month_day> || std::is_same_v<T, std::chrono::system_clock::time_point>;

    // Bind a chrono value. Date/datetime go through stmt.bind_text with the canonical
    // serialisation; durations get bound as the raw count, integer or floating like their rep.
    template <typename T, typename StmtType, typename ErrorType>
    [[nodiscard]] auto bind_chrono(StmtType& stmt, int param_index, const T& value) -> std::expected<void, ErrorType> {
        if constexpr (std::is_same_v<T, std::chrono::year_month_day>) {
            return stmt.bind_text(param_index, std::string_view{chrono_conv::ymd_to_string(value)});
        } else if constexpr (std::is_same_v<T, std::chrono::system_clock::time_point>) {
            return stmt.bind_text(param_index, std::string_view{chrono_conv::tp_to_string(value)});
        } else if constexpr (is_floating_duration_v<T>) {
            return stmt.bind_double(param_index, static_cast<double>(value.count()));
        } else {
            static_assert(is_integer_duration_v<T>, "bind_chrono: caller must pre-check storage class");
            return stmt.bind_int64(param_index, static_cast<std::int64_t>(value.count()));
        }
    }

    template <typename T>
    constexpr bool is_chrono_source_v = is_chrono_text_v<T> || is_integer_duration_v<T> || is_floating_duration_v<T>;

    template <typename T, typename StmtType, typename ErrorType>
    [[nodiscard]] auto bind_floating_like(StmtType& stmt, int param_index, T value) -> std::expected<void, ErrorType> {
        if constexpr (std::is_same_v<T, double>) {
            return stmt.bind_double(param_index, value);
        } else {
            static_assert(std::is_same_v<T, float>, "bind_floating_like: caller must pre-check storage class");
            return stmt.bind_double(param_index, static_cast<double>(value));
        }
    }

    // Bind a boolean as INTEGER 0/1. Pulled out so the dispatcher carries one branch
    // for "bool" rather than one + one for the ternary.
    template <typename StmtType, typename ErrorType>
    [[nodiscard]] auto bind_bool(StmtType& stmt, int param_index, bool value) -> std::expected<void, ErrorType> {
        return stmt.bind_int(param_index, value ? 1 : 0);
    }

    template <typename T>
    constexpr bool is_text_source_v =
            std::is_same_v<T, std::filesystem::path> || std::is_convertible_v<T, std::string_view>;

    // ---- BindableType concept (#473) --------------------------------------------------
    // The set of field/operand types bind_parameter_value can actually dispatch. Composed
    // from the same is_*_source_v predicates the dispatcher branches on, so the concept
    // cannot silently drift from the binder. Constraining the binder and the WHERE operand
    // path with this makes an unsupported type fail at a clear boundary instead of deep
    // inside the dispatcher.

    // Non-optional storage classes the dispatcher can bind directly.
    template <typename T>
    constexpr bool is_bindable_scalar_v =
            is_integer_source_v<T> || std::is_enum_v<T> || std::is_same_v<T, bool> || is_floating_source_v<T> ||
            is_chrono_source_v<T> || is_blob_source_v<T> || std::is_same_v<T, UUID> || is_text_source_v<T>;

    // is_bindable_v<T>: T is directly bindable, or T is std::optional<U> with U bindable
    // (recurses through optional_inner_type_t, matching bind_optional_value's recursion).
    template <typename T>
    constexpr bool is_bindable_v =
            is_optional_v<T> ? is_bindable_scalar_v<optional_inner_type_t<T>> : is_bindable_scalar_v<T>;

    template <typename T>
    concept BindableType = is_bindable_v<T>;

    // Bind a text-shaped value via stmt.bind_text. filesystem::path needs an extra
    // .string() step; everything else converts directly to string_view.
    template <typename T, typename StmtType, typename ErrorType>
    [[nodiscard]] auto bind_text_value(StmtType& stmt, int param_index, const T& value)
            -> std::expected<void, ErrorType> {
        if constexpr (std::is_same_v<T, std::filesystem::path>) {
            return stmt.bind_text(param_index, std::string_view{value.string()});
        } else {
            return stmt.bind_text(param_index, std::string_view{value});
        }
    }

    // Helper: validate UUID format. Returns error if invalid, otherwise binds the canonical spelling,
    // so SQLite's TEXT compare sees one value per UUID (#922). Every UUID bind ends here.
    template <typename StmtType, typename ErrorType>
    [[nodiscard]] auto validate_and_bind_uuid_text(StmtType& stmt, int param_index, std::string_view uuid_value)
            -> std::expected<void, ErrorType> {
        const auto canonical = UUID::canonical(uuid_value);
        if (!canonical) {
            std::string message{"Invalid UUID format: '"};
            message += uuid_value;
            message += '\'';
            return std::unexpected(ErrorType{-1, std::move(message)});
        }
        return stmt.bind_text(param_index, std::string_view{canonical->data(), canonical->size()});
    }

    // UUID bind: auto-generate if empty, validate if provided. Pulled out so the top-level
    // dispatcher only sees one branch for this slow-path case.
    template <typename StmtType, typename ErrorType>
    [[nodiscard]] auto bind_uuid(StmtType& stmt, int param_index, const UUID& value) -> std::expected<void, ErrorType> {
        if (value.value.empty()) {
            auto generated = UUID::generate();
            return validate_and_bind_uuid_text<StmtType, ErrorType>(stmt, param_index, generated.value);
        }
        return validate_and_bind_uuid_text<StmtType, ErrorType>(stmt, param_index, value.value);
    }

    // Shared "reject empty" UUID bind body — bind_uuid_pk and bind_uuid_where differ only in
    // which position rejected the value, so only the message differs.
    template <typename StmtType, typename ErrorType>
    [[nodiscard]] auto
    bind_uuid_reject_empty(StmtType& stmt, int param_index, const UUID& value, const char* empty_message)
            -> std::expected<void, ErrorType> {
        if (value.value.empty()) {
            return std::unexpected(ErrorType{-1, empty_message});
        }
        return validate_and_bind_uuid_text<StmtType, ErrorType>(stmt, param_index, value.value);
    }

    // UUID PK bind: reject empty (no auto-generation for primary keys).
    // PK UUIDs must be caller-supplied via UUID::generate() — they are never DB-generated.
    template <typename StmtType, typename ErrorType>
    [[nodiscard]] auto bind_uuid_pk(StmtType& stmt, int param_index, const UUID& value)
            -> std::expected<void, ErrorType> {
        return bind_uuid_reject_empty<StmtType, ErrorType>(
                stmt, param_index, value, "Primary key UUID must be explicitly set; auto-generation not allowed for PKs"
        );
    }

    // UUID WHERE/HAVING-position bind: reject empty, same rationale as bind_uuid_pk but for
    // a FILTER comparison rather than a key bind — the column being compared may or may not be
    // a primary key (#609), so the message doesn't claim it is.
    template <typename StmtType, typename ErrorType>
    [[nodiscard]] auto bind_uuid_where(StmtType& stmt, int param_index, const UUID& value)
            -> std::expected<void, ErrorType> {
        return bind_uuid_reject_empty<StmtType, ErrorType>(
                stmt,
                param_index,
                value,
                "UUID comparison value must be explicitly set; auto-generation not allowed in a WHERE/HAVING clause"
        );
    }

    // Forward declaration so bind_optional_value can recurse into bind_parameter_value.
    // Constrained on BindableType (#473) so an unsupported operand is rejected at this
    // boundary with a clear constraint message instead of deep inside the dispatcher.
    template <typename StmtType, typename ErrorType>
    [[nodiscard]] auto bind_parameter_value(StmtType& stmt, int param_index, const auto& value) noexcept
            -> std::expected<void, ErrorType>
        requires BindableType<std::decay_t<decltype(value)>>;

    // Bind a std::optional<T>: NULL if empty, otherwise recurse on the contained value.
    // Pulled out so the dispatcher carries one branch for "optional" rather than one + the
    // inner empty check.
    template <typename StmtType, typename ErrorType, typename Opt>
    [[nodiscard]] auto bind_optional_value(StmtType& stmt, int param_index, const Opt& value)
            -> std::expected<void, ErrorType> {
        if (!value.has_value()) {
            return stmt.bind_null(param_index);
        }
        return bind_parameter_value<StmtType, ErrorType>(stmt, param_index, *value);
    }

    // ---- Top-level dispatcher ---------------------------------------------------------
    // Generic parameter binding — unified implementation for WHERE and CRUD statements.
    // No dependency on entity type T; pure type dispatch on the value type. One branch
    // per storage class; each branch either calls a stmt.bind_* directly or delegates to
    // one of the helpers above.
    // chrono conversions / vector::resize can throw bad_alloc on the rare path;
    // accepted as terminate-on-OOM in the bind hot path (issue #262).
    template <typename StmtType, typename ErrorType>
    [[nodiscard]] auto bind_parameter_value(StmtType& stmt, int param_index, const auto& value) noexcept
            -> std::expected<void, ErrorType>
        requires BindableType<std::decay_t<decltype(value)>>
    {
        using ValueType = std::decay_t<decltype(value)>;
        if constexpr (is_optional_v<ValueType>) {
            return bind_optional_value<StmtType, ErrorType>(stmt, param_index, value);
        } else if constexpr (std::is_same_v<ValueType, bool>) {
            return bind_bool<StmtType, ErrorType>(stmt, param_index, value);
        } else if constexpr (is_integer_source_v<ValueType>) {
            return bind_int_like<ValueType, StmtType, ErrorType>(stmt, param_index, value);
        } else if constexpr (std::is_enum_v<ValueType>) {
            return bind_enum<ValueType, StmtType, ErrorType>(stmt, param_index, value);
        } else if constexpr (is_floating_source_v<ValueType>) {
            return bind_floating_like<ValueType, StmtType, ErrorType>(stmt, param_index, value);
        } else if constexpr (is_chrono_source_v<ValueType>) {
            return bind_chrono<ValueType, StmtType, ErrorType>(stmt, param_index, value);
        } else if constexpr (is_blob_source_v<ValueType>) {
            return bind_blob_like<ValueType, StmtType, ErrorType>(stmt, param_index, value);
        } else if constexpr (std::is_same_v<ValueType, UUID>) {
            return bind_uuid<StmtType, ErrorType>(stmt, param_index, value);
        } else {
            static_assert(is_text_source_v<ValueType>, "bind_parameter_value: BindableType arm exhaustion");
            return bind_text_value<ValueType, StmtType, ErrorType>(stmt, param_index, value);
        }
        // No trailing unsupported-type branch: the BindableType<> constraint (#473)
        // guarantees exactly one arm above matches, so an unbindable type is rejected
        // at the call site rather than reaching a runtime std::unexpected here.
    }

    // WHERE/HAVING-position parameter bind (#609): same dispatch as bind_parameter_value except a
    // UUID rejects an empty value instead of auto-generating one — auto-generation is only
    // meaningful in an INSERT/SET position, never in a filter comparison. Mirrors
    // BaseStatement::bind_pk_scalar's if-constexpr shape (#573, statements/base.cppm).
    // The else branch also covers std::optional<UUID> (falling through to the auto-generating
    // bind_optional_value -> bind_uuid): currently unreachable, since ExpressionVariant has no
    // ComparisonExpr<std::optional<T>>/InExpression<std::optional<T>> arm for any T, so no
    // filter-position operand can ever be optional. Revisit this branch if that changes.
    template <typename StmtType, typename ErrorType>
    [[nodiscard]] auto bind_filter_value(StmtType& stmt, int param_index, const auto& value) noexcept
            -> std::expected<void, ErrorType>
        requires BindableType<std::decay_t<decltype(value)>>
    {
        if constexpr (std::is_same_v<std::decay_t<decltype(value)>, UUID>) {
            return bind_uuid_where<StmtType, ErrorType>(stmt, param_index, value);
        } else {
            return bind_parameter_value<StmtType, ErrorType>(stmt, param_index, value);
        }
    }

} // namespace storm::orm::utilities

// Hash specialization for UUID to enable unordered_map<UUID, T*>. Hashes the parsed UUID, so values
// equal under operator== hash alike whatever their spelling (#922).
template <> struct std::hash<storm::orm::utilities::UUID> {
    [[nodiscard]] auto operator()(const storm::orm::utilities::UUID& uuid) const noexcept -> std::size_t {
        const auto parsed = uuids::uuid::from_string(uuid.value);
        return parsed ? std::hash<uuids::uuid>{}(*parsed) : std::hash<std::string_view>{}(uuid.value);
    }
};
