# The frozen headers of the PHY: phy/api, phy/common, phy/ldpc/decoder.h, phy/processor/queues.h.
set(headers api/messages.h api/rings.h api/l1.h common/cb_crc.h common/frequency.h common/limits.h
    common/resource_grid.h ldpc/ul_plan.h processor/queues.h)
# decoder.h uses the executor of src/common/exec, which another package brings.
file(GLOB executor CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/src/common/exec/executor.h)
if(executor)
  list(APPEND headers ldpc/decoder.h)
endif()

# Every header must compile without another one in front of it, and twice.
set(standalone)
foreach(header IN LISTS headers)
  string(MAKE_C_IDENTIFIER ${header} name)
  set(source ${CMAKE_CURRENT_BINARY_DIR}/standalone_${name}.cpp)
  set(include "#include \"phy/${header}\"\n")
  file(CONFIGURE OUTPUT ${source} CONTENT "${include}${include}")
  list(APPEND standalone ${source})
endforeach()

file(GLOB sources CONFIGURE_DEPENDS *.cpp)
gstack_add_test(phy_api_test DEPS gstack_phy SOURCES ${sources} ${standalone})

if(NOT CMAKE_CROSSCOMPILING)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_test(NAME phy_boundaries_test
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/boundaries_test.py
            --cmake ${CMAKE_COMMAND} --compiler ${CMAKE_CXX_COMPILER})
  set_tests_properties(phy_boundaries_test PROPERTIES LABELS unit TIMEOUT 120)
endif()
