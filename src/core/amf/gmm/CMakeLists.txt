# 5GMM state machine: registration, identification, 5G AKA, security mode control and the UE
# contexts (core-network.md 2.3 to 2.5).
gstack_add_module(gstack_core_amf_gmm
  DEPS gstack_core_api gstack_core_nas gstack_core_security gstack_common
  REQUIRES OpenSSL::Crypto)
