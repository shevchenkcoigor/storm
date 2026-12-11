if(ENABLE_BENCH)
  message(STATUS "Benchmarking is enabled")

  cpmaddpackage(
    NAME
    benchmark
    GITHUB_REPOSITORY
    google/benchmark
    GIT_TAG
    v1.10.0
    GIT_SHALLOW
    FALSE
    OPTIONS
    "BENCHMARK_ENABLE_TESTING OFF"
    "BENCHMARK_ENABLE_INSTALL OFF"
    "BENCHMARK_ENABLE_WERROR OFF")

  add_subdirectory(benchmarks)
else()
  message(STATUS "Benchmarking is disabled")
endif()
