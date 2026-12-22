#include <gtest/gtest.h>
#include <clocale>
#include <meta>
#include <stdlib.h> // setenv/unsetenv/mkdtemp (POSIX, not in `import std;`)
#include <unistd.h> // mkdtemp on macOS

#include "test_db_helpers.h"

import storm;
import std;

#include "test_fixture.h" // NOSONAR cpp:S954 — must follow the imports

// ============================================================================
// #739 — PostgreSQL floating-point text must not depend on LC_NUMERIC
//
// PostgreSQL always sends and expects '.' as the decimal point. A program that
// calls setlocale() with a comma-decimal locale used to bind 1234.5 as "1234,5"
// (rejected by the server) and to read "1234.5" back as 1234 (silently wrong).
//
// Every test runs under a comma-decimal LC_NUMERIC against a live server.
// LocaleRow carries a DATE so its rows stay on the text result path (#600).
// ============================================================================

// Namespace scope, not anonymous: fields:: needs a namespace-scope model.
struct LocaleRow {
    [[= storm::primary]] int    id{};
    double                      dbl{};
    float                       flt{};
    std::optional<double>       opt_dbl;
    std::optional<float>        opt_flt;
    std::chrono::year_month_day day{std::chrono::year{2024} / std::chrono::March / std::chrono::day{17}};
};

namespace fields {
    inline constexpr auto LocaleRow = storm::fields_of<::LocaleRow>;
}

namespace {

    using PgConn = storm::db::postgresql::Connection;

    // Points LOCPATH (where glibc looks for locales) at `dir` for a scope.
    class ScopedLocpath {
      public:
        explicit ScopedLocpath(const std::string& dir) {
            if (const char* old = std::getenv("LOCPATH"); old != nullptr) { // NOLINT(concurrency-mt-unsafe)
                old_ = old;
            }
            ::setenv("LOCPATH", dir.c_str(), 1); // NOLINT(concurrency-mt-unsafe)
        }
        ~ScopedLocpath() {
            if (old_) {
                ::setenv("LOCPATH", old_->c_str(), 1); // NOLINT(concurrency-mt-unsafe)
            } else {
                ::unsetenv("LOCPATH"); // NOLINT(concurrency-mt-unsafe)
            }
        }
        ScopedLocpath(const ScopedLocpath&)                    = delete;
        auto operator=(const ScopedLocpath&) -> ScopedLocpath& = delete;
        ScopedLocpath(ScopedLocpath&&)                         = delete;
        auto operator=(ScopedLocpath&&) -> ScopedLocpath&      = delete;

      private:
        std::optional<std::string> old_;
    };

    // Switches LC_NUMERIC to a comma-decimal locale for a scope. An installed locale is
    // used when there is one. The storm-ci image has only C/POSIX, so there the locale is
    // compiled with glibc's localedef from a five-line source and found through LOCPATH.
    class CommaDecimalLocale {
      public:
        CommaDecimalLocale() : saved_(std::setlocale(LC_NUMERIC, nullptr)) {
            active_ = std::ranges::any_of(
                              std::array{"de_DE.UTF-8", "fr_FR.UTF-8", "ru_RU.UTF-8"},
                              [](const char* name) { return std::setlocale(LC_NUMERIC, name) != nullptr; }
                      ) ||
                      use_generated();
        }
        ~CommaDecimalLocale() {
            std::setlocale(LC_NUMERIC, saved_.c_str());
        }
        CommaDecimalLocale(const CommaDecimalLocale&)                    = delete;
        auto operator=(const CommaDecimalLocale&) -> CommaDecimalLocale& = delete;
        CommaDecimalLocale(CommaDecimalLocale&&)                         = delete;
        auto operator=(CommaDecimalLocale&&) -> CommaDecimalLocale&      = delete;

        // True only when the C library really writes a comma now.
        [[nodiscard]] auto active() const -> bool {
            return active_ && std::string_view{std::localeconv()->decimal_point} == ",";
        }

      private:
        static auto use_generated() -> bool {
            std::string dir = (std::filesystem::temp_directory_path() / "storm_locale_XXXXXX").string();
            if (::mkdtemp(dir.data()) == nullptr) {
                return false;
            }
            const ScopedLocpath locpath{dir};
            // The shell takes the directory from LOCPATH, so no path is pasted into the command.
            // -c: write the locale although the other categories are missing (exit status 1),
            // so success is judged by setlocale() below, not by the status.
            constexpr const char* kCommand =
                    R"(cd "$LOCPATH" && printf 'LC_NUMERIC\ndecimal_point "<U002C>"\nthousands_sep ""\ngrouping -1\n)"
                    R"(END LC_NUMERIC\n' >comma.src && localedef -c -i ./comma.src -f ANSI_X3.4-1968 ./storm_comma )"
                    R"(>/dev/null 2>&1)";
            std::ignore           = std::system(kCommand); // NOLINT(cert-env33-c,concurrency-mt-unsafe)
            const bool      found = std::setlocale(LC_NUMERIC, "storm_comma") != nullptr;
            std::error_code ignored;
            std::filesystem::remove_all(dir, ignored);
            return found;
        }

