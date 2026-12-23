if(NOT GSTACK_FUZZ)
  return()
endif()

add_executable(fuzz_asn1_seeds
  write_seeds.cpp ${PROJECT_SOURCE_DIR}/tests/common/asn1/vectors.cpp)
target_link_libraries(fuzz_asn1_seeds PRIVATE gstack_options gstack_asn1)
target_include_directories(fuzz_asn1_seeds PRIVATE ${PROJECT_SOURCE_DIR})
target_compile_definitions(fuzz_asn1_seeds PRIVATE
  GSTACK_VECTORS_DIR="${PROJECT_SOURCE_DIR}/tests/vectors")

foreach(module rrc ngap)
  set(name fuzz_asn1_${module})
  gstack_add_fuzz(${name} DEPS gstack_asn1)
  # The committed messages are the seeds; an input needs a type octet in front of them.
  add_test(NAME ${name}_seeds COMMAND ${GSTACK_TEST_LAUNCHER} $<TARGET_FILE:fuzz_asn1_seeds>
           ${module} ${CMAKE_BINARY_DIR}/fuzz/${name}/corpus)
  set_tests_properties(${name}_seeds PROPERTIES
    LABELS fuzz TIMEOUT 60 FIXTURES_SETUP ${name}_corpus ENVIRONMENT "${GSTACK_TEST_ENVIRONMENT}")
  set_tests_properties(${name} PROPERTIES FIXTURES_REQUIRED ${name}_corpus)
endforeach()
