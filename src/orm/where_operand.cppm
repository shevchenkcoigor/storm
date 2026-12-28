module;
#ifdef STORM_CLANG_TIDY
#include <meta> // clang-tidy segfaults on a TU without a textual <meta> (#756); the real build never defines this
#endif

// Column-type-aware operand normalization for WHERE/HAVING (#622): normalize_operand only ever
// saw the OPERAND's type, so a string-spelled filter (`== ""`, or the YAML/JSON
// query_builder.hpp path — its typed_value_as has no storm::UUID branch) against a storm::UUID
// column bypassed #609's empty/malformed-UUID rejection entirely. Split into its own leaf
// module (mirrors field_attr.cppm) purely to keep where.cppm under its line budget — no
// dependency reason; everything here stays in the storm::orm::where namespace.

export module storm_orm_where_operand;

import std;
import storm_std_meta;

import storm_orm_utilities;
import storm_orm_field_attr; // is_fk_field/is_primary_member — FK-target PK resolution

export namespace storm::orm::where {

    // A type that holds plain text, as a column or as an operand (a decayed string literal is a
    // const char*). storm::UUID converts to std::string_view too, but has its own rules.
    template <typename T>
    concept PlainText = std::convertible_to<T, std::string_view> && !std::same_as<T, utilities::UUID>;

    // Normalize a comparison operand to the type stored in ExpressionVariant. The node can
    // outlive the operand source buffer (#352), so string_view/const char*/char[] operands are
    // copied into an owning std::string, and a std::filesystem::path as the text INSERT binds for
    // it (#1049). UUID is excluded from that fold (#609) so it keeps
    // ComparisonExpr<UUID>'s own bind dispatch. Enum -> int, or int64_t when its underlying
    // type's range does not fit int (wider than int, or 32-bit unsigned) — the width rule
    // bind_enum uses for the stored value (utilities::enum_stored_as_int64_v, #923, #973);
    // narrow ints fold to int, unsigned int and 64-bit types to int64_t (#407, #729); bool
    // keeps its own arm; everything else is decayed.
    template <typename V>
        requires utilities::BindableType<std::decay_t<V>>
    [[nodiscard]] auto normalize_operand(V&& value) {
        using D = std::decay_t<V>;
        if constexpr (std::is_enum_v<D>) {
            using Underlying = std::underlying_type_t<D>;
            if constexpr (utilities::enum_stored_as_int64_v<D>) {
                return static_cast<std::int64_t>(static_cast<Underlying>(value));
            } else {
                return static_cast<int>(static_cast<Underlying>(value));
            }
        } else if constexpr (!std::is_same_v<D, bool> && utilities::is_int64_source_v<D>) {
            return static_cast<std::int64_t>(value);
        } else if constexpr (!std::is_same_v<D, bool> && utilities::is_int_source_v<D>) {
            return static_cast<int>(value);
        } else if constexpr (PlainText<D> && !std::is_same_v<D, std::string>) {
            return std::string(std::string_view(std::forward<V>(value)));
        } else if constexpr (std::is_same_v<D, std::filesystem::path>) {
            return value.string();
        } else {
            return D{std::forward<V>(value)};
        }
    }

    // `value` as the int64_t count a Column (a std::chrono::duration with an integer rep) stores, in
    // the column's unit (#1049). A count outside int64_t becomes the nearest limit: chrono's own
    // conversion overflows there, so `ms_column <= seconds::max()` compared with -1000. Every step is
    // checked before the cast, so no input is undefined behaviour.
    template <typename Column, typename Rep, typename Period>
        requires utilities::is_integer_duration_v<Column>
    [[nodiscard]] constexpr auto stored_duration_count(std::chrono::duration<Rep, Period> value) -> std::int64_t {
        using Limits = std::numeric_limits<std::int64_t>;
        // operand_fits_column admits only a lossless conversion: a whole number of column units per tick.
        constexpr std::int64_t units = std::ratio_divide<Period, typename Column::period>::num;
        const auto             count = +value.count(); // + : the std::cmp_* functions reject a char rep
        if (std::cmp_greater(count, Limits::max() / units)) {
            return Limits::max();
        }
        if (std::cmp_less(count, Limits::min() / units)) {
            return Limits::min();
        }
        return static_cast<std::int64_t>(count) * units;
    }

