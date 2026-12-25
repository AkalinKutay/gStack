# With GSTACK_ONLY: ran/rrc;ran/ngap;ran/pdcp;ran/sdap;ran/up;ran/mac/dci;ran/dci_rrc;ran/fakes;
# ran/rekey;common
# New keys through the whole of ran-cp and ran-up (../rrc_voice/gnb.h). Runs itself inside
# "unshare -Urn"; needs unprivileged user namespaces and the kernel module sctp.
set(gnb ../rrc_voice/gnb.cpp ../rrc_voice/n2.cpp ../rrc_voice/ue_drbs.cpp
    ../rrc_ue/network.cpp ../rrc_ue/test_ue.cpp ../rrc_ue/uplink.cpp ../rrc_ue/reference_keys.cpp
    ../rrc_codec/support.cpp ../ngap_proc/amf.cpp ../ngap_proc/support.cpp ../ngap_proc/main.cpp
    ../up/support.cpp ../gtpu/support.cpp)
file(GLOB tests CONFIGURE_DEPENDS *_test.cpp)
gstack_add_test(ran_rekey_test
  DEPS gstack_ran_rrc gstack_ran_ngap gstack_ran_pdcp gstack_ran_sdap gstack_ran_up
       gstack_ran_fakes gstack_ran_dci_audit
  REQUIRES OpenSSL::Crypto SCTP::sctp
  SOURCES ${tests} ${gnb}
  TIMEOUT 600)
