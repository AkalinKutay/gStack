gstack_add_test(common_base_test DEPS gstack_common SIMD
  SOURCES types_test.cpp result_test.cpp arch_test.cpp sanitizer_test.cpp)
gstack_add_kernels(common_base_test
  isa_scalar.cpp
  isa_avx2.cpp isa_vnni.cpp isa_gfni.cpp isa_aesni.cpp isa_vaes.cpp isa_vpclmul.cpp
  isa_neon.cpp isa_armce.cpp
  cpuid_avx2.cpp)
foreach(sanitizer address undefined thread)
  if(GSTACK_SANITIZE MATCHES ${sanitizer})
    string(TOUPPER ${sanitizer} upper)
    target_compile_definitions(common_base_test PRIVATE GSTACK_TEST_${upper}=1)
  endif()
endforeach()

gstack_add_fuzz(fuzz_selftest)
if(GSTACK_FUZZ)
  set_tests_properties(fuzz_selftest PROPERTIES
    PASS_REGULAR_EXPRESSION "AddressSanitizer: heap-buffer-overflow")
endif()

find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(scripts check_arch bench_compare tidy workflow)
if(NOT CMAKE_CROSSCOMPILING AND NOT GSTACK_SANITIZE)
  list(APPEND scripts cmake)  # configures a native build, whatever this build is
endif()
foreach(script IN LISTS scripts)
  add_test(NAME ${script}_test
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/${script}_test.py)
  set_tests_properties(${script}_test PROPERTIES LABELS unit TIMEOUT 300)
endforeach()

add_test(NAME link_test
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/link_test.py
          ${CMAKE_BINARY_DIR}/build.ninja ${CMAKE_READELF} $<TARGET_FILE:common_base_test>)
set_tests_properties(link_test PROPERTIES LABELS unit)
