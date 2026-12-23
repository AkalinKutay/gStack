# The Diameter peer of the IMS tests, written without src/core/dia so that it can test it:
#   gstack_fake_diameter   library: codec, HSS and PCF sides, server, requests of the CSCFs
#   fake_diameter          program that serves Kamailio (docs/ims.md 6.7)
if(NOT TARGET OpenSSL::Crypto OR NOT TARGET yaml-cpp::yaml-cpp)
  message(STATUS "tests/ims/fake_diameter: skipped, no OpenSSL or yaml-cpp for ${GSTACK_ARCH}")
  return()
endif()

add_library(gstack_fake_diameter STATIC
  bytes.cpp dictionary.cpp codec.cpp milenage.cpp grammar.cpp hss.cpp pcf.cpp event_log.cpp node.cpp socket.cpp
  control.cpp server.cpp cscf.cpp config.cpp)
target_link_libraries(gstack_fake_diameter
  PUBLIC gstack_options
  PRIVATE OpenSSL::Crypto yaml-cpp::yaml-cpp)
target_include_directories(gstack_fake_diameter PUBLIC ${PROJECT_SOURCE_DIR})

add_executable(fake_diameter fake_diameter.cpp)
target_link_libraries(fake_diameter PRIVATE gstack_fake_diameter)

gstack_add_test(ims_fake_diameter_test DEPS gstack_fake_diameter REQUIRES Threads::Threads
  SOURCES codec_test.cpp milenage_test.cpp cx_test.cpp rx_test.cpp base_test.cpp grammar_test.cpp server_test.cpp
          program_test.cpp)
target_compile_definitions(ims_fake_diameter_test PRIVATE
  GSTACK_FAKE_DIAMETER_PROGRAM="$<TARGET_FILE:fake_diameter>"
  GSTACK_FAKE_DIAMETER_EXAMPLE="${CMAKE_CURRENT_SOURCE_DIR}/example.yaml")
add_dependencies(ims_fake_diameter_test fake_diameter)
