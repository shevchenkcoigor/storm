/**
 * @file fuzz_blob.cpp
 * @brief libFuzzer harness — BLOB columns, checked against raw SQL (#120).
 *
 * Each input writes 1-8 rows with a std::vector<std::uint8_t> and a std::optional of one through
 * Storm and through hand-written SQL, and compares the two databases, byte for byte, after every
 * write: insert(obj) for the first rows, insert(span) for the rest, then update(obj), update(span)
 * and where().update<cols...>(). A blob is empty, made of NULs and other bytes text handling could
 * change, or any bytes; an empty one must be stored as x'', not as NULL (#881).
 *
 * It then reads every row back and runs the filters a BLOB column has: is_null(), is_not_null(), ==
 * and != std::nullopt, on the optional one. There is no comparison with a blob (#997).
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

struct FuzzBlobModel {
    [[= storm::primary_assigned]] int        id{};
    std::vector<std::uint8_t>                data;
    std::optional<std::vector<std::uint8_t>> maybe;
};

// Field selectors (#518). The two-line form, like fuzz_models.h.
namespace fields {
    struct FuzzBlobModelT;
    consteval {
        std::meta::define_aggregate(^^FuzzBlobModelT, storm::field_specs_for(^^FuzzBlobModel));
    }
    inline constexpr FuzzBlobModelT FuzzBlobModel{};
} // namespace fields

template <> struct fuzz_where::Table<FuzzBlobModel> {
    static constexpr std::string_view INSERT =
            R"(INSERT INTO "fuzzblobmodel" ("id", "data", "maybe") VALUES (?, ?, ?))";
    static constexpr std::string_view UPDATE =
            R"(UPDATE "fuzzblobmodel" SET "data" = ?2, "maybe" = ?3 WHERE "id" = ?1)";
    static constexpr std::string_view SELECT = R"(SELECT "id", "data", "maybe" FROM "fuzzblobmodel" WHERE )";
    static auto                       columns() -> std::vector<std::string> {
        return {"id", "data", "maybe"};
    }
    static auto values(const FuzzBlobModel& row) -> std::vector<RawValue> {
        return {to_raw(row.id), to_raw(row.data), to_raw(row.maybe)};
    }
};

namespace {

    using Model = FuzzBlobModel;

    // Empty (one in four), bytes from a short alphabet (one in four), or any bytes; up to 48 of them.
    auto read_blob(fuzz_oracle::ByteReader& in) -> std::vector<std::uint8_t> {
        static constexpr auto ALPHABET = std::to_array<std::uint8_t>({0x00, 0x00, 0x01, 0x27, 0x5C, 0x78, 0x80, 0xFF});
        const int             kind     = in.u8() % 4;
        if (kind == 0) {
            return {};
        }
        const std::string         bytes = in.bytes(48);
        std::vector<std::uint8_t> blob(bytes.begin(), bytes.end());
        if (kind == 1) {
            for (std::uint8_t& byte : blob) {
                byte = ALPHABET[byte % ALPHABET.size()];
            }
        }
        return blob;
    }

    auto read_row(fuzz_oracle::ByteReader& in, int id) -> Model {
        Model row{.id = id, .data = read_blob(in)};
        if (in.boolean()) {
            row.maybe = read_blob(in);
        }
        return row;
    }

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    fuzz_oracle::ByteReader in(data, size);
    const int               count   = 1 + (in.u8() % 8);
    const std::size_t       singles = in.u8() % (count + 1);
    std::vector<Model>      rows;
    for (int id = 1; id <= count; ++id) {
        rows.push_back(read_row(in, id));
    }
    const auto dbs = fuzz_where::open_inserted(rows, singles);

    const auto& f       = fields::FuzzBlobModel;
    const auto  changed = [&] { return read_row(in, 1 + (in.u8() % count)); };
    fuzz_where::check_updates(dbs, changed, [&](const Model& obj) {
        return storm::QuerySet<Model>().where(f.id == obj.id).update<f.data, f.maybe>(obj).execute();
    });

    fuzz_where::check_select(dbs, {f.id >= 1, R"("id" >= ?)", {fuzz_oracle::to_raw(1)}}); // every row
    for (int op = 0; op < fuzz_oracle::NULL_TESTS; ++op) {
        fuzz_where::check_select(dbs, fuzz_oracle::null_test(f.maybe, R"("maybe")", op));
    }
    return 0;
}

// NOLINTEND(modernize-use-trailing-return-type,cppcoreguidelines-avoid-magic-numbers,readability-magic-numbers)
