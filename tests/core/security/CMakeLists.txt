gstack_add_test(core_security_test DEPS gstack_core_security REQUIRES OpenSSL::Crypto
  SOURCES aka_test.cpp key_hierarchy_test.cpp nas_security_test.cpp openssl_memory_test.cpp
          suci_test.cpp reference.cpp support.cpp)
if(TARGET core_security_test)
  target_compile_definitions(core_security_test PRIVATE
    GSTACK_SECURITY_VECTORS="${CMAKE_CURRENT_SOURCE_DIR}/vectors_3gpp.txt")
endif()

# Replaces operator delete and searches the real stack, so it is a program of its own.
gstack_add_test(core_security_wipe_test DEPS gstack_core_security REQUIRES OpenSSL::Crypto
  SOURCES wipe_test.cpp support.cpp)
if(TARGET core_security_wipe_test)
  target_compile_definitions(core_security_wipe_test PRIVATE
    GSTACK_SECURITY_VECTORS="${CMAKE_CURRENT_SOURCE_DIR}/vectors_3gpp.txt")
  # The stack of clang's ASan moves locals to the heap with this option.
  set_property(TEST core_security_wipe_test APPEND PROPERTY
    ENVIRONMENT "ASAN_OPTIONS=detect_stack_use_after_return=0")
endif()

gstack_add_fuzz(core_security_fuzz DEPS gstack_core_security REQUIRES OpenSSL::Crypto)

add_subdirectory(tuak)
