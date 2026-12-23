# Sanitizers, fuzzing instrumentation and coverage (platform.md 6.2).
set(GSTACK_SANITIZE "" CACHE STRING "Sanitizers: empty, 'address,undefined' or 'thread'")
option(GSTACK_FUZZ "Instrument for libFuzzer and build the fuzz targets; needs clang" OFF)
option(GSTACK_COVERAGE "Instrument for gcovr" OFF)
set(GSTACK_FUZZ_SECONDS 60 CACHE STRING "Run time of one fuzz target in ctest")

if(GSTACK_FUZZ AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  message(FATAL_ERROR "GSTACK_FUZZ needs clang: g++ 11 has no -fsanitize=fuzzer")
endif()

if(GSTACK_SANITIZE)
  target_compile_options(gstack_options INTERFACE
    -fsanitize=${GSTACK_SANITIZE} -fno-omit-frame-pointer -fno-sanitize-recover=all)
  target_link_options(gstack_options INTERFACE -fsanitize=${GSTACK_SANITIZE})
endif()

if(GSTACK_FUZZ)
  target_compile_options(gstack_options INTERFACE -fsanitize=fuzzer-no-link)
endif()

if(GSTACK_COVERAGE)
  target_compile_options(gstack_options INTERFACE --coverage)
  target_link_options(gstack_options INTERFACE --coverage)
  find_program(GSTACK_GCOVR gcovr REQUIRED)
  add_custom_target(coverage_report
    COMMAND ${GSTACK_GCOVR} --root ${PROJECT_SOURCE_DIR} --filter ${PROJECT_SOURCE_DIR}/src/
            --print-summary --xml ${CMAKE_BINARY_DIR}/coverage.xml ${CMAKE_BINARY_DIR}
    USES_TERMINAL VERBATIM)
endif()
