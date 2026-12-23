#include <gtest/gtest.h>
#include <meta>

#include "test_db_helpers.h"

// This TU supplies the PostgreSQL half of test_composite_m2m_junction_body.h;
// test_composite_m2m_junction_sqlite.cpp supplies the other half. See that header's own comment
// for the compile-time-TU-split rationale.
#define STORM_SPLIT_TYPES DatabaseTypesPgHalf
#define STORM_SPLIT_TYPE_NAMES DatabaseTypesPgHalfNames
#include "test_composite_m2m_junction_body.h"
#undef STORM_SPLIT_TYPE_NAMES
#undef STORM_SPLIT_TYPES
