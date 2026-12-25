#pragma once

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <vector>

#include "tests/ran/sched/closed_loop.h"

// What the tests with ClosedLoop have in common. ClosedLoop::tick() runs the scheduler inside an
// RtScope, so rt_guard sees all of it.
namespace gstack::ran::test {

inline constexpr int64_t kSecond = 2000;  // slots

inline UeSetup full_buffer(double dl_snr_db, double ul_open_db = 15.4, double ul_max_db = 70) {
  UeSetup ue;
  ue.dl_snr_db = dl_snr_db;
  ue.ul_open_db = ul_open_db;
  ue.ul_max_db = ul_max_db;
  ue.flows = std::vector<Flow>{signalling(1), best_effort(1, Traffic::Full, Traffic::Full)};
  return ue;
}

// Nothing collides, and no UE has seen the gNB break a rule of the standards.
inline void expect_clean(ClosedLoop& loop, int sizeless_tbs = 0) {
  EXPECT_EQ(loop.sizeless_tbs(), sizeless_tbs);
  EXPECT_EQ(loop.false_acks(), 0);
  EXPECT_TRUE(loop.findings().empty()) << loop.findings().front();
  EXPECT_EQ(loop.auditor().count(), 0U) << loop.auditor().findings().front();
}

inline double percentile(std::vector<double> values, double share) {
  std::sort(values.begin(), values.end());
  return values.empty()
             ? 0
             : values[static_cast<size_t>(share * static_cast<double>(values.size() - 1))];
}

// Jain's index: 1 if all have the same
inline double fairness(const std::vector<double>& values) {
  const double sum = std::accumulate(values.begin(), values.end(), 0.0);
  const double squares = std::inner_product(values.begin(), values.end(), values.begin(), 0.0);
  return sum * sum / (static_cast<double>(values.size()) * squares);
}

}  // namespace gstack::ran::test
