#pragma once

// Shared probe: can BaseStatement<T> be instantiated for a model? Used by the static_asserts of
// test_annotation_conflicts.cpp, test_column_name_collision.cpp, test_composite_primary_key.cpp,
// test_m2m_junction_names.cpp and test_pk_part_limit.cpp. Defined once, so a grouped build
// (tests/CMakeLists.txt, #1031) sees one template instead of several same-named ones.
//
// The `typename BaseStatement<T>` requirement is wrapped in a variable template so the
// failed-constraint case is a dependent SFINAE soft-fail; naming the constrained specialization
// directly in a namespace-scope `requires` is eagerly instantiated by clang-p2996 and hard-errors
// instead of yielding false (same pattern as the #472 Entity test).
//
// Include AFTER `import storm_orm_statements_base;` (NOSONAR cpp:S954 at the include site, like
// the shared model headers).

template <class T>
inline constexpr bool base_statement_instantiable = requires { typename storm::orm::statements::BaseStatement<T>; };
