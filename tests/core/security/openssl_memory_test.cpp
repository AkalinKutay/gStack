#include "core/security/openssl_memory.h"

#include <gtest/gtest.h>
#include <openssl/crypto.h>

namespace gstack::core::security {
namespace {

// wipe_test.cpp has the normal case, which needs a process of its own.
TEST(OpensslMemory, CannotBeZeroedOnceOpensslHasSome) {
  void* const block = OPENSSL_malloc(1);
  const Result<void> result = zero_openssl_memory();
  ASSERT_FALSE(result);
  EXPECT_EQ(result.error().code, Errc::invalid_state);
  OPENSSL_free(block);
}

}  // namespace
}  // namespace gstack::core::security
