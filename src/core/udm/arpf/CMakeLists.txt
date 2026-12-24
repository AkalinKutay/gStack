# Authentication vectors for 5G AKA and, through gstack_core_udm_hss, for IMS AKA.
gstack_add_module(gstack_core_udm_arpf
  DEPS gstack_core_udm_store gstack_core_security
  REQUIRES OpenSSL::Crypto)
