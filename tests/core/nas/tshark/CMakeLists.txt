# Messages of our encoder, read by the dissector of Wireshark.
if(CMAKE_CROSSCOMPILING)
  return()
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)

add_executable(core_nas_samples samples.cpp)
target_link_libraries(core_nas_samples PRIVATE gstack_options gstack_core_nas)

# 77: no tshark in GSTACK_TSHARK (environment) or PATH.
add_test(NAME core_nas_tshark_test
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tshark_test.py
          $<TARGET_FILE:core_nas_samples>)
set_tests_properties(core_nas_tshark_test PROPERTIES
  LABELS unit TIMEOUT 120 SKIP_RETURN_CODE 77 ENVIRONMENT "${GSTACK_TEST_ENVIRONMENT}")
