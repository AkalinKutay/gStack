gstack_add_test(radio_fading_test DEPS gstack_radio_loopback SIMD SOURCES tdl_test.cpp)
# One kind of kernels is enough: radio_fading_test shows that all of them give the same bytes.
gstack_add_test(radio_fading_statistics_test DEPS gstack_radio_loopback
  SOURCES statistics_test.cpp SHARDS 3)
gstack_add_bench(radio_fading_bench DEPS gstack_radio_loopback)

find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME radio_fading_reference
  COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/reference.py
          --check ${CMAKE_CURRENT_SOURCE_DIR}/tdl_test.cpp)
set_tests_properties(radio_fading_reference PROPERTIES LABELS unit TIMEOUT 300)
