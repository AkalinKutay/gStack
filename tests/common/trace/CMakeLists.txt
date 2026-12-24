gstack_add_test(common_trace_test DEPS gstack_common Threads::Threads SOURCES trace_test.cpp)

# See tests/common/buffer/CMakeLists.txt for the settings of the memory model.
set(buffer_tests ${PROJECT_SOURCE_DIR}/tests/common/buffer)
set(model_sources ${buffer_tests}/weak_memory.cpp trace_model_test.cpp)
gstack_add_test(common_trace_model_test DEPS gstack_common SOURCES ${model_sources})
set_property(TEST common_trace_model_test APPEND PROPERTY
  ENVIRONMENT "ASAN_OPTIONS=detect_stack_use_after_return=0:strict_string_checks=1")
if(GSTACK_SANITIZE MATCHES "thread")
  set_source_files_properties(${model_sources} PROPERTIES COMPILE_OPTIONS -fno-sanitize=thread)
endif()

# A file of the real writer goes through the converter and the checks of the test.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_executable(common_trace_sample trace_sample.cpp)
target_link_libraries(common_trace_sample PRIVATE gstack_options gstack_common Threads::Threads)
add_test(NAME trace2perfetto_test
  COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/trace2perfetto_test.py
          ${GSTACK_TEST_LAUNCHER} ${CMAKE_CROSSCOMPILING_EMULATOR}
          $<TARGET_FILE:common_trace_sample>)
set_tests_properties(trace2perfetto_test PROPERTIES
  LABELS unit TIMEOUT 300 ENVIRONMENT "${GSTACK_TEST_ENVIRONMENT}")

gstack_add_bench(common_trace_bench DEPS gstack_common Threads::Threads)
