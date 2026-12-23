# SIPp scenarios (docs/ims.md 10.1): registration, a call, and the test number with RTP echo.
# scenario_test.py checks them without SIPp; sipp_test.py runs them and is skipped without it.
if(CMAKE_CROSSCOMPILING)
  return()
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)

add_test(NAME ims_sipp_scenario_test
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scenario_test.py)
set_tests_properties(ims_sipp_scenario_test PROPERTIES LABELS unit TIMEOUT 60)

# 77: no SIPp in GSTACK_SIPP (environment) or PATH.
add_test(NAME ims_sipp_test
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/sipp_test.py)
set_tests_properties(ims_sipp_test PROPERTIES LABELS unit TIMEOUT 300 SKIP_RETURN_CODE 77)
