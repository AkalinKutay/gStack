gstack_add_test(ran_pdcp_openssl_test DEPS gstack_ran_pdcp REQUIRES OpenSSL::Crypto
  SOURCES reference_test.cpp ../support.cpp)
