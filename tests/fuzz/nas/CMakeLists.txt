if(NOT GSTACK_FUZZ)
  return()
endif()

# The committed messages are the seeds; an input needs an octet for the decoder in front of them.
add_executable(fuzz_nas_seeds write_seeds.cpp ${PROJECT_SOURCE_DIR}/tests/core/nas/support.cpp)
target_link_libraries(fuzz_nas_seeds PRIVATE gstack_options gstack_core_nas)
target_include_directories(fuzz_nas_seeds PRIVATE ${PROJECT_SOURCE_DIR})
target_compile_definitions(fuzz_nas_seeds PRIVATE
  GSTACK_NAS_TEST_DIR="${PROJECT_SOURCE_DIR}/tests/core/nas")

gstack_add_fuzz(fuzz_nas DEPS gstack_core_nas)
add_test(NAME fuzz_nas_seeds COMMAND ${GSTACK_TEST_LAUNCHER} $<TARGET_FILE:fuzz_nas_seeds>
         ${CMAKE_BINARY_DIR}/fuzz/fuzz_nas/corpus)
set_tests_properties(fuzz_nas_seeds PROPERTIES
  LABELS fuzz TIMEOUT 60 FIXTURES_SETUP fuzz_nas_corpus ENVIRONMENT "${GSTACK_TEST_ENVIRONMENT}")
set_tests_properties(fuzz_nas PROPERTIES FIXTURES_REQUIRED fuzz_nas_corpus)
