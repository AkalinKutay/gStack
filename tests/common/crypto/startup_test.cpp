// A CPU without AES must stop the process at its start and not at the first key. This program has
// its own kernels.cpp, which was compiled without the AES kernels (CMakeLists.txt).

#include <gtest/gtest.h>

#include <cstdio>
#include <cstdlib>
#include <string_view>

#include "common/crypto/kernels.h"
#include "common/types.h"

namespace gstack::crypto {
namespace {

void stopped(const char* file, int line, const char* what) noexcept {
  const bool no_aes = std::string_view(what).starts_with("this CPU has no AES");
  std::fprintf(stderr, "%s:%d: stopped before main(): %s\n", file, line, what);
  std::_Exit(no_aes ? EXIT_SUCCESS : EXIT_FAILURE);
}

// Before the objects of every file, those of kernels.cpp included.
[[gnu::constructor(101)]] void expect_stop() { set_fatal_handler(stopped); }

TEST(Startup, ReachesMainWithoutAesOnlyIfScalarIsRequested) {
  set_fatal_handler(nullptr);
  const char* mode = std::getenv("GSTACK_SIMD");  // NOLINT(concurrency-mt-unsafe)
  ASSERT_TRUE(mode != nullptr && std::string_view(mode) == "scalar") << "main() runs without AES";
  EXPECT_STREQ(detail::aes_kernels().name, "scalar");
  EXPECT_STREQ(detail::snow3g_kernels().name, "scalar");
}

}  // namespace
}  // namespace gstack::crypto
