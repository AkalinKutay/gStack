include(${PROJECT_SOURCE_DIR}/tests/reference/common/reference_tests.cmake)
gstack_add_reference_tests(common)

# Skipped without a Sionna source tree in $GSTACK_PEERS_DIR (scripts/test/peers/fetch_peers.sh).
if(NOT CMAKE_CROSSCOMPILING)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_test(NAME reference_sionna
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/compare_sionna.py)
  set_tests_properties(reference_sionna PROPERTIES LABELS unit TIMEOUT 900 SKIP_RETURN_CODE 77)
endif()
