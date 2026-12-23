# Fakes of the interfaces between the core modules (core-network.md 8.2), for the tests of the
# modules:
#   gstack_core_fakes          the abstract interfaces
#   gstack_core_fake_security  core/security/api.h with toy algorithms
# FakeUdm, FakeImsSubscriberData and FakeAusf call core/security/api.h. Their tests link one
# implementation of it behind the fakes: DEPS gstack_core_fakes gstack_core_fake_security, or
# gstack_core_security for the real one. With GSTACK_ONLY add core/fakes to the list.
# The eight notifications of EventQueue must reach a fake through FakeCore, which is the queue.
add_library(gstack_core_fakes STATIC
  fake_core.cpp fake_udm.cpp fake_ausf.cpp fake_smf.cpp fake_amf.cpp fake_pcf.cpp fake_dia.cpp
  fake_upf.cpp)
target_link_libraries(gstack_core_fakes PUBLIC gstack_core_api)
target_include_directories(gstack_core_fakes PUBLIC ${PROJECT_SOURCE_DIR})

add_library(gstack_core_fake_security STATIC fake_security.cpp)
target_link_libraries(gstack_core_fake_security PUBLIC gstack_core_fakes)

# Every api.h must compile without another header in front of it.
set(standalone)
foreach(header types.h security/api.h udm/api.h ausf/api.h smf/api.h amf/api.h pcf/api.h dia/api.h
        upf/api.h)
  string(MAKE_C_IDENTIFIER ${header} name)
  set(source ${CMAKE_CURRENT_BINARY_DIR}/standalone_${name}.cpp)
  set(include "#include \"core/${header}\"\n")
  file(CONFIGURE OUTPUT ${source} CONTENT "${include}${include}")
  list(APPEND standalone ${source})
endforeach()

gstack_add_test(core_fakes_test DEPS gstack_core_fakes gstack_core_fake_security
  SOURCES api_test.cpp fake_core_test.cpp fake_security_test.cpp fake_subscriber_test.cpp
          fake_session_test.cpp fake_policy_test.cpp fake_upf_test.cpp ${standalone})

gstack_add_test(core_schema_test SOURCES schema_test.cpp REQUIRES SQLite::SQLite3)
if(TARGET core_schema_test)
  target_compile_definitions(core_schema_test PRIVATE
    GSTACK_SCHEMA_FILE="${PROJECT_SOURCE_DIR}/src/core/udm/schema.sql")
endif()

if(NOT CMAKE_CROSSCOMPILING)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_test(NAME core_boundaries_test
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/boundaries_test.py
            --cmake ${CMAKE_COMMAND} --compiler ${CMAKE_CXX_COMPILER})
  set_tests_properties(core_boundaries_test PROPERTIES LABELS unit TIMEOUT 120)
endif()
