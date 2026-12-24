# Test helpers (platform.md 7.1).
#
#   gstack_add_test(<name> [LABEL <label>] [SOURCES <file>...] [DEPS <target>...]
#                   [REQUIRES <imported target>...] [SIMD] [TIMEOUT <s>])
#   gstack_add_bench(<name> [SOURCES <file>...] [DEPS <target>...] [REQUIRES <imported target>...])
#   gstack_add_fuzz(<name> [SOURCES <file>...] [DEPS <target>...] [REQUIRES <imported target>...])
#
# A *.cpp with a kernel suffix in the directory must be listed in gstack_add_kernels(<name> ...), and
# not only if(TARGET <name>): a build without the benchmark or fuzz target checks the list too.
# Default SOURCES: the other *.cpp of the directory, except *_bench.cpp and *_fuzz.cpp;
# *_bench.cpp for gstack_add_bench, <name>.cpp for gstack_add_fuzz. Tests and benchmarks get their
# main(). SIMD runs the test once per GSTACK_SIMD value (platform.md 5). Test code sees the
# repository root as include directory and GSTACK_VECTORS_DIR.

set(GSTACK_TEST_LABELS unit sim rt hw soak peer)

# GCC 11 TSan and clang 14 sanitizer binaries fail at startup with full ASLR (platform.md 6.2).
set(GSTACK_TEST_LAUNCHER)
if(GSTACK_FUZZ OR GSTACK_SANITIZE MATCHES "thread")
  find_program(GSTACK_SETARCH setarch REQUIRED)
  set(GSTACK_TEST_LAUNCHER ${GSTACK_SETARCH} -R)
endif()

# The fake stack of g++ 11 aligns locals to 32 bytes at most, which breaks alignas(64).
set(_use_after_return 1)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  set(_use_after_return 0)
endif()
set(GSTACK_TEST_ENVIRONMENT
    "ASAN_OPTIONS=detect_stack_use_after_return=${_use_after_return}:strict_string_checks=1"
    "UBSAN_OPTIONS=print_stacktrace=1"
    "TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1")

function(_gstack_find_test_kernels)
  file(GLOB kernels CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)
  list(FILTER kernels INCLUDE REGEX "${GSTACK_KERNEL_REGEX}")
  set_property(GLOBAL APPEND PROPERTY GSTACK_FOUND_TEST_KERNELS ${kernels})
endfunction()

macro(_gstack_parse_test_args default_glob)
  _gstack_find_test_kernels()
  cmake_parse_arguments(PARSE_ARGV 1 arg "SIMD" "LABEL;TIMEOUT" "SOURCES;DEPS;REQUIRES")
  if(arg_UNPARSED_ARGUMENTS)
    message(FATAL_ERROR "${name}: unknown arguments: ${arg_UNPARSED_ARGUMENTS}")
  endif()
  _gstack_requires(${name} available ${arg_REQUIRES})
  if(NOT available)
    set_property(GLOBAL APPEND PROPERTY GSTACK_ABSENT_TARGETS ${name})
    return()
  endif()
  if(NOT arg_SOURCES)
    file(GLOB arg_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/${default_glob})
    list(FILTER arg_SOURCES EXCLUDE REGEX "${GSTACK_KERNEL_REGEX}")
  endif()
endmacro()

function(_gstack_add_test_executable name)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "" "SOURCES;LINK")
  add_executable(${name} ${arg_SOURCES})
  target_link_libraries(${name} PRIVATE gstack_options ${arg_LINK})
  target_include_directories(${name} PRIVATE ${PROJECT_SOURCE_DIR})
  target_compile_definitions(${name} PRIVATE
    GSTACK_VECTORS_DIR="${PROJECT_SOURCE_DIR}/tests/vectors")
endfunction()

