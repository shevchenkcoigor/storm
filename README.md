# Storm

[![CI (nightly, develop)](https://github.com/shevchenkcoigor/storm/actions/workflows/ci.yml/badge.svg?branch=develop&event=schedule)](https://github.com/shevchenkcoigor/storm/actions/workflows/ci.yml?query=event%3Aschedule+branch%3Adevelop)
[![Bench ratio](https://github.com/shevchenkcoigor/storm/actions/workflows/bench-ratio.yml/badge.svg?branch=develop&event=schedule)](https://github.com/shevchenkcoigor/storm/actions/workflows/bench-ratio.yml)
[![Quality Gate](https://sonarcloud.io/api/project_badges/measure?project=shevchenkcoigor_storm&metric=alert_status&branch=develop)](https://sonarcloud.io/summary/new_code?id=shevchenkcoigor_storm&branch=develop)
[![License: AGPL v3](https://img.shields.io/badge/license-AGPL%20v3-blue.svg)](LICENSE)

A C++26 ORM for SQLite and PostgreSQL. Models are plain structs: Storm reads their fields with
compile-time reflection (P2996), generates the SQL at compile time, and needs no macros and no
code generation.

- **Plain structs** — no base class, no macros. Annotations such as `[[= primary]]` describe keys and constraints.
- **Compile-time SQL** — statement text is built by `consteval` code, so there is no query builder at runtime.
- **Type-safe filters** — `fields::Person.age > 30` is checked by the compiler. A misspelled field or a type mismatch does not build.
- **Close to raw speed** — 96-108% of hand-written SQLite calls on Release builds. Details in [benchmarks](benchmarks/README.md).
- **SQLite and PostgreSQL** — one API for both backends.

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
// Two lines per model enable `fields::Person.age` (see Field selectors).
// Needs `#include <meta>` before the imports.
namespace fields {
struct PersonT;
consteval { std::meta::define_aggregate(^^PersonT, storm::field_specs_for(^^Person)); }
inline constexpr PersonT Person{};
}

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

## Features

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
with nesting. `where()` returns a new QuerySet, so a base query can be reused safely.

Docs: [WHERE clauses](docs/guide/features/WHERE_CLAUSES.md), [Field selectors](docs/guide/reference/FIELD_SELECTORS.md).

### ORDER BY, LIMIT, OFFSET

```cpp
qs.order_by<fields::Person.name>().limit(10).offset(20).select().execute();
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

### Schema

- Foreign keys with `ON DELETE` policy: `fk<RefAction::Cascade>`, `SetNull`, `Restrict`, `NoAction`
- `indexed`, `unique`, composite `Index<>` / `UniqueIndex<>`
- Composite primary keys (`primary_part`), `storm::UUID` keys, caller-assigned integer keys (`primary_assigned`)
- `max_length<N>`: `VARCHAR(N)` on PostgreSQL, `CHECK(length(...) <= N)` on SQLite, enforced by the database
- `auto_create` / `auto_update` timestamps
- Identifiers are always quoted, so a field named `order` or `desc` works
- Migrations through Atlas

Docs: [Referential integrity](docs/guide/features/REFERENTIAL_INTEGRITY.md), [Indexes](docs/guide/features/INDEXES.md),
[Field types](docs/guide/reference/FIELD_TYPES.md), [Migrations](docs/guide/reference/MIGRATIONS.md).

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
| PostgreSQL | supported, with binary result format for plain column types |

```cpp
QuerySet<Person>                                  // SQLite (default)
QuerySet<Person, db::postgresql::Connection>      // PostgreSQL
```

The ORM modules are backend-free: `BasicQuerySet<T, ConnType>` takes the backend as a parameter.

## Supported field types

`int`, `int64_t`, `double`, `float`, `bool`, `std::string`, `std::string_view`, `std::optional<T>`,
`std::vector<uint8_t>` (BLOB), `storm::UUID`, enums, `std::chrono` time points and durations.
A 64-bit unsigned field must say how it is stored: `signed_storage` or `full_unsigned`.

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
docker run --rm -v "$(pwd):/storm" -w /storm ghcr.io/spiritecosse/storm-ci:latest \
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
