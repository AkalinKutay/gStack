# With GSTACK_ONLY: ran/ngap;ran/ngap_codec;common/asn1;common/crypto;common/sctp;common/buffer;
# common/time;common/rt;common/rt_guard.
gstack_add_test(ran_ngap_codec_test DEPS gstack_ran_ngap)

gstack_add_fuzz(ran_ngap_codec_fuzz DEPS gstack_ran_ngap)
if(GSTACK_FUZZ)
  add_executable(ran_ngap_codec_fuzz_seeds write_seeds_fuzz.cpp)
  target_link_libraries(ran_ngap_codec_fuzz_seeds PRIVATE
    gstack_options gstack_ran_ngap GTest::gtest)
  target_include_directories(ran_ngap_codec_fuzz_seeds PRIVATE ${PROJECT_SOURCE_DIR})
  target_compile_definitions(ran_ngap_codec_fuzz_seeds PRIVATE
    GSTACK_VECTORS_DIR="${PROJECT_SOURCE_DIR}/tests/vectors")
  add_test(NAME ran_ngap_codec_fuzz_seeds
    COMMAND ${GSTACK_TEST_LAUNCHER} $<TARGET_FILE:ran_ngap_codec_fuzz_seeds>
            ${CMAKE_BINARY_DIR}/fuzz/ran_ngap_codec_fuzz/corpus)
  set_tests_properties(ran_ngap_codec_fuzz_seeds PROPERTIES
    LABELS fuzz TIMEOUT 60 FIXTURES_SETUP ran_ngap_codec_corpus
    ENVIRONMENT "${GSTACK_TEST_ENVIRONMENT}")
  set_tests_properties(ran_ngap_codec_fuzz PROPERTIES FIXTURES_REQUIRED ran_ngap_codec_corpus)
endif()
