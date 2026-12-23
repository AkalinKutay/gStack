# gstack_add_reference_tests(<name>): the unit tests of tests/reference/<name> (test_<name>.py) and a
# byte-by-byte comparison of the stored vectors with a fresh run of its generate.py.
#
# The Python model does not depend on the target architecture; cross builds leave it to the host.
include_guard()

function(gstack_add_reference_tests name)
  if(CMAKE_CROSSCOMPILING)
    return()
  endif()
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_test(NAME reference_${name}_test
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_${name}.py)
  add_test(NAME reference_${name}_vectors
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/generate.py --check)
  set_tests_properties(reference_${name}_test reference_${name}_vectors
    PROPERTIES LABELS unit TIMEOUT 300)
endfunction()
