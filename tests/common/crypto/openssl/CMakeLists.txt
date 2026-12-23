gstack_add_test(common_crypto_openssl_test DEPS gstack_crypto REQUIRES OpenSSL::Crypto SIMD
  SOURCES openssl_test.cpp kdf_test.cpp ../openssl_reference.cpp)
