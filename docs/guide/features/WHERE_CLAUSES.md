# WHERE Clauses

Build WHERE filters using field expressions and operators.

Selectors are the `fields::` proxies declared next to each model, so no extra
`using` is needed beyond `storm` itself:

```cpp
import storm;
using namespace storm;
```

## Basic Syntax

WHERE expressions use field access via reflection with compile-time operators.

```cpp
auto results = QuerySet<Person>()
    .where(fields::Person.age > 30)
    .select().execute();
```

`fields::Person.age` is a generated selector proxy — see
[FIELD_SELECTORS.md](../reference/FIELD_SELECTORS.md) for the two-line per-model
declaration it needs. It carries the comparison operators directly, so no wrapper
is involved.

Only persisted columns are comparable. A relation member — a many-to-many
container (`[[= many_to_many]]`) or a reverse-FK container
(`[[= storm::reverse_fk<...>]]`) — is a **compile-time error** (#408): those are not
columns, so a WHERE clause on one would reference a non-existent column. The constraint
fails at the call site instead of producing an opaque "no such column" at prepare time.
Filter on a relation's own columns by joining to it (`join<fields::T.field>()`) first.

## Comparison Operators

All 6 comparison operators are supported.

```cpp
// Equals
auto results = QuerySet<Person>()
    .where(fields::Person.age == 30)
    .select();

// Not equals
auto results = QuerySet<Person>()
    .where(fields::Person.age != 30)
    .select();

// Greater/Less than
auto results = QuerySet<Person>()
    .where(fields::Person.age > 30)
    .select();

auto results = QuerySet<Person>()
    .where(fields::Person.age <= 65)
    .select();
```

| Operator | SQL | Example |
|---|---|---|
| `==` | `=` | `age == 30` |
| `!=` | `!=` | `age != 30` |
| `>` | `>` | `age > 30` |
| `>=` | `>=` | `age >= 30` |
| `<` | `<` | `age < 30` |
| `<=` | `<=` | `age <= 30` |

### Filterable field types

A field can be **read back** (any [supported field type](../reference/FIELD_TYPES.md)) but
only a subset is **filterable in a WHERE clause** — the expression system stores operands in a
closed `std::variant`, so a type needs a variant arm to appear in `where()`. The two sets are
no longer the same width by accident; this table is the contract (#407).

A ❌ row means *not supported yet*, not *deliberately forbidden* — the arm set grew by
accumulation, so treat these as gaps to close rather than decisions to defend. (The one genuine
restriction is `storm::UUID`'s exclusion from ordering, which is argued in #609/#407.) Since #625
an unsupported type is **rejected at the call site** by the `InStorableTarget` constraint instead
of hard-erroring inside the variant construction, and adding an arm needs no change to `in()`.

| Field type | Filterable? | Operators | Notes |
|---|---|---|---|
| `int`, `int64_t`, `long`, `long long` | ✅ | all 6, `BETWEEN`, `IN` | |
| `short`, `unsigned` (`short`/`int`/`long`/…), `char`, `signed`/`unsigned char` | ✅ | all 6, `BETWEEN`, `IN` | Fold to `int` / `int64_t` (like enums) |
| `std::uint64_t` with `[[= storm::signed_storage]]` | ✅ | all 6, `BETWEEN`, `IN` | An unsigned operand above `INT64_MAX` is a run-time error (#1051), see [Operand types](#operand-types) |
| `std::uint64_t` with `[[= storm::raw_bits]]` | ✅ | all 6, `BETWEEN`, `IN` | `==`, `!=` and `IN` compare the full 64 bits; ordering and `BETWEEN` compare the stored signed number, so a value above `INT64_MAX` is negative (#1051) |
| `std::uint64_t` with `[[= storm::full_unsigned]]` | ✅ | all 6, `BETWEEN`, `IN` | The operand is bound as the column's stored text — 20 digits, zero-padded — so it compares as the stored number on both backends across the full `0 .. 2⁶⁴−1` range (#924; before, it was folded to `int64_t` and bound as an INTEGER, which never matched SQLite's TEXT and wrapped above `INT64_MAX`). **The operand must be an unsigned integer** (`5U`, `std::uint64_t{5}`, …): a signed one (`5`), floating, text or `bool` operand is rejected at compile time, because a negative value has no stored form. Applies to `HAVING` too |
| `double`, `float` | ✅ | all 6, `BETWEEN`, `IN` | |
| `bool` | ✅ | `==`, `!=`, `IN` | **The operand must be spelled `bool`** for `==`/`!=` and `IN` (also in `HAVING`, on `std::optional<bool>` and after `.collate()`), because `bool` is constructible from almost any scalar or pointer. Ordering and `BETWEEN` are rejected at compile time (#997). **BREAKING** (#658): `is_active == "yes"` and `is_active == 1` used to compile, and `== "yes"` returned no rows on SQLite but `true` rows on PostgreSQL. Write `== true` / `== false`; `== std::nullopt` on a nullable column is still `IS NULL`. `IN` (#625) binds from a `std::vector<bool>`, so `InExpression::bind_impl` iterates by `const ValueType&` |
| `std::string`, `std::string_view` | ✅ | all 6, `BETWEEN`, `IN`, `LIKE`, `ILIKE` (#814), `startswith`/`endswith`/`contains` (#950), `COLLATE` | `like()` and the literal matchers have backend-defined case sensitivity; `ilike()` does not |
| enum | ✅ | all 6, `BETWEEN`, `IN` | Folds to `int`, or `int64_t` when the underlying type's range does not fit `int` (wider than `int`, or 32-bit unsigned) — the width INSERT binds it with (#923, #973). An enumerator above `INT64_MAX` is a run-time error (#1103), see [Operand types](#operand-types) |
| `std::chrono::year_month_day` | ✅ | all 6, `BETWEEN`, `IN` | Compared as `"YYYY-MM-DD"` TEXT (lexicographic == chronological) |
| `std::chrono::system_clock::time_point` | ✅ | all 6, `BETWEEN`, `IN` | Compared as `"YYYY-MM-DD HH:MM:SS"` TEXT |
| `storm::UUID` | ✅ | `==`, `!=`, `IN` | Equality/IN only — ordering/`BETWEEN` rejected at compile time (#609/#407), including a string-spelled operand against a UUID column (#622, **BREAKING**: this used to compile as a plain TEXT compare). Applies to a direct column or a single-column FK to a UUID-PK model alike. An unset (empty) `==`/`!=`/`IN` comparison value is rejected at bind time rather than silently matching nothing, and a non-empty value is validated as RFC-4122 text and bound in its canonical spelling, so any accepted spelling matches (#922, [FIELD_TYPES.md](../reference/FIELD_TYPES.md#uuid-spelling-922)). For `==`/`!=` (not yet `IN`/`BETWEEN` via the YAML/JSON query builder), a plain string/string_view operand is accepted and converted to `storm::UUID` before that same validation (#622); a non-UUID-constructible operand (e.g. `== 5`) is rejected at compile time |
| `std::optional<T>` | ✅ | `is_null()`, `is_not_null()`, `== nullopt`, `!= nullopt` | Plus any operator `T` itself supports — including `IN`, which before #625 hard-errored on a nullable NON-FK column (nullable FK columns already worked). A NULL row never matches `IN`: `NULL IN (…)` is NULL, not TRUE, so `WHERE` excludes it on both backends. To include NULL rows, compose `f.col.is_null() \|\| f.col.in(…)`. `.in(std::nullopt)` is rejected at compile time — SQL's `IN (1, NULL)` cannot match NULL rows, so it could only ever be a query that silently matches nothing |
| `std::chrono::duration` | ✅ | all 6, `BETWEEN` | Compared as the stored count, in the column's unit (#1049). No `IN` yet (#863) |
| `std::filesystem::path` | ✅ | all 6, `BETWEEN`, `LIKE`, `ILIKE` | Compared as text (#1049). No `IN` yet (#657) |
| BLOB (`std::vector<uint8_t>` / `std::vector<std::byte>`) | ❌ | — | Persistable/readable; byte-blob comparison is not exposed — it needs cross-backend semantics settled first (SQLite blob vs PG `bytea`) |

Temporal comparisons sort correctly because both serializations are zero-padded and
lexicographically ordered, so `>`, `<`, and `BETWEEN` on a date/datetime match chronological order.

```cpp
using std::chrono::year, std::chrono::month, std::chrono::day, std::chrono::year_month_day;

// Datetime range filter
auto recent = QuerySet<Event>()
    .where(fields::Event.created_at >= cutoff_time_point)
    .select().execute();

// Date BETWEEN
auto q2 = QuerySet<Event>()
    .where(fields::Event.on_date.between(
        year_month_day{year{2024}, month{4}, day{1}},
        year_month_day{year{2024}, month{6}, day{30}}))
    .select().execute();

// UUID equality / IN
auto byId = QuerySet<Event>()
    .where(fields::Event.id == storm::UUID{"…"})
    .select().execute();
```

### Operand types

The operand must fit the type of the column (#997). A mismatch is a compile error at the call site,
for the comparison operators, `in()` and `between()`, in `where()` and `having()`, and after
`.collate()`:

| Column | Accepted operand |
|---|---|
| integer (any width, `char` included) | any integer; a `char` operand only against a `char` column |
| `double`, `float` | floating or integer |
| `std::string`, `std::string_view` | string literal, `std::string`, `std::string_view` |
| `bool` | `bool`, with `==`, `!=` and `IN` only |
| enum | the same enum |
| `std::optional<T>` | what `T` accepts |
| foreign key | what the related model's key accepts |
| `[[= storm::full_unsigned]]`, `storm::UUID` | see the table above |
| `std::chrono::year_month_day` | `year_month_day` |
| `std::chrono::system_clock::time_point` | `system_clock::time_point` |
| `std::chrono::duration` | a `duration` that converts to the column's type without loss: `2min` for a `seconds` column, not `500ms` |
| `std::filesystem::path` | `std::filesystem::path`, string literal, `std::string`, `std::string_view` |
| BLOB | none; `is_null()` / `is_not_null()` on a nullable column |

```cpp
qs.where(fields::Person.name > 30);       // ❌ compile error: text column, integer operand
qs.where(fields::Person.age == "old");    // ❌ compile error: integer column, text operand
qs.where(fields::Person.age > 24.5);      // ❌ compile error: integer column, floating operand
qs.where(fields::Person.salary > 50000);  // ✅ floating column, integer operand

qs.where(fields::Job.elapsed > 2min);     // ✅ seconds column: compared with 120
qs.where(fields::Job.elapsed > 500ms);    // ❌ compile error: not a whole number of seconds
qs.where(fields::Job.elapsed > 5);        // ❌ compile error: the unit is not stated
qs.where(fields::Job.log == "/var/log");  // ✅ path column, text operand
```

**BREAKING** (#997): these mixes used to compile, and the operand was bound as its own type.
`age == "old"` matched nothing on SQLite and failed on PostgreSQL, `age > 24.5` worked on SQLite
only, and `age.in(25.9)` silently compared with 25. Also rejected now: a `bool`, `char` or enum
operand against an integer or floating column (`age == true`), an integer against an enum column, and
ordering a `bool` column (`is_active > false`). Convert the operand explicitly where the mix was
intended: `age == static_cast<int>(Level::High)`.

**BREAKING** (#1049): date/time, `duration`, `path` and BLOB columns used to accept an integer, a floating
value, a `bool` or text. On a date/time column such an operand failed on PostgreSQL (`invalid input
syntax for type date: "5"`), while SQLite compared it as text; `blob == "A"` matched the byte `0x41` on
PostgreSQL and nothing on SQLite. To migrate:

- text on a date/time column: pass the value (`on_date == year_month_day{…}`, not `== "2024-04-01"`);
- an integer on a `duration` column: state the unit (`elapsed == 5s`, not `== 5`).

**BREAKING** (#1051): an unsigned 64-bit operand above `INT64_MAX` is an error when the query runs,
on every column except a `full_unsigned` or `raw_bits` one (or a foreign key to a `raw_bits` key). It used
to be bound as a negative number, so `signed_num == UINT64_MAX` matched the rows holding `-1`. This
includes `in()` on an integer column of any width, and on a foreign key to one. The one exception is
`in()` on a floating column, which converts the value to that floating type. `in()` still cuts a value
within the `int64_t` range that does not fit a narrower column (#610). An enumerator above `INT64_MAX`
of an enum with an unsigned 64-bit underlying type is the same error (#1103, **BREAKING**).

Both bounds of `between()` have the same type: `elapsed.between(1min, 2min)`, not `between(30s, 2min)`.

On a `duration` column with an integer `rep`, an operand whose count in the column's unit does not fit
`int64_t` is compared as the nearest `int64_t` limit, so `elapsed_ms <= seconds::max()` matches every row.

A column with a floating `rep` stores and compares a floating count (#1065): a row inserted with `2.5s`
matches `length > 2250ms` and `length == 2500ms`. The count is exact only as far as the `rep` is, as for
any floating column. Before #1065 both the value and the operand were cut to whole units.

On a `float` column the backends differ for a wider operand (`double`, or a literal such as `0.1s`),
as for any `float` column: PostgreSQL converts it to `real` first and fails if it is out of range
(`<= Seconds{1e300}`), while SQLite compares it as a `double`.

A NaN operand follows the backend: SQLite compares with `NULL`, which matches no row; for PostgreSQL NaN
equals NaN and is above every other number.

Only the type is checked, not the value. An integer too large for the column still compiles:
PostgreSQL fails the query (`value "5000000000" is out of range for type integer`), SQLite compares
the numbers, and `in()` truncates the value to the column's type first (#610).

`like()` and `ilike()` take a text pattern on a column of any type. PostgreSQL has no `LIKE` for
non-text columns, so there the query fails when it is prepared; SQLite compares the number's text.

### Operand lifetime

`where()` is deferred — the expression node is built now and the operand is bound only at
`.select()`. Comparison operands are therefore stored **by owning value**: text operands
(`std::string_view`, `const char*`, string literals) are copied into a `std::string` at
construction. This means an expression survives the buffer it was built from:

```cpp
auto make_filter() {
    std::string name = load_name();           // local buffer
    return fields::Person.name == name;    // operand is COPIED, not viewed
}                                              // `name` is destroyed here — safe

auto results = QuerySet<Person>().where(make_filter()).select();  // no dangling bind
```

## String Operations

### LIKE pattern matching

The `%` wildcard matches any sequence of characters.

```cpp
// WHERE name LIKE 'Al%'
auto results = QuerySet<Person>()
    .where(fields::Person.name.like("Al%"))
    .select();
```

The `_` wildcard matches exactly one character.

**`like()` passes through to the database, so its case sensitivity is backend-defined**: SQLite
matches ASCII letters case-insensitively, PostgreSQL is case-sensitive. `like("one")` returns
`one`, `ONE` and `OnE` on SQLite but only `one` on PostgreSQL.

### ILIKE (case-insensitive LIKE)

`ilike()` matches regardless of case on **both** backends:

```cpp
// WHERE lower(name) LIKE lower('one')  -> one, ONE, OnE on SQLite and PostgreSQL
auto results = QuerySet<Person>()
    .where(fields::Person.name.ilike("one"))
    .select();
```

It is emitted as `lower(col) LIKE lower(?)` on both backends, because the expression layer has no
dialect to branch on. Tradeoffs:

- Neither backend can use a plain index on the column for this form (it would need an index on
  `lower(col)`), so `ilike()` on a large table scans.
- SQLite's `lower()` folds ASCII only, like its own `LIKE`; PostgreSQL's `lower()` follows the
  database locale. Non-ASCII letters may therefore compare differently across backends.
- Only plain fields have `ilike()`; a `collate(...)` field does not. On SQLite `LIKE` ignores the
  collation (its case rule comes from `PRAGMA case_sensitive_like` alone), so
  `collate(Collate::NoCase).like(...)` behaves exactly like `like()` there, and `ilike()` is the only
  form that stays case-insensitive under that pragma.
- `ilike()` inherits `like()`'s escaping rules: there is no `ESCAPE` clause, so a literal `%` or `_`
  cannot be matched. To match literal text, use `startswith()` / `endswith()` / `contains()` below.

### startswith / endswith / contains (literal text)

These three match their argument as **plain text**, not as a pattern (#950):

```cpp
// WHERE name LIKE ? ESCAPE '!'   bound: '50!%%'   -> "50% off", never "500 off"
auto results = QuerySet<Person>()
    .where(fields::Person.name.startswith("50%"))
    .select();

fields::Person.name.endswith("_b");          // bound: '%!_b'   -> "a_b", never "axb"
fields::Person.nickname.contains("wow!");    // bound: '%wow!!%'
```

Every `%`, `_` and `!` (the escape character) in the argument is preceded by `!`, a `%` is added on the
free side(s), and the SQL is `<col> LIKE ? ESCAPE '!'` on both backends. The argument is bound, never
spliced into the SQL text.

- **Text columns only**: `std::string`, `std::string_view` and their `std::optional<>`. On any other
  column (an integer, a BLOB, an FK, …) the call is a compile error.
- **Case rule**: the same as `like()`, so it is backend-defined. SQLite matches ASCII letters
  case-insensitively, PostgreSQL is case-sensitive. There are no case-insensitive variants yet.
- **Empty argument**: the pattern is only `%`, so every non-NULL value matches, including `""`.
- **NULL**: `NULL LIKE ...` is NULL, so a NULL value never matches, as with `like()`.
- **Escape character `!`, not a backslash**: a backslash is PostgreSQL's default `LIKE` escape and a
  string escape in `E'...'` literals, so `!` keeps the clause the same on both backends. A backslash
  in the argument is matched as an ordinary character.
- They work wherever a WHERE expression does: `&&` / `||`, `having()`, a conditional
  `update<>()` / `erase()`, and across a `join<>()` (the base column is written `t1."col"`).
- A `collate(...)` field has them too, because it has `like()`. On SQLite the collation does not
  change how `LIKE` matches (see the `ilike()` notes above).
- Negate them with `!`, as any expression: `!fields::Person.name.startswith("A")` ([Negation](#negation)).

### BETWEEN range queries

The `between()` method creates a range check.

```cpp
// WHERE age BETWEEN 25 AND 65
auto results = QuerySet<Person>()
    .where(fields::Person.age.between(25, 65))
    .select();
```

## IN

The `in()` method takes a variadic list of values and matches any of them.

```cpp
// WHERE id IN (100, 200, 300)
auto results = QuerySet<Person>()
    .where(fields::Person.id.in(100, 200, 300))
    .select();
```

Works on any comparable field type also supported by the comparison operators — int,
`int64_t`, double, float, string, temporal (`year_month_day` / `time_point`), and UUID.

## COLLATE

Collation for string comparisons (case-insensitive, etc).

```cpp
auto results = QuerySet<Person>()
    .where(fields::Person.name.collate(Collate::NoCase) == "alice")
    .select();
```

| Option | Behavior |
|---|---|
| `Collate::Binary` | Binary comparison (default) |
| `Collate::NoCase` | Case-insensitive (locale-independent) |
| `Collate::RTrim` | Right-trim whitespace before comparing |

Collation is applied during query construction and compiled into the WHERE SQL.

## NULL Checks

Test for NULL or NOT NULL values on optional fields.

### is_null()

Generate an `IS NULL` check.

```cpp
// SELECT * FROM person WHERE score IS NULL
auto nulls = QuerySet<Person>()
    .where(fields::Person.score.is_null())
    .select();
```

### is_not_null()

Generate an `IS NOT NULL` check.

```cpp
// SELECT * FROM person WHERE score IS NOT NULL
auto non_nulls = QuerySet<Person>()
    .where(fields::Person.score.is_not_null())
    .select();
```

### Using nullopt for NULL checks

Comparison with `std::nullopt` generates the same SQL.

```cpp
// These are equivalent:
.where(fields::Person.score.is_null())
.where(fields::Person.score == std::nullopt)

// These are equivalent:
.where(fields::Person.score.is_not_null())
.where(fields::Person.score != std::nullopt)
```

### NULL checks with COLLATE

COLLATE can be combined with NULL checks on optional string fields.

```cpp
// SELECT * FROM person WHERE nickname COLLATE NOCASE IS NULL
auto results = QuerySet<Person>()
    .where(fields::Person.nickname.collate(Collate::NoCase).is_null())
    .select();
```

### Composing NULL checks

NULL checks compose with AND/OR like any other expression.

```cpp
// SELECT * FROM person WHERE score IS NULL AND age > 30
auto results = QuerySet<Person>()
    .where(fields::Person.score.is_null() && fields::Person.age > 30)
    .select();
```

## Logical Composition

Expressions can be combined with `&&` (AND) and `||` (OR), and negated with `!` ([Negation](#negation)).

```cpp
// WHERE (age > 30) AND (name == "Alice")
auto results = QuerySet<Person>()
    .where((fields::Person.age > 30) && (fields::Person.name == "Alice"))
    .select();

// WHERE (age < 25) OR (salary > 100000)
auto results = QuerySet<Person>()
    .where((fields::Person.age < 25) || (fields::Person.salary > 100000))
    .select();

// Complex nesting
auto results = QuerySet<Person>()
    .where(
        (fields::Person.age > 30 && fields::Person.salary > 50000) ||
        (fields::Person.years_experience >= 10)
    )
    .select();
```

Parentheses improve readability and ensure correct precedence.

## Negation

`!expr` negates any WHERE expression (#955). There are no separate `not_in()` / `not_like()` methods:

```cpp
// WHERE (NOT age IN (25, 30))
qs.where(!fields::Person.age.in(25, 30)).select();

// WHERE (NOT name LIKE 'A%')
qs.where(!fields::Person.name.like("A%")).select();

// WHERE (NOT age BETWEEN 20 AND 30)
qs.where(!fields::Person.age.between(20, 30)).select();

// WHERE (NOT (age > 30 OR name = 'Bob'))
qs.where(!(fields::Person.age > 30 || fields::Person.name == "Bob")).select();
```

- **Works wherever an expression does**: `where()`, `having()`, a conditional `update<>()` / `erase()`,
  and across a `join<>()` (the base column is written `t1."col"`).
- **Put parentheses around a comparison**: `!(fields::Person.age == 30)`. In C++ `!` binds tighter than
  `==`, so `!fields::Person.age == 30` would negate the field; that is a compile error. A method call
  needs none: `!fields::Person.age.in(25, 30)`.
- **Emitted text**: `(NOT <operand>)`, for example `NOT "age" IN (?, ?)` rather than
  `"age" NOT IN (?, ?)`. The two mean the same. A double negation is emitted as written.

### NULL rows

`NOT` follows SQL's three-valued logic. A comparison with NULL is NULL, and `NOT NULL` is NULL too, so a
row whose column is NULL matches **neither** the expression **nor** its negation:

```cpp
qs.where(fields::Person.score > 70);      // not the rows with a NULL score
qs.where(!(fields::Person.score > 70));   // not those rows either

// To include them, say so:
qs.where(!(fields::Person.score > 70) || fields::Person.score.is_null());
```

This matters most in a conditional `erase()` or `update<>()`: `where(!cond)` is not "every row that
`where(cond)` leaves out" when a column in `cond` is nullable.

Three cases that do return rows with a NULL:

- `!field.is_null()` and `!field.is_not_null()` are never NULL, so they are exact opposites.
- `!(a && b)` matches when either side is false, even if the other is NULL.
- `!field.in()` with an empty list matches every row, because an empty `in()` is false for every row
  (it is emitted as `1 = 0`).
- The same holds for writes: `where(!field.in(ids)).erase()` with an empty `ids` deletes the whole table,
  and `update<>()` rewrites every row. The empty-`where()` refusal does not apply, since an expression is
  present. Check `ids.empty()` first when that is not what you want.