    // The same for a Column with a floating rep, which stores a floating count (#1065). The count is
    // computed in the type chrono compares the two durations in, so 100ms against a float column is
    // 0.1F, the number the column holds, and not 0.1.
    template <typename Column, typename Rep, typename Period>
        requires utilities::is_floating_duration_v<Column>
    [[nodiscard]] constexpr auto stored_duration_count(std::chrono::duration<Rep, Period> value) -> double {
        using Count = std::common_type_t<typename Column::rep, Rep>;
        return static_cast<double>(std::chrono::duration<Count, typename Column::period>(value).count());
    }

    // Converts a UUID-constructible operand (string/string_view/const char*) to the COLUMN's own
    // type first when that column is a (nullable) storm::UUID, then defers to normalize_operand
    // — closes #622. An operand already spelled as storm::UUID is untouched (falls straight to
    // normalize_operand, same as before). A duration operand becomes the count in the COLUMN's
    // unit, which is what the column stores (stored_duration_count, #1049) — a double for a floating
    // rep (#1065), otherwise an int64_t whatever the column's rep, so a value too large for a narrow
    // rep is not cut to one that matches another row, and one too large for int64_t becomes its
    // nearest limit.
    // ColumnType is the column's resolved type (see
    // ComparisonColumnType below), passed explicitly by callers in where.cppm.
    template <typename ColumnType, typename V>
        requires utilities::BindableType<std::decay_t<V>>
    [[nodiscard]] auto normalize_column_operand(V&& value) {
        using D         = std::decay_t<V>;
        using Unwrapped = utilities::optional_inner_type_t<std::remove_cvref_t<ColumnType>>;
        if constexpr (std::is_same_v<Unwrapped, utilities::UUID> && !std::is_same_v<D, utilities::UUID> &&
                      std::is_constructible_v<utilities::UUID, V>) {
            return normalize_operand(utilities::UUID(std::forward<V>(value)));
        } else if constexpr (utilities::is_chrono_duration_v<Unwrapped> && utilities::is_chrono_duration_v<D>) {
            return stored_duration_count<Unwrapped>(value);
        } else {
            return normalize_operand(std::forward<V>(value));
        }
    }

    // An integer operand. Not plain char, though char is stored as one: '5' is 53. bool and enums
    // are not integers here either (is_integer_source_v has neither).
    template <typename T>
    concept IntegerOperand = utilities::is_integer_source_v<T> && !std::same_as<T, char>;

    // A storm::full_unsigned column (#436) stores zero-padded 20-digit TEXT (SQLite) /
    // NUMERIC(20,0) (PG), so a WHERE/HAVING operand against it must bind that same text (#924):
    // folded to int64_t like any other uint64 operand, it compared INTEGER 5 with
    // '00000000000000000005' on SQLite (no match; range operators compared the wrong text) and
    // wrapped every value above INT64_MAX negative on both backends. The annotation, not the
    // type, decides — a signed_storage member is std::uint64_t too.
    template <std::meta::info MemberInfo>
    concept FullUnsignedColumn = storm::meta::has_full_unsigned_attr(MemberInfo);

    // The operands such a column accepts: an unsigned integer, which converts to the stored
    // std::uint64_t losslessly. A signed operand is rejected rather than converted — a negative
    // value would wrap to a huge one — as are bool and the character types (is_integer_source_v
    // has neither, except plain char, whose signedness is per platform), floating and text.
    template <typename V>
    concept FullUnsignedOperand = IntegerOperand<std::remove_cvref_t<V>> && std::is_unsigned_v<std::remove_cvref_t<V>>;

    // An operand is acceptable for MemberInfo's column as far as full_unsigned is concerned:
    // any operand for an ordinary column, an unsigned integer for a full_unsigned one.
    template <std::meta::info MemberInfo, typename V>
    concept FullUnsignedOperandFor = !FullUnsignedColumn<MemberInfo> || FullUnsignedOperand<V>;

    // The member whose storage an FK member's column copies: the target's primary key (its first part
    // for a composite one). nullopt when the target has no primary key.
    template <std::meta::info MemberInfo>
        requires(storm::meta::is_fk_field(MemberInfo))
    consteval auto fk_target_key() -> std::optional<std::meta::info> {
        using RelatedType =
                utilities::optional_inner_type_t<std::remove_cvref_t<typename[:std::meta::type_of(MemberInfo):]>>;
        for (const std::meta::info member : storm::meta::data_members_of_v<RelatedType>) {
            if (storm::meta::is_primary_member(member)) {
                return member;
            }
        }
        return std::nullopt;
    }