        std::string saved_;
        bool        active_ = false;
    };

    class PgLocaleDoublesTest : public StormTestFixture<LocaleRow, PgConn> {
      public:
        std::optional<CommaDecimalLocale> locale_;

        // Rows are created before the switch, so a read test sees only the read side.
        auto use_comma_locale() -> void {
            locale_.emplace();
            if (locale_->active()) {
                return;
            }
            // A silent skip in CI would leave #739 untested there: fail instead.
            if (std::getenv("CI") != nullptr) { // NOLINT(concurrency-mt-unsafe)
                FAIL() << "no comma-decimal locale and localedef could not build one";
            }
            GTEST_SKIP() << "no comma-decimal locale and localedef could not build one";
        }

        auto TearDown() -> void override {
            locale_.reset();
            StormTestFixture::TearDown();
        }

        static auto insert_row(double dbl, float flt) -> void {
            storm::QuerySet<LocaleRow, PgConn> qs;
            const auto                         inserted =
                    qs.insert(LocaleRow{.dbl = dbl, .flt = flt, .opt_dbl = -dbl, .opt_flt = -flt}).execute();
            ASSERT_TRUE(inserted.has_value()) << inserted.error().message();
        }

        static auto only_row() -> LocaleRow {
            const auto rows = storm::QuerySet<LocaleRow, PgConn>().select().execute();
            if (!rows.has_value() || rows->size() != 1U) {
                ADD_FAILURE() << "expected exactly one row";
                return {};
            }
            return *rows->begin();
        }

        // Steps `sql` to its single row on the default text result format; nullopt on failure.
        static auto text_row(std::string_view sql) -> std::optional<PgConn::Statement> {
            auto stmt = storm::db::DefaultConnection<PgConn>::get()->prepare(sql);
            if (!stmt.has_value() || !stmt->step().value_or(false)) {
                return std::nullopt;
            }
            return std::move(stmt.value());
        }

        // The text bind_double() sends for `value`, quoted as to_sql() shows it; "" on failure.
        static auto bound_text(double value) -> std::string {
            auto stmt = storm::db::DefaultConnection<PgConn>::get()->prepare("SELECT ?::float8");
            if (!stmt.has_value() || !stmt->bind_double(1, value).has_value()) {
                return {};
            }
            stmt->set_original_sql("?");
            return stmt->expanded_sql();
        }
    };

    TEST_F(PgLocaleDoublesTest, SelectReadsFractions) {
        ASSERT_NO_FATAL_FAILURE(insert_row(1234.5678901234567, 0.1F));
        ASSERT_NO_FATAL_FAILURE(use_comma_locale());
        if (IsSkipped()) {
            return;
        }
        const LocaleRow got = only_row();
        EXPECT_EQ(got.dbl, 1234.5678901234567);
        EXPECT_EQ(got.flt, 0.1F);
        EXPECT_EQ(got.opt_dbl, -1234.5678901234567);
        EXPECT_EQ(got.opt_flt, -0.1F);
    }

    TEST_F(PgLocaleDoublesTest, AggregatesReadFractions) {
        ASSERT_NO_FATAL_FAILURE(insert_row(1.5, 1.25F));
        ASSERT_NO_FATAL_FAILURE(insert_row(3.75, 1.25F));
        ASSERT_NO_FATAL_FAILURE(use_comma_locale());
        if (IsSkipped()) {
            return;
        }
        storm::QuerySet<LocaleRow, PgConn> qs;
        EXPECT_EQ(qs.avg<fields::LocaleRow.dbl>().execute().value(), 2.625);
        EXPECT_EQ(qs.min<fields::LocaleRow.dbl>().execute().value(), 1.5);
        EXPECT_EQ(qs.max<fields::LocaleRow.flt>().execute().value(), 1.25);
    }

    TEST_F(PgLocaleDoublesTest, InsertAndWhereBindWithPoint) {
        ASSERT_NO_FATAL_FAILURE(use_comma_locale());
        if (IsSkipped()) {
            return;
        }
        ASSERT_NO_FATAL_FAILURE(insert_row(1234.5678901234567, 0.1F));
        // Compared by the server, so a wrong value cannot cancel out on the way back.
        const auto stored =
                text_row(R"(SELECT "dbl" = 1234.5678901234567::float8 AND "flt" = 0.1::float4 FROM "localerow")");
        ASSERT_TRUE(stored.has_value());
        EXPECT_TRUE(stored->extract_bool(0));

        const auto found = storm::QuerySet<LocaleRow, PgConn>()
                                   .where(fields::LocaleRow.dbl == 1234.5678901234567)
                                   .select()
                                   .execute();
        ASSERT_TRUE(found.has_value()) << found.error().message();
        EXPECT_EQ(found->size(), 1U);
    }

