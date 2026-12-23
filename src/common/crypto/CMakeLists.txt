gstack_add_module(gstack_crypto DEPS gstack_common)
gstack_add_kernels(gstack_crypto
  aes_scalar.cpp aes_aesni.cpp aes_vaes.cpp aes_armce.cpp
  snow3g_scalar.cpp snow3g_aesni.cpp snow3g_armce.cpp)
# Own directory: cross builds have no OpenSSL and skip it.
add_subdirectory(kdf)
