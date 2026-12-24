# With GSTACK_ONLY: ran/rrc/codec;ran/rrc/cell;ran/mac/dci;ran/dci_rrc;common/asn1;common/crypto;
# common/config;common/buffer;common/time;common/rt;common/rt_guard
# DciAudit, for every test that sends RRC messages to a UE
add_library(gstack_ran_dci_audit STATIC asn1_tree.cpp dci_audit.cpp)
target_link_libraries(gstack_ran_dci_audit PUBLIC gstack_asn1 gstack_ran_mac GTest::gtest)
target_include_directories(gstack_ran_dci_audit PUBLIC ${PROJECT_SOURCE_DIR})

# The cell and the UE of ../rrc_codec
gstack_add_test(ran_dci_rrc_test DEPS gstack_ran_dci_audit gstack_ran_rrc
                SOURCES dci_rrc_test.cpp ../rrc_codec/support.cpp)