    // Operand type for in() (#610): a plain member's declared type with std::optional unwrapped
    // (#625), or — for a single-column FK member — the FK TARGET's primary-key type (FieldType
    // is the RELATED MODEL struct, which normalize_operand can never bind). Reimplements find_fk_primary_key's lookup
    // (base.cppm) locally — importing storm_orm_statements_base back would be a module cycle
    // — but does NOT recurse when the target's PK is itself an FK (base's bind_one_pk_part
    // does; no in-tree model has that shape). Returns nullopt for an FK target with no PK at
    // all (ValidForeignKey, #474, can't gate this for the same cycle reason); HasInTargetType
    // below turns that into a clean rejection instead of an unguarded splice. `if constexpr`,
    // not a ternary: the untaken branch would still need nonstatic_data_members_of to
    // type-check on a non-class FieldType (e.g. int).
    template <std::meta::info MemberInfo> consteval auto in_target_pk_info() -> std::optional<std::meta::info> {
        if constexpr (storm::meta::is_fk_field(MemberInfo)) {
            constexpr std::optional<std::meta::info> key = fk_target_key<MemberInfo>();
            return key.has_value() ? std::optional{std::meta::type_of(*key)} : std::nullopt;
        } else {
            // Unwrap std::optional exactly as the FK branch above already does (#625). A
            // nullable column's IN operands are its INNER type: ExpressionVariant has no
            // InExpression<std::optional<T>> arm for any T, so returning the declared type
            // verbatim named an arm that does not exist and hard-errored inside
            // make_shared<ExpressionVariant> instead of failing at in()'s requires-clause.
            // `^^` of a local alias — this branch must yield a type reflection (an info), not
            // a value.
            using FieldT =
                    utilities::optional_inner_type_t<std::remove_cvref_t<typename[:std::meta::type_of(MemberInfo):]>>;
            return ^^FieldT;
        }
    }

    // Gate checked BEFORE InTargetType is named, so a composite (or PK-less) FK target fails
    // in()'s requires-clause cleanly instead of substituting a splice of nullopt.
    template <std::meta::info MemberInfo>
    concept HasInTargetType = in_target_pk_info<MemberInfo>().has_value();

    template <std::meta::info MemberInfo> using InTargetType = typename[:in_target_pk_info<MemberInfo>().value():];

    // The column's own type for comparison purposes (#622): a plain member's declared type, or —
    // for a single-column FK member — the FK TARGET's primary-key type, reusing in_target_pk_info
    // above (#610's lookup for in()). Falls back to the member's own declared type when the
    // target has no resolvable single PK, so Field/CollatedField still instantiate for every
    // member (comparison methods stay gated by ComparableOperand separately).
    //
    // Since #625 the non-FK branch unwraps std::optional, so this now always yields an unwrapped
    // type. That is a no-op for every consumer — normalize_column_operand's `Unwrapped` alias,
    // ColumnValueType and OrderedColumnType each apply optional_inner_type_t themselves, which is
    // idempotent — so the comparison path is unchanged. Note the FALLBACK branch below still
    // returns the declared type verbatim; it is reached only when HasInTargetType is false — an FK
    // to a composite or PK-less target, whose declared type may still be std::optional<Model>.
    // Every consumer unwraps that itself, so do not add one that assumes an unwrapped type here.
    template <std::meta::info MemberInfo> consteval auto comparison_column_info() -> std::meta::info {
        if constexpr (HasInTargetType<MemberInfo>) {
            return in_target_pk_info<MemberInfo>().value();
        } else {
            return std::meta::type_of(MemberInfo);
        }
    }
    template <std::meta::info MemberInfo> using ComparisonColumnType = typename[:comparison_column_info<MemberInfo>():];

    // The column's comparison type with std::optional unwrapped: what the column gates test.
    template <std::meta::info MemberInfo>
    using ColumnValueType = utilities::optional_inner_type_t<std::remove_cvref_t<ComparisonColumnType<MemberInfo>>>;

    // A column type (nullable or not) that >, >=, <, <= and between() apply to. storm::UUID is
    // equality/IN only (#609/#407), and so is bool (#997). Shared by OrderableOperand and the YAML
    // query builder's ValidOperator, which has only the field's type.
    template <typename Column>
    concept OrderedColumnType =
            !std::same_as<utilities::optional_inner_type_t<std::remove_cvref_t<Column>>, utilities::UUID> &&
            !std::same_as<utilities::optional_inner_type_t<std::remove_cvref_t<Column>>, bool>;

