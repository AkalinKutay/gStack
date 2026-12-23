#pragma once

#include <gtest/gtest.h>
#include <sys/auxv.h>

#include "common/rt/guard.h"
#include "tests/common/rt_guard/scopes.h"

// Once, at namespace scope, in every test program that is evidence for "no rt_guard violation". The
// program then fails if rt_guard is not loaded, for example because common/rt_guard is missing in
// GSTACK_ONLY, or if no RtScope was ever entered: such a run has checked nothing.
#define GSTACK_REQUIRE_RT_GUARD()                                               \
  [[maybe_unused]] static const testing::Environment* const rt_guard_required = \
      testing::AddGlobalTestEnvironment(new gstack::rt::RequireRtGuard)

namespace gstack::rt {

// Sanitizer runtimes replace the functions rt_guard needs. The cross build links statically; such a
// program has no dynamic loader (AT_BASE, getauxval(3)) and thus no library.
inline bool rt_guard_expected() noexcept {
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
  return false;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
  return false;
#else
  return getauxval(AT_BASE) != 0;
#endif
#else
  return getauxval(AT_BASE) != 0;
#endif
}

class RequireRtGuard : public testing::Environment {
 public:
  void TearDown() override {
    const testing::UnitTest& tests = *testing::UnitTest::GetInstance();
    if (!rt_guard_expected()) {
      return;
    }
    if (gstack_rt_guard_check == nullptr) {
      ADD_FAILURE() << "rt_guard is not linked; build tests/common/rt_guard as well (GSTACK_ONLY)";
    } else if (gstack_rt_guard_scopes() == 0 &&
               tests.test_to_run_count() == tests.total_test_count()) {
      ADD_FAILURE() << "no RtScope was entered, so rt_guard has checked nothing; threads of a plan "
                       "loaded with realtime: off do not enter one";
    }
  }
};

}  // namespace gstack::rt
