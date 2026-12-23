gstack_add_test(common_asn1_test DEPS gstack_asn1)

find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME fetch_asn1_test
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/fetch_asn1_test.py)
set_tests_properties(fetch_asn1_test PROPERTIES LABELS unit TIMEOUT 60)