function(gstack_add_test name)
  _gstack_parse_test_args(*.cpp)
  if(NOT arg_LABEL)
    set(arg_LABEL unit)
  elseif(NOT arg_LABEL IN_LIST GSTACK_TEST_LABELS)
    message(FATAL_ERROR "${name}: label ${arg_LABEL} is not one of: ${GSTACK_TEST_LABELS}")
  endif()
  if(NOT arg_TIMEOUT)
    set(arg_TIMEOUT 300)
  endif()
  list(FILTER arg_SOURCES EXCLUDE REGEX "_(bench|fuzz)\\.cpp$")
  if(NOT arg_SOURCES)
    message(STATUS "${name}: no sources yet")
    return()
  endif()
  _gstack_add_test_executable(${name}
    SOURCES ${arg_SOURCES} ${PROJECT_SOURCE_DIR}/cmake/test_core_limit.cpp
    LINK ${arg_DEPS} ${arg_REQUIRES} GTest::gtest_main)

  set(modes default)
  if(arg_SIMD)
    set(modes scalar native auto)
  endif()
  foreach(mode IN LISTS modes)
    set(test ${name})
    set(environment ${GSTACK_TEST_ENVIRONMENT})
    if(arg_SIMD)
      set(test ${name}.${mode})
      list(APPEND environment GSTACK_SIMD=${mode})
    endif()
    # Only the bare target name gets the cross emulator (qemu) from CMake.
    if(GSTACK_TEST_LAUNCHER)
      add_test(NAME ${test} COMMAND ${GSTACK_TEST_LAUNCHER} $<TARGET_FILE:${name}>)
    else()
      add_test(NAME ${test} COMMAND ${name})
    endif()
    set_tests_properties(${test} PROPERTIES
      LABELS ${arg_LABEL} TIMEOUT ${arg_TIMEOUT} ENVIRONMENT "${environment}")
    # qemu writes a core file of 1 byte per death test into the working directory; not into this one.
    if(CMAKE_CROSSCOMPILING)
      set_tests_properties(${test} PROPERTIES WORKING_DIRECTORY /)
    endif()
  endforeach()
endfunction()

function(gstack_add_bench name)
  _gstack_parse_test_args(*_bench.cpp)
  if(NOT TARGET benchmark::benchmark)
    set_property(GLOBAL APPEND PROPERTY GSTACK_ABSENT_TARGETS ${name})
    return()
  endif()
  if(NOT arg_SOURCES)
    message(STATUS "${name}: no sources yet")
    return()
  endif()
  _gstack_add_test_executable(${name}
    SOURCES ${arg_SOURCES} ${PROJECT_SOURCE_DIR}/cmake/bench_main.cpp
    LINK ${arg_DEPS} ${arg_REQUIRES} benchmark::benchmark)
  # scripts/test/bench_compare.py reads these files.
  file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/bench)
  add_test(NAME ${name} COMMAND ${GSTACK_TEST_LAUNCHER} $<TARGET_FILE:${name}>
    --benchmark_repetitions=9 --benchmark_out=${CMAKE_BINARY_DIR}/bench/${name}.json
    --benchmark_out_format=json)
  set_tests_properties(${name} PROPERTIES LABELS bench RUN_SERIAL ON TIMEOUT 1800)
endfunction()

function(gstack_add_fuzz name)
  _gstack_parse_test_args(${name}.cpp)
  if(NOT GSTACK_FUZZ)
    set_property(GLOBAL APPEND PROPERTY GSTACK_ABSENT_TARGETS ${name})
    return()
  endif()
  if(NOT arg_SOURCES)
    message(STATUS "${name}: no sources yet")
    return()
  endif()
  _gstack_add_test_executable(${name} SOURCES ${arg_SOURCES} LINK ${arg_DEPS} ${arg_REQUIRES})
  target_link_options(${name} PRIVATE -fsanitize=fuzzer)

  # libFuzzer writes new inputs to the first directory; the seeds in the repository stay read-only.
  set(work ${CMAKE_BINARY_DIR}/fuzz/${name})
  file(MAKE_DIRECTORY ${work}/corpus ${work}/findings)
  set(seeds ${PROJECT_SOURCE_DIR}/tests/vectors/fuzz/${name})
  if(NOT IS_DIRECTORY ${seeds})
    set(seeds)
  endif()
  add_test(NAME ${name} COMMAND ${GSTACK_TEST_LAUNCHER} $<TARGET_FILE:${name}>
    -max_total_time=${GSTACK_FUZZ_SECONDS} -artifact_prefix=${work}/findings/
    ${work}/corpus ${seeds})
  math(EXPR timeout "${GSTACK_FUZZ_SECONDS} + 120")
  set_tests_properties(${name} PROPERTIES
    LABELS fuzz TIMEOUT ${timeout} ENVIRONMENT "${GSTACK_TEST_ENVIRONMENT}")
endfunction()
