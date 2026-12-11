option(
  USE_SANITIZER
  "Compile with sanitizer support. Options: address, leak, undefined, thread, memory, memorywithorigins, cfi"
  "")

if(USE_SANITIZER)
  message(STATUS "Building with sanitizer: ${USE_SANITIZER}")

  # CMake 4.5 makes try_compile build the std module when module scanning is ON
  # for a C++20+ probe (CMAKE_CXX_STANDARD is 26 here), and that build cannot
  # find libc++'s headers (no -nostdinc++ -I from libcxx.cmake there), so every
  # "is sanitizer X available" probe reported "not available". The probes only
  # compile a trivial source, so scan nothing.
  set(_storm_scan_for_modules "${CMAKE_CXX_SCAN_FOR_MODULES}")
  set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

  include(${cmake-scripts_SOURCE_DIR}/sanitizers.cmake)

  if("${USE_SANITIZER}" STREQUAL "memory" OR "${USE_SANITIZER}" STREQUAL
                                             "memorywithorigins")
    message(STATUS "Memory sanitizer options configured")
    set_sanitizer_options(memory DEFAULT -fno-omit-frame-pointer)
    set_sanitizer_options(
      memorywithorigins DEFAULT SANITIZER memory -fno-omit-frame-pointer
      -fsanitize-memory-track-origins)
  else()
    add_sanitizer_support(${USE_SANITIZER})
    message(STATUS "Sanitizer options configured for ${USE_SANITIZER}")
  endif()

  set(CMAKE_CXX_SCAN_FOR_MODULES "${_storm_scan_for_modules}")

  # Better stack traces for all sanitizers
  add_compile_options(-g -fno-omit-frame-pointer)
endif()
