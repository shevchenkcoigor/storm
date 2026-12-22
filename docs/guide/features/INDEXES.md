# Indexes

Storm generates `CREATE INDEX` statements from model annotations — both single-column
tags on individual fields and composite (multi-column) indexes declared separately.

## Single-column indexes

Two tag annotations request a single-column index:

```cpp
struct Person {
    [[= primary]] int id;
    [[= unique]] std::string email;    // CREATE UNIQUE INDEX
    [[= indexed]] std::string name;    // CREATE INDEX
};
```

| Tag | Effect |
|---|---|
| `unique` | `CREATE UNIQUE INDEX IF NOT EXISTS "idx_<table>_<field>" ON "<table>"("<field>")` |
| `indexed` | `CREATE INDEX IF NOT EXISTS "idx_<table>_<field>" ON "<table>"("<field>")` |

Foreign-key fields (`[[= fk<>]]`) are indexed automatically — no `indexed`/`unique`
tag needed — because JOINs and cascade deletes both hit the FK column:

```cpp
struct Message {
    [[= primary]] int id;
    [[= fk<>]] Person sender;   // implicit CREATE INDEX "idx_message_sender_id" ON "message"("sender_id")
};
```

An FK to a composite-PK target gets one index over all of its key-part columns
(`ON "shipment"("line_order_id", "line_product_id")`). A `unique` FK keeps the FK
column naming: its `CREATE UNIQUE INDEX` covers `"<member>_id"` (or every
`"<member>_<part>"` of a composite target), and the column itself is declared
`UNIQUE` (a table-level `UNIQUE (...)` for a composite target), so the constraint
does not depend on the index step (#898).

The primary key is never separately indexed (SQLite's `INTEGER PRIMARY KEY` already is one).
`unique` and `indexed` are mutually exclusive with each other in the sense that `unique`
already implies indexing — combining both on the same field is redundant, not an error, but
prefer just `unique` when you need the uniqueness constraint.

## Composite (multi-column) indexes

A single-column tag can't express "unique on the *pair* of columns" — use `storm::Index<>` /
`uniqueIndex<>` for that, specifying the member list as `std::meta::info` NTTPs:

```cpp
struct Enrollment {
    [[= primary]] int id;
    [[= fk<>]] Student student;
    [[= fk<>]] Course  course;

    using storm_indexes = std::tuple<
        uniqueIndex<^^Enrollment::student, ^^Enrollment::course>
    >;
};
```

```sql
CREATE UNIQUE INDEX IF NOT EXISTS "idx_enrollment_student_course"
    ON "enrollment"("student_id", "course_id")
```

`storm::Index<^^A::x, ^^A::y>` (non-unique) and `uniqueIndex<^^A::x, ^^A::y>` both
accept any number of member selectors. FK members in the list resolve to their `_id` column
name automatically (#422), same as everywhere else in Storm; an FK to a composite-PK target
contributes all of its `<member>_<part>` columns, in key order (#934).

### Declaring composite indexes: the nested-typedef form

Declare the `storm_indexes` nested typedef **inside the model struct**, as shown above,
rather than specializing `storm::Indexes<T>` externally:

```cpp
// ❌ Don't specialize Indexes<T> in a header included by multiple module TUs
template <> struct storm::Indexes<Enrollment> {
    using type = std::tuple<uniqueIndex<^^Enrollment::student, ^^Enrollment::course>>;
};

// ✅ Nested typedef — safe everywhere
struct Enrollment {
    // ...
    using storm_indexes = std::tuple<uniqueIndex<^^Enrollment::student, ^^Enrollment::course>>;
};
```

An explicit specialization of a module-owned template (`storm::Indexes<T>`) in a header
included by several module TUs' Global Module Fragments breaks with "reference to 'type' is
ambiguous" once the import graph offers a second BMI path (issue #464). The nested-typedef
opt-in sidesteps this entirely — `storm::Indexes<T>` picks it up via a `requires { typename
T::storm_indexes; }` constraint — and is the only supported way to declare composite indexes.
A model with no `storm_indexes` typedef simply has no composite indexes (the default
`Indexes<T>::type` is an empty `std::tuple<>`).

## Index names must be distinct

Indexes are created with `IF NOT EXISTS`, the automatic single-column ones first. If a
declared index had the same name as an earlier one, the database would silently skip it: a
skipped `UniqueIndex` accepts duplicate rows, and `on_conflict<>()` over its fields fails at
runtime. A model whose index names repeat is therefore a **compile-time error**
(`ModelIndexNamesValid<T>`, a constraint on `SchemaStatement<T>`, #1026).

| Index | Name |
|---|---|
| `indexed` / `unique` field | `idx_<table>_<field>` |
| FK to a single-column key | `idx_<table>_<field>_id` |
| FK to a composite key | `idx_<table>_<field>` |
| `Index<>` / `UniqueIndex<>` | `idx_<table>_<f1>_<f2>…` (field names, no `_id`) |

```cpp
struct Ticket {
    [[= primary]] int id;
    [[= indexed]] int code;
    using storm_indexes = std::tuple<UniqueIndex<^^Ticket::code>>;  // ❌ both "idx_ticket_code"
};
```

What is rejected, and what to write instead:

- `Index<x>` / `UniqueIndex<x>` over an `indexed` or `unique` field, or over an FK to a
  composite key: use the annotation alone, `[[= unique]]` for a unique index (it also works
  next to `fk<>`).
- `Index<x>` together with `UniqueIndex<x>`: keep the unique one.
- Joined names that meet, such as `UniqueIndex<a, b>` and an `indexed` field `a_b`: rename the field.
- Names equal in their first 63 bytes, where PostgreSQL cuts an identifier (checked on SQLite too).

`UniqueIndex<x>` over an FK to a single-column key is fine: the automatic index name ends in `_id`.
Only names inside one model are compared. Index names are shared by the whole database
schema, so two models can still meet (`A` with a field `b_c` and `A_b` with a field `c`).

## Where indexes are created

All index SQL — single-column and composite — is generated at compile time and executed as
part of `create_table()` / schema setup, alongside the table's `CREATE TABLE` statement. There
is no separate "create indexes" step to call.

See also:
- [reference/FIELD_TYPES.md](../reference/FIELD_TYPES.md) — the full annotation reference
- [REFERENTIAL_INTEGRITY.md](REFERENTIAL_INTEGRITY.md) — FK `ON DELETE` policies (a related but separate concern from FK indexing)
