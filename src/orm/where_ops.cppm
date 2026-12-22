// Operator vocabulary of the WHERE/HAVING expression system: the comparison and logical
// operator enums, their SQL spellings, the LIKE forms with literal-pattern escaping (#950), and
// the one text join the expression nodes share.
// Split out of where.cppm purely to keep that file under its line budget (as
// where_operand.cppm was) — no dependency reason; where.cppm re-exports this module, so
// importers are unchanged and everything stays in the storm::orm::where namespace.

export module storm_orm_where_ops;

import std;

export namespace storm::orm::where {

    // Comparison operators
    enum class CompOp : std::uint8_t { Equal, NotEqual, Greater, GreaterEqual, Less, LessEqual };

    constexpr auto comp_op_to_sql(CompOp op) noexcept -> std::string_view {
        using enum CompOp;
        switch (op) {
        case Equal:
            return " = ";
        case NotEqual:
            return " != ";
        case Greater:
            return " > ";
        case GreaterEqual:
            return " >= ";
        case Less:
            return " < ";
        case LessEqual:
            return " <= ";
        }
        return " = "; // LCOV_EXCL_LINE - unreachable: all enum values handled above
    }

    // Logical operators. Not is unary: its LogicalExpr has no left operand. A value here rather than
    // a node type of its own, because each ExpressionVariant alternative costs compile time (#798).
    enum class LogicalOp : std::uint8_t { And, Or, Not };

    constexpr auto logical_op_to_sql(LogicalOp op) noexcept -> std::string_view {
        switch (op) {
        case LogicalOp::And:
            return " AND ";
        case LogicalOp::Or:
            return " OR ";
        case LogicalOp::Not:
            return "NOT ";
        }
        return " AND "; // LCOV_EXCL_LINE - unreachable: all enum values handled above
    }

    // How a LikeExpr spells its SQL. One field, not a new ExpressionVariant alternative per form:
    // each alternative costs compile time in every TU.
    enum class LikeKind : std::uint8_t {
        Pattern,         // like(): `col LIKE ?`, the operand is a LIKE pattern as given
        CaseInsensitive, // ilike() (#814): `lower(col) LIKE lower(?)`. The expression layer has no
                         // dialect, so one portable spelling stands in for PostgreSQL's ILIKE
        Literal,         // startswith()/endswith()/contains() (#950): `col LIKE ? ESCAPE '!'`, the
                         // operand built by literal_like_pattern
    };

    // The escape character of LikeKind::Literal. Not a backslash: that is PostgreSQL's default LIKE
    // escape and an escape inside E'...' strings, and a `!` is neither, so the quoted literal means
    // the same on both backends whatever standard_conforming_strings says.
    inline constexpr char             like_escape_char = '!';
    inline constexpr std::string_view literal_like_sql = " LIKE ? ESCAPE '!'";
    static_assert(literal_like_sql[literal_like_sql.size() - 2] == like_escape_char);

    // Where the literal text sits in the value: at its start, its end, or anywhere.
    enum class LiteralMatch : std::uint8_t { StartsWith, EndsWith, Contains };

    // The LIKE pattern that matches `text` as plain characters at `match`: every %, _ and escape
    // character in it is preceded by the escape character, then a % covers the free side(s).
    // An empty `text` yields only %s, which match every non-NULL value.
    [[nodiscard]] inline auto literal_like_pattern(std::string_view text, LiteralMatch match) -> std::string {
        std::string pattern;
        pattern.reserve(text.size() + 2);
        if (match != LiteralMatch::StartsWith) {
            pattern += '%';
        }
        for (const char ch : text) {
            if (ch == '%' || ch == '_' || ch == like_escape_char) {
                pattern += like_escape_char;
            }
            pattern += ch;
        }
        if (match != LiteralMatch::EndsWith) {
            pattern += '%';
        }
        return pattern;
    }

    // "<name><suffix>" — e.g. with_suffix("age", " LIKE ?"). Appends rather than
    // std::format: one std::format call reachable from an importing TU makes it generate
    // the whole formatting stack (scripts/ci/check_no_std_format.py).
    [[nodiscard]] inline auto with_suffix(std::string_view name, std::string_view suffix) -> std::string {
        std::string sql{name};
        sql += suffix;
        return sql;
    }

    // "(<left><op><right>)" — the one spelling of a logical node's text, shared by the plain
    // and the JOIN-qualified visitors. `left` is empty for NOT: "(NOT <right>)". SQL's NOT binds
    // looser than every predicate a leaf emits and a logical operand has its own parentheses, so
    // the operand needs none added here. Appends for the same reason as with_suffix.
    [[nodiscard]] inline auto parenthesised(std::string_view left, std::string_view op, std::string_view right)
            -> std::string {
        std::string sql;
        sql.reserve(left.size() + op.size() + right.size() + 2);
        sql += '(';
        sql += left;
        sql += op;
        sql += right;
        sql += ')';
        return sql;
    }

} // namespace storm::orm::where
