gstack_add_module(gstack_core_security DEPS gstack_core_api REQUIRES OpenSSL::Crypto)
# Own directory: cross builds have no OpenSSL and get only this part of the library. Whoever uses
# more of it needs REQUIRES OpenSSL::Crypto, too.
add_subdirectory(tuak)
