if(ENABLE_BENCH)
  message(STATUS "Benchmarking is enabled")

  cpmaddpackage(
    NAME
    benchmark
    GITHUB_REPOSITORY
    google/benchmark
    GIT_TAG
    v1.9.5
    GIT_SHALLOW
    FALSE
    VERSION
    1.9.5
    OPTIONS
    "BENCHMARK_ENABLE_TESTING OFF"
    "BENCHMARK_ENABLE_INSTALL OFF"
    "BENCHMARK_ENABLE_WERROR OFF")

  # sqlite_orm (#966): a comparison point for storm_sqlite_orm_bench only, never
  # a dependency of libstorm or of anything a user links. Header-only, so
  # DOWNLOAD_ONLY: its own CMakeLists (options, find_package, install rules) is
  # not run, and benchmarks/CMakeLists.txt adds the single include directory as
  # SYSTEM so the library's warnings cannot trip -Werror.
  cpmaddpackage(
    NAME
    sqlite_orm
    GITHUB_REPOSITORY
    fnc12/sqlite_orm
    GIT_TAG
    v1.9.1
    GIT_SHALLOW
    FALSE
    VERSION
    1.9.1
    DOWNLOAD_ONLY
    YES)

  add_subdirectory(benchmarks)
else()
  message(STATUS "Benchmarking is disabled")
endif()
