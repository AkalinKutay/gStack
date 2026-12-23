// A test program that asks for rt_guard but never enters an RtScope. rt_guard_test runs it once
// linked with rt_guard and once without; it has to fail both times.

#include <gtest/gtest.h>

#include "tests/common/rt_guard/require.h"

GSTACK_REQUIRE_RT_GUARD();

TEST(Required, PassesByItself) {}
