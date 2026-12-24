include(${PROJECT_SOURCE_DIR}/tests/reference/common/reference_tests.cmake)
gstack_add_reference_tests(uplink)

# Only in `ctest --preset peer`. Needs the test peers in $GSTACK_PEERS_DIR
# (scripts/test/peers/fetch_peers.sh): skipped if it is not set, failed if they are not there.
if(NOT CMAKE_CROSSCOMPILING)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  foreach(peer sionna oai)
    add_test(NAME reference_uplink_${peer}
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/compare_${peer}.py)
    set_tests_properties(reference_uplink_${peer}
      PROPERTIES LABELS peer TIMEOUT 3600 SKIP_RETURN_CODE 77)
  endforeach()
endif()
