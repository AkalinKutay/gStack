# Needs no OpenSSL: runs in cross builds, too.
gstack_add_test(core_security_tuak_test DEPS gstack_core_security
  SOURCES tuak_test.cpp ../support.cpp)
target_compile_definitions(core_security_tuak_test PRIVATE
  GSTACK_SECURITY_VECTORS="${CMAKE_CURRENT_SOURCE_DIR}/../vectors_3gpp.txt")
