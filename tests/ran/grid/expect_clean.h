#pragma once

#include <gtest/gtest.h>

#include <string>

#include "tests/ran/grid/random_mac.h"

namespace gstack::ran::test {

inline void expect_clean(const RandomMac& mac) {
  EXPECT_EQ(mac.findings.count, 0U);
  for (const std::string& text : mac.findings.texts) ADD_FAILURE() << text;
  EXPECT_EQ(mac.auditor.count(), 0U);
  for (const std::string& text : mac.auditor.findings()) ADD_FAILURE() << text;
  EXPECT_EQ(mac.harq_counters().no_record, 0U);
  EXPECT_EQ(mac.harq_counters().unknown_handle, 0U);
}

}  // namespace gstack::ran::test