    // Which operand types a column of type Column takes (#997). The operand is bound as its own
    // type, so a mismatch used to reach the database: `int_col == "old"` matched nothing on SQLite
    // and failed on PostgreSQL. A duration must convert to the column's unit implicitly, which chrono
    // allows only without loss (2min to seconds, not 500ms), and a UUID column takes a UUID or text,
    // not nullptr (#1049). No other column type has a comparison: a BLOB column takes no operand.
    template <typename Column, typename Operand> consteval auto operand_fits_column() -> bool {
        if constexpr (std::same_as<Column, bool> || std::is_enum_v<Column> || utilities::is_chrono_text_v<Column>) {
            return std::same_as<Operand, Column>;
        } else if constexpr (utilities::is_integer_source_v<Column>) {
            return IntegerOperand<Operand> || std::same_as<Operand, Column>; // the latter: char against char
        } else if constexpr (utilities::is_floating_source_v<Column>) {
            return IntegerOperand<Operand> || utilities::is_floating_source_v<Operand>;
        } else if constexpr (PlainText<Column>) {
            return PlainText<Operand>;
        } else if constexpr (utilities::is_chrono_duration_v<Column>) {
            return utilities::is_chrono_duration_v<Operand> && std::convertible_to<Operand, Column>;
        } else if constexpr (std::same_as<Column, std::filesystem::path>) {
            return std::same_as<Operand, Column> || PlainText<Operand>;
        } else if constexpr (std::same_as<Column, utilities::UUID>) {
            return std::same_as<Operand, Column> ||
                   (PlainText<Operand> && std::constructible_from<utilities::UUID, Operand>);
        } else {
            return false;
        }
    }

    // The operand's type fits MemberInfo's column — for an FK member, the related model's key.
    // Shared by in() and the comparison operators, so both take the same operands.
    template <std::meta::info MemberInfo, typename V>
    concept OperandFitsColumn = operand_fits_column<ColumnValueType<MemberInfo>, std::decay_t<V>>();

    // Per-operand gate for in(): the value fits the column and converts to its type. Narrowing
    // between INTEGER widths stays allowed, matching make_member_in_expr's documented truncate-on-overflow
    // tradeoff (#610) — except on a full_unsigned column, which takes an unsigned integer only (#924).
    template <std::meta::info MemberInfo, typename V>
    concept InOperandFor = std::constructible_from<InTargetType<MemberInfo>, V> && OperandFitsColumn<MemberInfo, V> &&
                           FullUnsignedOperandFor<MemberInfo, V>;

    // The value a WHERE/HAVING comparison against MemberInfo's column stores and binds: the
    // stored text for a full_unsigned column (#924), otherwise normalize_column_operand against
    // the column's own (FK-target-aware) type (#622).
    template <std::meta::info MemberInfo, typename V>
        requires utilities::BindableType<std::decay_t<V>>
    [[nodiscard]] auto normalize_member_operand(V&& value) {
        if constexpr (FullUnsignedColumn<MemberInfo>) {
            return utilities::full_unsigned_text(static_cast<std::uint64_t>(value));
        } else {
            return normalize_column_operand<ComparisonColumnType<MemberInfo>>(std::forward<V>(value));
        }
    }

    // A storm::raw_bits column (#1051), or an FK column holding a copy of a raw_bits key: it stores
    // the bits of any unsigned 64-bit value, so an operand is bound the same way.
    template <std::meta::info MemberInfo> consteval auto is_raw_bits_column() -> bool {
        if constexpr (storm::meta::is_fk_field(MemberInfo)) {
            constexpr std::optional<std::meta::info> key = fk_target_key<MemberInfo>();
            return key.has_value() && storm::meta::has_raw_bits_attr(*key);
        } else {
            return storm::meta::has_raw_bits_attr(MemberInfo);
        }
    }

    // True when an operand against MemberInfo's column would turn negative as an int64_t (#1051). An
    // expression cannot report an error, so it carries this answer to the bind, which does.
    template <std::meta::info MemberInfo, typename V>
    [[nodiscard]] constexpr auto operand_exceeds_int64([[maybe_unused]] const V& value) noexcept -> bool {
        if constexpr (is_raw_bits_column<MemberInfo>()) {
            return false;
        } else {
            return utilities::exceeds_int64(value);
        }
    }

} // namespace storm::orm::where
