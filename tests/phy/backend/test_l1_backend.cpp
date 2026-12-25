// The rows for L1 of docs/phy.md 8.2, for the back end that the environment variable
// GSTACK_L1_BACKEND names: cpu (the default) or cuda. The same vectors and criteria for both.

#include <gtest/gtest.h>

#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include "phy/api/l1.h"
#include "tests/phy/backend/checks.h"

namespace gstack::phy::backend {
namespace {

std::string backend_name() {
  const char* const name = std::getenv("GSTACK_L1_BACKEND");  // NOLINT(concurrency-mt-unsafe)
  return name == nullptr ? "cpu" : name;
}

// While the UL of CpuL1 is not in the tree, its DL is all there is to test (CMakeLists.txt).
std::vector<L1Check> checks_to_run() {
  std::vector<L1Check> checks = l1_checks();
  if (GSTACK_CPU_L1_HAS_UPLINK == 0 && backend_name() == "cpu") {
    std::erase_if(checks, [](const L1Check& check) {
      return check.row == Row::Uplink || check.row == Row::UplinkContract;
    });
  }
  return checks;
}

std::string test_name(const testing::TestParamInfo<L1Check>& info) {
  switch (info.param.row) {
    case Row::Downlink:
      return std::string("Downlink") + info.param.name;
    case Row::DownlinkContract:
      return std::string("DownlinkContract") + info.param.name;
    case Row::Uplink:
      return std::string("Uplink") + info.param.name;
    case Row::UplinkContract:
      break;
  }
  return std::string("UplinkContract") + info.param.name;
}

class L1Backend : public testing::TestWithParam<L1Check> {};
INSTANTIATE_TEST_SUITE_P(Phy, L1Backend, testing::ValuesIn(checks_to_run()), test_name);

TEST_P(L1Backend, Keeps) {
  const L1Factory factory{
      .name = backend_name(),
      .make = [](const L1Options& options) { return make_l1(backend_name(), options); },
      .max_dl_budget_us = backend_name() == "cuda" ? 280U : 220U};  // docs/phy.md 6.4
  GetParam().run(factory);
}

TEST(L1BackendNames, UnknownOnesAreRefused) { EXPECT_FALSE(make_l1("fpga", L1Options{})); }

}  // namespace
}  // namespace gstack::phy::backend
