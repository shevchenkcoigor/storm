# Storm

[![CI (nightly, develop)](https://github.com/shevchenkcoigor/storm/actions/workflows/ci.yml/badge.svg?branch=develop&event=schedule)](https://github.com/shevchenkcoigor/storm/actions/workflows/ci.yml?query=event%3Aschedule+branch%3Adevelop)
[![Bench ratio](https://github.com/shevchenkcoigor/storm/actions/workflows/bench-ratio.yml/badge.svg?branch=develop&event=schedule)](https://github.com/shevchenkcoigor/storm/actions/workflows/bench-ratio.yml)
[![Quality Gate](https://sonarcloud.io/api/project_badges/measure?project=shevchenkcoigor_storm&metric=alert_status&branch=develop)](https://sonarcloud.io/summary/new_code?id=shevchenkcoigor_storm&branch=develop)
[![License: AGPL v3](https://img.shields.io/badge/license-AGPL%20v3-blue.svg)](LICENSE)
![C++26](https://img.shields.io/badge/C%2B%2B-26-00599C.svg)
![SQLite 3.35+](https://img.shields.io/badge/SQLite-3.35%2B-003B57.svg)
![PostgreSQL 14-17](https://img.shields.io/badge/PostgreSQL-14--17-336791.svg)

A C++26 ORM for SQLite and PostgreSQL. Models are plain structs: Storm reads their fields with
compile-time reflection (P2996), generates the SQL at compile time, and needs no macros and no
code generation.

> **Status: pre-release.** The API is still changing and breaking changes happen. Storm is not on a stable version yet.

## Why Storm

- **Reflection, not boilerplate.** Your struct is the schema. Storm reads the fields with C++26 reflection, so there are no macros, no base classes, no code generator and no second description of the model to keep in sync.
- **As fast as raw queries.** The SQL is built at compile time and each statement is prepared once per connection, so Storm runs at 96-108% of hand-written SQLite calls on Release builds. See [benchmarks](benchmarks/README.md).
- **Mistakes fail at compile time.** A misspelled field, a wrong type in a filter or an invalid model does not build.
- **Batteries included.** Migrations, JOINs with many-to-many, upsert, composite keys and indexes, foreign-key policies, transactions, a connection pool, set operations and SQL inspection ship in the box. See [Features](#features).
- **SQLite and PostgreSQL** behind one API.

## Quick start

```cpp
import storm;
using namespace storm;

DefaultConnection<>::set(":memory:");            // SQLite; one connection per thread
QuerySet<Person> qs;                             // Person: see Example below

qs.insert(Person{.name = "Alice", .age = 30}).execute();
auto adults = qs.where(fields::Person.age >= 18).select().execute();
```

## Features

- [**Plain structs**](#example) — no base class, no macros. Annotations such as `[[= primary]]` describe keys and constraints.
- [**Compile-time SQL**](#example) — statement text is built by `consteval` code, so there is no query builder at runtime.
- [**Type-safe filters**](#where) — `fields::Person.age > 30` is checked by the compiler. A misspelled field or a type mismatch does not build.
- [**Close to raw speed**](benchmarks/README.md) — 96-108% of hand-written SQLite calls on Release builds. Details in [benchmarks](benchmarks/README.md).
- [**SQLite and PostgreSQL**](#supported-backends) — one API for both backends; PostgreSQL uses the binary result format for plain column types.
- [**CRUD**](#crud) — INSERT, UPDATE, DELETE, batch operations split at the parameter limit, conditional UPDATE/DELETE, upsert (`ON CONFLICT`). An empty `where()` never wipes a table; `update_all<>()` / `erase_all()` are explicit.
- [**SELECT**](#select) — full rows, column projection (`values<...>()`), `first()`, `get()`, `distinct()`, aggregates (`count`, `count_distinct`, `sum`, `avg`, `min`, `max`; `nullopt` over no rows, not a fake 0), set operations (`UNION`, `UNION ALL`, `EXCEPT`, `INTERSECT`).
- [**WHERE**](#where) — `==` `!=` `>` `>=` `<` `<=`, `.like()`, `.ilike()` (case-insensitive on both backends), `.startswith()` / `.endswith()` / `.contains()` (literal text, `%` and `_` escaped), `.in()`, `.between()`, `COLLATE`, null checks, `&&` / `||` with nesting, `!expr` to negate any of them (`NOT IN`, `NOT LIKE`, …). `where()` returns a new QuerySet, so a base query is safe to reuse.
- [**ORDER BY, LIMIT, OFFSET, GROUP BY, HAVING**](#order-by-limit-offset) — several columns, `DESC`, per-column `COLLATE`; `having()` can be chained before or after the aggregate. [GROUP BY example](#group-by-and-having).
- [**JOIN**](#join) — foreign keys (`join`, `left_join`, several FKs per call), many-to-many with an automatic or custom junction table, reverse FK; many-to-many costs one extra query per relation, not a cartesian product.
- [**Composite keys and indexes**](#composite-keys-and-indexes) — multi-column primary keys (`primary_part`), UUID and caller-assigned integer keys, composite `Index<>` / `UniqueIndex<>`, composite foreign keys.
- [**Schema**](#schema) — FK `ON DELETE` policies, `indexed` / `unique`, `max_length<N>`, `auto_create` / `auto_update` timestamps, always-quoted identifiers.
- [**Migrations**](#migrations) — [Atlas](https://atlasgo.io) integration: models in a namespace are discovered by reflection, `makemigrations` writes versioned SQL, `migrate` applies it. No model registry.
- [**SQL inspection**](#inspecting-the-sql) — `.sql()` returns the SQL Storm builds (with `?` placeholders), `.to_sql()` returns it with the values filled in. Works on SELECT, INSERT, upsert, UPDATE, DELETE, set operations, `distinct` / `values` and aggregates, without running the query.
- [**Prepared statements**](#prepared-statements) — every query is prepared once per connection and reused from a cache; values are always bound as parameters, never pasted into the SQL.
- [**Transactions and connections**](#transactions-and-connections) — RAII `storm::begin` and the `storm::transaction` helper with cooperative nesting, connection-level prepared-statement cache, SQLite `busy_timeout` and WAL, connection pool.
- [**Dependencies**](#dependencies) — only `libsqlite3` and `libpq` at runtime.
- [**Python bindings**](#python-bindings) — nanobind with NumPy support (proof of concept).

> Storm needs a Clang build with C++26 reflection (`clang-p2996`). See [Building](#building).

## Example

```cpp
import storm;
using namespace storm;

struct Person {
    [[= primary]] int id{};
    std::string name;
    int age;
    std::optional<int> score;
};
// One line per model enables `fields::Person.age` (see Field selectors).
namespace fields { inline constexpr auto Person = storm::fields_of<::Person>; }

DefaultConnection<>::set(":memory:");
QuerySet<Person> qs;

qs.insert(Person{.name = "Alice", .age = 30}).execute();

auto adults = qs.where(fields::Person.age >= 18 && fields::Person.name.like("A%"))
                .order_by<fields::Person.name>()
                .limit(10)
                .select()
                .execute();
```

More patterns: [Cookbook](docs/guide/COOKBOOK.md).

## Usage by feature

### CRUD

| Operation | Example |
|---|---|
| INSERT | `qs.insert(p).execute()`; a database-generated id is returned |
| Batch INSERT / UPDATE / DELETE | `qs.insert(people).execute()` with a `plf::hive` or `std::vector`, split automatically at the parameter limit |
| UPDATE | `qs.update(p).execute()` |
| Conditional UPDATE | `qs.where(...).update<fields::Person.salary>(proto).execute()` |
| DELETE | `qs.where(...).erase().execute()` |
| Upsert | `qs.insert(p).on_conflict<fields::Person.name>().update<fields::Person.age>().execute()`, or `.nothing()` |

An empty `where()` is refused for conditional UPDATE and DELETE. Whole-table writes need the explicit
`update_all<>()` / `erase_all()`.

Docs: [CRUD](docs/guide/features/CRUD_OPERATIONS.md), [Batch operations](docs/guide/features/BATCH_OPERATIONS.md), [Upsert](docs/guide/features/UPSERT.md).

### SELECT

- Full rows, column projection (`values<...>()`), `first()`, `get()`
- `distinct()`
- Aggregates: `count()`, `sum()`, `avg()`, `min()`, `max()`. `avg`/`min`/`max` of no rows return `std::nullopt`, not a fake 0.

```cpp
auto names = qs.values<fields::Person.name, fields::Person.age>().execute();  // hive<tuple<string,int>>
auto n     = qs.where(fields::Person.age > 30).count().execute();
```

Docs: [SELECT queries](docs/guide/features/SELECT_QUERIES.md).

### WHERE

Comparisons `==` `!=` `>` `>=` `<` `<=`, plus `.like()`, `.in()`, `.between()`, null checks, and `&&` / `||`
with nesting. `!expr` negates any of them, for example `!fields::Person.age.in(25, 30)`.
`where()` returns a new QuerySet, so a base query can be reused safely.

Docs: [WHERE clauses](docs/guide/features/WHERE_CLAUSES.md), [Field selectors](docs/guide/reference/FIELD_SELECTORS.md).

### ORDER BY, LIMIT, OFFSET

```cpp
qs.order_by<fields::Person.name>().limit(10).offset(20).select().execute();
qs.order_by<fields::Person.age, false, fields::Person.name>().select().execute();  // age DESC, name ASC
```

Pass every term to one `order_by` call: a second call in the same chain is a compile error.

### Set operations

```cpp
auto young = QuerySet<Person>().where(fields::Person.age < 25);
auto rich  = QuerySet<Person>().where(fields::Person.salary > 100000);
young.union_(rich).select().execute();       // also union_all, except_, intersect_
```

### GROUP BY and HAVING

```cpp
qs.group_by<fields::Person.department>().count().execute();
qs.group_by<fields::Person.dept>().count().having(fields::Person.dept == "Eng").execute();
```

`having()` can be chained before or after the aggregate.

### JOIN

- Foreign keys: `join<fields::Message.sender>()`, `left_join<...>()`, several FKs in one call
- Many-to-many: `[[= many_to_many<>]]` with an automatic junction table, or `many_to_many_through<Model>` with your own
- Reverse FK: `[[= reverse_fk<^^Owner>]]`
- Many-to-many is loaded with one extra query per relation instead of a cartesian product

Docs: [JOIN operations](docs/guide/features/JOIN_OPERATIONS.md).

### Composite keys and indexes

```cpp
struct OrderLine {
    [[= primary_part]] int order_id;       // two or more primary_part members = composite primary key
    [[= primary_part]] int line_no;
    int qty;
};

struct Enrollment {
    [[= primary]] int id;
    [[= fk<>]] Student student;
    [[= fk<>]] Course  course;
    using storm_indexes = std::tuple<uniqueIndex<^^Enrollment::student, ^^Enrollment::course>>;
};
```

A composite key spans up to 4 columns and is never database-generated, so `insert()` returns no id. Docs: [Indexes](docs/guide/features/INDEXES.md), [Field types](docs/guide/reference/FIELD_TYPES.md).

### Schema

- Foreign keys with `ON DELETE` policy: `fk<RefAction::Cascade>`, `SetNull`, `Restrict`, `NoAction`
- `indexed`, `unique`, composite `Index<>` / `UniqueIndex<>`
- Composite primary keys (`primary_part`), `storm::UUID` keys, caller-assigned integer keys (`primary_assigned`)
- `max_length<N>`: `VARCHAR(N)` on PostgreSQL, `CHECK(length(...) <= N)` on SQLite, enforced by the database
- `auto_create` / `auto_update` timestamps
- Identifiers are always quoted, so a field named `order` or `desc` works

Docs: [Referential integrity](docs/guide/features/REFERENTIAL_INTEGRITY.md), [Indexes](docs/guide/features/INDEXES.md),
[Field types](docs/guide/reference/FIELD_TYPES.md), [Migrations](docs/guide/reference/MIGRATIONS.md).

### Migrations

```cmake
include(cmake/storm_migrations.cmake)
storm_enable_migrations(NAMESPACE "schema")   # every struct with [[= primary]] in `schema` is picked up
```

```bash
cmake --build . --target makemigrations                                  # model changes -> migrations/*.sql
STORM_DB_URL="sqlite://myapp.db" cmake --build . --target migrate        # apply to the database
STORM_DB_URL="sqlite://myapp.db" cmake --build . --target migrate-status # applied vs pending
```

Also `migrate-validate`, `migrate-hash` and `validate-schema`. Docs: [Migrations](docs/guide/reference/MIGRATIONS.md).

### Inspecting the SQL

Any query can show the SQL it builds, without running it:

```cpp
auto q = qs.where(fields::Person.age > 30).order_by<fields::Person.name>();

q.select().sql();       // std::string: the template, ... WHERE "age" > ? ORDER BY "name"
q.select().to_sql();    // std::expected<std::string, Error>: the same with the values filled in
qs.where(fields::Person.age > 30).count().to_sql();
```

`.to_sql()` is for debugging only: execution always binds `?` parameters and never runs these strings.
On PostgreSQL the filled-in values are quoted (`'30'`), on SQLite they are not (`30`). An unsafe
statement, such as `erase()` with no `where()`, is refused by `.to_sql()` too. Docs:
[SQL inspection](docs/guide/features/CRUD_OPERATIONS.md#sql-inspection--sql-vs-to_sql-197).

### Prepared statements

Storm prepares each distinct SQL text once per connection (`sqlite3_prepare_v2` / `PQprepare`) and reuses it
from a connection-level cache, so a repeated query skips parsing and planning. This is automatic: there is
no statement handle to manage, and every value is bound as a parameter. Docs: [SELECT queries](docs/guide/features/SELECT_QUERIES.md#statement-level-caching).

### Error handling

Every operation that can fail returns `std::expected<T, Error>`. Nothing is thrown for a database error.

```cpp
auto r = qs.insert(p).execute();
if (!r) {
    std::cerr << r.error().message() << " (code " << r.error().code() << ")\n";
    return;
}
auto id = *r;
```

### Transactions and connections

```cpp
auto r = storm::transaction(conn, [&](auto& txn) -> std::expected<int, Error> {
    if (auto x = qs.insert(a).execute(); !x) return std::unexpected(x.error());
    return 42;                       // returning a value commits, an error or a throw rolls back
});
```

- RAII `storm::begin(conn)` guard and the `storm::transaction` helper; nesting is cooperative, so batch operations inside a transaction are safe
- Connection-level prepared-statement cache
- SQLite `busy_timeout` and WAL, connection pool

Not thread-safe: use one connection per thread (`thread_local`).

Docs: [Connection tuning](docs/guide/features/CONNECTION_TUNING.md).

## Supported backends

| Backend | Status |
|---|---|
| SQLite | supported |
| PostgreSQL | supported, tested in CI on 14, 15, 16 and 17; binary result format for plain column types |

```cpp
QuerySet<Person>                                  // SQLite (default)
QuerySet<Person, db::postgresql::Connection>      // PostgreSQL
```

The ORM modules are backend-free: `BasicQuerySet<T, ConnType>` takes the backend as a parameter.

## Dependencies

| Backend | Library | Version |
|---|---|---|
| SQLite | `libsqlite3` | 3.35+ (`RETURNING`); `STRICT` tables are used when 3.37+ |
| PostgreSQL | `libpq` | client library; server versions 14-17 are tested in CI |

Both backends are found and linked at build time today, so the build needs both libraries installed. Header-only
helpers are fetched or vendored: `stduuid` (UUID keys), `zmij` (floating
`DEFAULT` values in the schema), `plf::hive` (result containers). GoogleTest and
Google Benchmark are only needed for tests and benchmarks.

## SQLite and PostgreSQL differences

| Feature | SQLite | PostgreSQL |
|---|---|---|
| `ilike()` | `lower(col) LIKE lower(?)` | same, so the result is identical |
| `like()`, `startswith()`, `endswith()`, `contains()` case sensitivity | case-insensitive for ASCII | case-sensitive |
| `max_length<N>` | `TEXT ... CHECK(length(col) <= N)` | `VARCHAR(N)` |
| `full_unsigned` 64-bit | zero-padded `TEXT` | `NUMERIC(20,0)` |
| Integer column width | `INTEGER` | `SMALLINT` / `INTEGER` / `BIGINT` by C++ type |
| Result format | native | binary for plain column types, text otherwise |
| Connection | `:memory:` or file path | connection string |

Everything else in this README behaves the same on both backends.

## Supported field types

`int`, `int64_t`, `double`, `float`, `bool`, `std::string`, `std::string_view`, `std::optional<T>`,
`std::vector<uint8_t>` (BLOB), `storm::UUID`, enums, `std::chrono` time points and durations.
A 64-bit unsigned field must say how it is stored: `signed_storage`
(up to `INT64_MAX`, a larger value is an error), `full_unsigned` (full range) or `raw_bits` (hashes: any bits,
equality only).

Mapping tables: [Field types](docs/guide/reference/FIELD_TYPES.md).

## Compilers and roadmap

| Compiler | Status |
|---|---|
| Clang with P2996 reflection (`clang-p2996`) | supported, the only one tested in CI |
| GCC, MSVC, upstream Clang | not supported yet: they lack C++26 static reflection |

Planned:

- [ ] Other compilers, once they ship C++26 reflection
- [ ] Other database backends (MySQL is the next candidate; the backend layer is already generic)

Open tasks: [GitHub Issues](https://github.com/shevchenkcoigor/storm/issues).

## Python bindings

Nanobind bindings with NumPy support (proof of concept): [Python bindings](docs/guide/features/PYTHON_BINDINGS.md).

## Building

Storm needs `clang-p2996` (Clang with C++26 reflection), CMake 3.30+, Ninja and SQLite3. The quickest
route is the prebuilt Docker image, which already contains the toolchain:

```bash
git clone https://github.com/shevchenkcoigor/storm.git && cd storm
docker run --rm -v "$(pwd):/storm" -w /storm ghcr.io/shevchenkcoigor/storm-ci:latest \
    bash -c "cmake --preset ninja-release && cmake --build --preset ninja-release"
```

Presets, a native build and PostgreSQL setup: [Getting started](docs/internals/building/GETTING_STARTED.md).

## Documentation

- [Full documentation index](docs/README.md)
- **Using Storm**: [Cookbook](docs/guide/COOKBOOK.md), [features](docs/README.md#features), [reference](docs/README.md#reference)
- **How it works**: [Architecture](docs/internals/architecture/OVERVIEW.md), [C++26 reflection](docs/internals/architecture/REFLECTION.md),
  [SQL generation](docs/internals/architecture/SQL_GENERATION.md), [Module system](docs/internals/architecture/MODULE_SYSTEM.md),
  [Statement caching](docs/internals/architecture/STATEMENT_CACHING.md)
- **Performance**: [Benchmarks](benchmarks/README.md), [Performance guidelines](docs/internals/performance/PERFORMANCE.md)
- **Contributing**: [CLAUDE.md](CLAUDE.md), [Testing](docs/internals/testing/TESTING.md), [Compiler issues](docs/internals/compiler/COMPILER_ISSUES.md)

Open tasks are tracked in [GitHub Issues](https://github.com/shevchenkcoigor/storm/issues).

## License

[GNU AGPL v3](LICENSE).
