# With GSTACK_ONLY: ran/rrc;ran/pdcp;ran/mac/dci;ran/dci_rrc;ran/fakes;ran/rrc_ue;common/asn1;
# common/crypto;common/config;common/buffer;common/time;common/rt;common/rt_guard;common/log;
# common/metrics;common/trace
# The network of ../fakes, with UEs that follow TS 38.331 (network.h).
file(GLOB tests CONFIGURE_DEPENDS *_test.cpp)
gstack_add_test(ran_rrc_ue_test
  DEPS gstack_ran_rrc gstack_ran_pdcp gstack_ran_fakes gstack_ran_dci_audit
  REQUIRES OpenSSL::Crypto
  SOURCES ${tests} reference_keys.cpp uplink.cpp test_ue.cpp network.cpp ../rrc_codec/support.cpp
  TIMEOUT 900)
if(TARGET ran_rrc_ue_test)
  target_compile_definitions(ran_rrc_ue_test PRIVATE
    GSTACK_RRC_UE_VECTORS="${CMAKE_CURRENT_SOURCE_DIR}/vectors.txt")
endif()
