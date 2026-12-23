gstack_add_test(common_crypto_test DEPS gstack_crypto SIMD
  SOURCES crypto_test.cpp kernels_test.cpp standard_vectors.cpp openssl_reference.cpp)

gstack_add_test(common_crypto_wipe_test DEPS gstack_crypto Threads::Threads SIMD
  SOURCES wipe_test.cpp)
# The test searches the real stack; this ASan option of clang builds moves locals to the heap.
foreach(mode scalar native auto)
  set_property(TEST common_crypto_wipe_test.${mode} APPEND PROPERTY
    ENVIRONMENT "ASAN_OPTIONS=detect_stack_use_after_return=0")
endforeach()

# Without the GSTACK_HAVE_* of gstack_crypto its kernels.cpp sees a CPU without AES.
gstack_add_test(common_crypto_startup_test DEPS gstack_crypto SIMD
  SOURCES startup_test.cpp ${PROJECT_SOURCE_DIR}/src/common/crypto/kernels.cpp)

gstack_add_bench(common_crypto_bench DEPS gstack_crypto)
# Own directory: cross builds have no OpenSSL and skip it.
add_subdirectory(openssl)
