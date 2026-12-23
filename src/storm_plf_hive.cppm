module;

// The one home of the textual plf_hive include (#1032): in a module's global fragment it made each
// BMI carry its own copy of plf::hive and of the libc++ headers it pulls (~11 MB per module).
// Modules import this instead; `import storm;` re-exports it, so users can name plf::hive too.

#include <plf_hive/plf_hive.h>

export module storm_plf_hive;

import std; // not used here, but it puts `std` in the BMI closure of a TU that imports only this module

export namespace plf {
    using plf::hive; // NOLINT(misc-unused-using-decls) — re-exported, consumed by the importers
}