    // The bound text stays what "%.17g" writes in the C locale (to_sql() shows it).
    TEST_F(PgLocaleDoublesTest, BoundTextKeeps17Digits) {
        ASSERT_NO_FATAL_FAILURE(use_comma_locale());
        if (IsSkipped()) {
            return;
        }
        using Limits = std::numeric_limits<double>;
        EXPECT_EQ(bound_text(1234.5), "'1234.5'");
        EXPECT_EQ(bound_text(0.1), "'0.10000000000000001'");
        EXPECT_EQ(bound_text(-1e300), "'-1.0000000000000001e+300'");
        EXPECT_EQ(bound_text(1e-5), "'1.0000000000000001e-05'");
        EXPECT_EQ(bound_text(-Limits::max()), "'-1.7976931348623157e+308'");
        EXPECT_EQ(bound_text(Limits::denorm_min()), "'4.9406564584124654e-324'");
        EXPECT_EQ(bound_text(-0.0), "'-0'");
        EXPECT_EQ(bound_text(-Limits::infinity()), "'-inf'");
        EXPECT_EQ(bound_text(-Limits::quiet_NaN()), "'nan'");
    }

    TEST_F(PgLocaleDoublesTest, InfinityAndNanRoundTrip) {
        ASSERT_NO_FATAL_FAILURE(use_comma_locale());
        if (IsSkipped()) {
            return;
        }
        using DoubleLimits = std::numeric_limits<double>;
        using FloatLimits  = std::numeric_limits<float>;
        ASSERT_NO_FATAL_FAILURE(insert_row(DoubleLimits::infinity(), FloatLimits::infinity()));
        const LocaleRow inf = only_row();
        EXPECT_EQ(inf.dbl, DoubleLimits::infinity());
        EXPECT_EQ(inf.flt, FloatLimits::infinity());
        EXPECT_EQ(inf.opt_dbl, -DoubleLimits::infinity());
        EXPECT_EQ(inf.opt_flt, -FloatLimits::infinity());

        ASSERT_TRUE((storm::QuerySet<LocaleRow, PgConn>().erase_all().execute().has_value()));
        // insert_row() also stores the negated value: a NaN with the sign bit set, which
        // std::to_chars spells "-nan(ind)" and PostgreSQL must never be sent.
        ASSERT_NO_FATAL_FAILURE(insert_row(DoubleLimits::quiet_NaN(), FloatLimits::quiet_NaN()));
        const LocaleRow nan = only_row();
        EXPECT_TRUE(std::isnan(nan.dbl));
        EXPECT_TRUE(std::isnan(nan.flt));
        EXPECT_TRUE(nan.opt_dbl.has_value() && std::isnan(*nan.opt_dbl));
        EXPECT_TRUE(nan.opt_flt.has_value() && std::isnan(*nan.opt_flt));
    }

    // Text that is no number, or is outside the target type's range, reads as strtod()/
    // strtof() read it: 0 for no number, a numeric prefix, +-infinity or 0 out of range.
    TEST_F(PgLocaleDoublesTest, UnusualTextReadsAsBefore) {
        ASSERT_NO_FATAL_FAILURE(use_comma_locale());
        if (IsSkipped()) {
            return;
        }
        constexpr double kInf   = std::numeric_limits<double>::infinity();
        const auto       values = text_row(
                "SELECT ''::text, 'abc'::text, NULL::float8, '1.5abc'::text, 1e400::numeric, -1e400::numeric, "
                      "1e-400::numeric, 5e-324::float8, 1e39::float8, 1e-60::float8"
        );
        ASSERT_TRUE(values.has_value());
        EXPECT_EQ(values->extract_double(0), 0.0);
        EXPECT_EQ(values->extract_float(0), 0.0F);
        EXPECT_EQ(values->extract_double(1), 0.0);
        EXPECT_EQ(values->extract_double(2), 0.0);
        EXPECT_EQ(values->extract_double(3), 1.5);
        EXPECT_EQ(values->extract_float(3), 1.5F);
        EXPECT_EQ(values->extract_double(4), kInf);
        EXPECT_EQ(values->extract_double(5), -kInf);
        EXPECT_EQ(values->extract_double(6), 0.0);
        EXPECT_EQ(values->extract_double(7), std::numeric_limits<double>::denorm_min());
        EXPECT_EQ(values->extract_float(8), std::numeric_limits<float>::infinity());
        EXPECT_EQ(values->extract_float(9), 0.0F);
    }

} // namespace
