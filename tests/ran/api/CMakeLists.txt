# The frozen headers of src/ran/api. Each must compile without another one in front of it, and twice.
set(standalone)
foreach(header types.h config.h ue_config.h l2.h up.h rings.h ngap.h interfaces.h)
  string(MAKE_C_IDENTIFIER ${header} name)
  set(source ${CMAKE_CURRENT_BINARY_DIR}/standalone_${name}.cpp)
  set(include "#include \"ran/api/${header}\"\n")
  file(CONFIGURE OUTPUT ${source} CONTENT "${include}${include}")
  list(APPEND standalone ${source})
endforeach()

file(GLOB sources CONFIGURE_DEPENDS *.cpp)
gstack_add_test(ran_api_test DEPS gstack_ran_api Threads::Threads SOURCES ${sources} ${standalone})

if(NOT CMAKE_CROSSCOMPILING)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_test(NAME ran_boundaries_test
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/boundaries_test.py
            --cmake ${CMAKE_COMMAND} --compiler ${CMAKE_CXX_COMPILER})
  set_tests_properties(ran_boundaries_test PROPERTIES LABELS unit TIMEOUT 120)
endif()
