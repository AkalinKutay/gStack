# With GSTACK_ONLY: ran/rrc;ran/rrc_codec;common/asn1;common/crypto;common/config;common/buffer;
# common/time;common/rt;common/rt_guard;common/log;common/metrics
gstack_add_test(ran_rrc_codec_test DEPS gstack_ran_rrc)

if(GSTACK_FUZZ)
  gstack_add_fuzz(rrc_codec_fuzz DEPS gstack_ran_rrc)
  # The messages of a UE in tests/vectors/rrc are the seeds.
  add_executable(rrc_codec_seeds write_seeds_fuzz.cpp)
  target_link_libraries(rrc_codec_seeds PRIVATE gstack_options)
  add_test(NAME rrc_codec_fuzz_seeds COMMAND ${GSTACK_TEST_LAUNCHER} $<TARGET_FILE:rrc_codec_seeds>
           ${PROJECT_SOURCE_DIR}/tests/vectors/rrc/uplink.txt
           ${CMAKE_BINARY_DIR}/fuzz/rrc_codec_fuzz/corpus)
  set_tests_properties(rrc_codec_fuzz_seeds PROPERTIES
    LABELS fuzz TIMEOUT 60 FIXTURES_SETUP rrc_codec_corpus ENVIRONMENT "${GSTACK_TEST_ENVIRONMENT}")
  set_tests_properties(rrc_codec_fuzz PROPERTIES FIXTURES_REQUIRED rrc_codec_corpus)
endif()
