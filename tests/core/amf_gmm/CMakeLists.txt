# The state machine with toy algorithms, whose NAS COUNTs can start anywhere, and registrations
# with the real ones. nas_end_openssl.cpp is the independent UE side of the latter.
# REQUIRES: cross builds have no OpenSSL and therefore no gstack_core_amf_gmm.
gstack_add_test(core_amf_gmm_test
  SOURCES config_test.cpp state_test.cpp registration_test.cpp security_test.cpp timer_test.cpp
          collision_test.cpp session_test.cpp support.cpp nas_end_toy.cpp
  DEPS gstack_core_fakes gstack_core_fake_security gstack_core_amf_gmm
  REQUIRES OpenSSL::Crypto)
gstack_add_test(core_amf_gmm_real_test
  SOURCES real_security_test.cpp support.cpp nas_end_openssl.cpp
  DEPS gstack_core_fakes gstack_core_security gstack_core_amf_gmm
  REQUIRES OpenSSL::Crypto)
gstack_add_fuzz(core_amf_gmm_fuzz SOURCES core_amf_gmm_fuzz.cpp support.cpp nas_end_toy.cpp
  DEPS gstack_core_fakes gstack_core_fake_security gstack_core_amf_gmm
  REQUIRES OpenSSL::Crypto)
