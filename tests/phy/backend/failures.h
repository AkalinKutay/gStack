#pragma once

#include <gtest/gtest-spi.h>
#include <gtest/gtest.h>

#include <cstdio>
#include <exception>

namespace gstack::phy::backend {

// Runs a test and counts its failures instead of reporting them.
template <class Test>
int count_failures(const Test& test) {
  testing::TestPartResultArray results;
  {
    const testing::ScopedFakeTestPartResultReporter reporter(
        testing::ScopedFakeTestPartResultReporter::INTERCEPT_ONLY_CURRENT_THREAD, &results);
    try {
      test();
    } catch (const std::exception& error) {
      ADD_FAILURE() << error.what();
    }
  }
  int failures = 0;
  for (int i = 0; i < results.size(); ++i) {
    failures += results.GetTestPartResult(i).failed() ? 1 : 0;
  }
  if (failures != 0) {
    std::printf("%d failures, the first one: %s\n", failures,
                results.GetTestPartResult(0).message());
  }
  return failures;
}

}  // namespace gstack::phy::backend
