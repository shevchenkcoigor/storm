# Compile-Time SQL Generation

Storm ORM generates SQL at compile-time using ConstexprString, eliminating runtime SQL construction overhead.

## ConstexprString Utility

Fixed-capacity compile-time string builder (simplified):

```cpp
template <size_t N>
struct ConstexprString {
    std::array<char, N> data{};
    size_t len = 0;

    consteval auto append(std::string_view str) -> ConstexprString& {
        for (char c : str) {
            data[len++] = c;
        }
        return *this;
    }
};
```

### Capacity: sized from the text, overflow is a compile error (#727)

A `ConstexprString<N>` holds at most `N - 1` characters plus the terminator. Writing
more is a **compile error**: every append goes through one check that calls the
deliberately non-`constexpr` `utilities::constexpr_string_capacity_exceeded()`, and
a call to it during constant evaluation is ill-formed, so the build fails with a
diagnostic naming that function. (It used to drop the extra characters silently,
which shipped cut-off SQL — the INSERT VALUES list of a ~170-column model, a long
`ON CONFLICT` target, a wide aggregate.) The capacity depends on the text, not on a
type, so a `requires`-clause cannot express it; this is the constant-evaluation
equivalent.

For a new or touched buffer, do not pick a capacity by hand. Write the SQL with a
sink-agnostic writer (a template over the buffer that only calls `.append(const char*)`,
`.append(std::string_view)` and `.append_uint(n)`), and size the buffer from the writer
itself:

```cpp
template <typename Buf> static consteval void write_target(Buf& out) { /* out.append(...) */ }

static consteval auto build_target() {
    // Runs write_target against utilities::LengthCounter, then into a
    // ConstexprString<counted + 1>.
    return utilities::write_exact<[](auto& buf) { write_target(buf); }>();
}
```

`utilities::LengthCounter` is the one counting sink (schema.cppm's former
`detail::ClauseSizer` and join_grammar's `RelationColumnsSizer` were merged into it in
#727). A writer that needs a runtime argument (the junction DDL's `member`/`action`)
runs it against a `LengthCounter` directly, as `junction_sql_size` does.

Some older sites are still sized by hand or with slack: `update_grammar.cppm`'s full
UPDATE text, the `join.cppm` sites padded with `sql_len::SMALL_BUFFER`, `distinct.cppm`
and `field_names.cppm` (`+ 10`), `schema.cppm`'s `INDEX_SQL_BUFFER`, and the sites that
run a `LengthCounter` by hand and then declare their own `ConstexprString`. They cannot
ship truncated SQL (overflow is a compile error), but they are not `write_exact` yet.

## Compile-Time SQL Generation

Generate SQL during compilation:

```cpp
// Simplified sketch of InsertGrammar (src/orm/statements/insert_grammar.cppm, #671):
// the real builder is build_insert_sql_array_impl<bool> -> insert_sql_array/insert_sql_string.
template <typename T> struct InsertGrammar {
    static consteval auto build_insert_sql_array() {
        ConstexprString<sql_size> result;
        result.append("INSERT INTO ");
        result.append(Base::table_name_);
        result.append(" (").append(field_names_).append(") VALUES (");
        result.append(placeholders_).append(")");
        return result;
    }

    // Generated at compile-time
    static constexpr auto sql_array = build_insert_sql_array();

    // Runtime string (one-time construction)
    static inline const std::string sql_string =
        std::string{sql_array.data.data(), sql_array.len};
};
```

## Benefits

✅ **Zero runtime generation** - SQL built during compilation
✅ **Exact memory allocation** - Know size at compile-time
✅ **Compile-time validation** - Syntax errors caught early
✅ **Cache-friendly** - Static strings live in read-only memory

## See Also

- [Reflection](REFLECTION.md) - How field info enables SQL generation
- [Statement Caching](STATEMENT_CACHING.md) - What happens after generation
