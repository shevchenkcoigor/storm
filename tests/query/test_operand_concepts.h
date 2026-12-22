#pragma once

// Which operands a field selector accepts, as concepts a static_assert can test. Include AFTER
// `import storm;` (or the storm_orm_utilities module) in each consumer TU.

template <auto Column, typename V>
concept CanCompareEqual = requires(V v) { Column == v; };
template <auto Column, typename V>
concept CanCompareNotEqual = requires(V v) { Column != v; };
template <auto Column, typename V>
concept CanIn = requires(V v) { Column.in(v); };
template <auto Column, typename V>
concept CanCompareCollated = requires(V v) { Column.collate(storm::orm::utilities::Collate::Binary) == v; };
template <auto Column, typename V>
concept CanInCollated = requires(V v) { Column.collate(storm::orm::utilities::Collate::Binary).in(v); };

// Any / all of the ordering operators and between(): the first pins a rejection, the second an acceptance.
template <auto Column, typename V>
concept CanOrderOrBetween = requires(V v) { Column > v; } || requires(V v) { Column >= v; } || requires(V v) {
    Column < v;
} || requires(V v) { Column <= v; } || requires(V v) { Column.between(v, v); };
template <auto Column, typename V>
concept CanOrder = requires(V v) {
    Column > v;
    Column >= v;
    Column < v;
    Column <= v;
};
template <auto Column, typename V>
concept CanOrderAndBetween = CanOrder<Column, V> && requires(V v) { Column.between(v, v); };
template <auto Column, typename V>
concept CanOrderOrBetweenCollated = requires(V v) {
    Column.collate(storm::orm::utilities::Collate::Binary) > v;
} || requires(V v) { Column.collate(storm::orm::utilities::Collate::Binary).between(v, v); };

template <auto Column, typename V>
concept RejectsOperand = !CanCompareEqual<Column, V> && !CanCompareNotEqual<Column, V> &&
                         !CanOrderOrBetween<Column, V> && !CanIn<Column, V> && !CanCompareCollated<Column, V> &&
                         !CanOrderOrBetweenCollated<Column, V> && !CanInCollated<Column, V>;
// Equality and IN; ordering is separate because bool and UUID columns have none.
template <auto Column, typename V>
concept AcceptsOperand = CanCompareEqual<Column, V> && CanCompareNotEqual<Column, V> && CanIn<Column, V> &&
                         CanCompareCollated<Column, V> && CanInCollated<Column, V>;
template <auto Column, typename V>
concept AcceptsOrderedOperand = AcceptsOperand<Column, V> && CanOrderAndBetween<Column, V>;
