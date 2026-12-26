#pragma once

// IMPORTANT: Include this file AFTER `import storm;` and `import std;`.
// The [[= storm::primary]] attribute requires the storm module
// to be imported before this struct is compiled. std::string is supplied by the
// preceding `import std;` — a textual <string> here would be re-pulled after the
// module and trip a redeclaration error (COMPILER_ISSUES §9, Finding B).
// The fields:: block below needs std::meta, which `import std;` does not export:
// every harness #includes <meta> BEFORE its imports, so the include here is the
// no-op re-include of an already-included header, never a first textual pull.

#include <meta>

struct FuzzModel {
    [[= storm::primary]] int id{};
    std::string name;
    int value{};
};

// The types FuzzModel has no column of (fuzz_where_double, fuzz_where_bool, fuzz_where_int64).
struct FuzzScalarModel {
    [[= storm::primary]] int id{};
    double real{};
    float single{};
    bool flag{};
    std::int64_t big{};
};

// Field selectors (#518): fields::FuzzModel.name / fields::FuzzModel.value.
namespace fields {
struct FuzzModelT;
consteval { std::meta::define_aggregate(^^FuzzModelT, storm::field_specs_for(^^FuzzModel)); }
inline constexpr FuzzModelT FuzzModel{};
struct FuzzScalarModelT;
consteval { std::meta::define_aggregate(^^FuzzScalarModelT, storm::field_specs_for(^^FuzzScalarModel)); }
inline constexpr FuzzScalarModelT FuzzScalarModel{};
} // namespace fields

// NOLINTBEGIN(modernize-use-trailing-return-type,bugprone-unused-return-value,cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)

using storm::QuerySet;
using storm::db::DefaultConnection;
using storm::orm::schema::SchemaStatement;

/// Common DB initialisation — call from LLVMFuzzerInitialize().
/// @return 0 (libFuzzer convention; failures are non-fatal here).
inline int fuzz_init_db() {
    auto result = DefaultConnection<>::set(":memory:");
    if (!result.has_value()) {
        return 0;
    }
    const auto &conn = DefaultConnection<>::get();
    (void)SchemaStatement<FuzzModel>::create_table_if_not_exists(conn);
    return 0;
}

// NOLINTEND(modernize-use-trailing-return-type,bugprone-unused-return-value,cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)
