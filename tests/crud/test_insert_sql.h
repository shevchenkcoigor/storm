#pragma once

// Shared SQL-text helper for the insert-text assertions of test_caller_assigned_pk.cpp,
// test_composite_pk_sql.cpp and test_uuid_pk_returning.cpp. Defined once so the three TUs
// cannot drift, and so a grouped build (tests/CMakeLists.txt, #1031) sees one `insert_sql`
// instead of three same-named templates.
//
// Includes AFTER `import storm;` and the statement imports: it names storm:: types
// (NOSONAR cpp:S954 at the include site, like the shared model headers).

namespace {

// SingleInsertQuery<R>::sql() is static: the text derives purely from the model, so no
// connection is needed.
template <typename T, storm::orm::statements::ReturnId R = storm::orm::statements::default_return_id<T>()>
auto insert_sql() -> std::string {
    return storm::orm::statements::InsertStatement<T,
                                                   storm::db::sqlite::Connection>::template SingleInsertQuery<R>::sql();
}

} // namespace
