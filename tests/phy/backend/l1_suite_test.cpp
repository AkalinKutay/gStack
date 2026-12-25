// The common tests of the L1 back ends, themselves tested: ReferenceL1 passes all of them.
// l1_faults_test.cpp shows what happens if it breaks a rule.

#include <gtest/gtest.h>

#include <string>

#include "tests/phy/backend/checks.h"
#include "tests/phy/backend/reference_l1.h"

namespace gstack::phy::backend {
namespace {

const auto check_name = [](const auto& info) { return std::string(info.param.name); };

class ReferenceL1Test : public testing::TestWithParam<L1Check> {};
INSTANTIATE_TEST_SUITE_P(Phy, ReferenceL1Test, testing::ValuesIn(l1_checks()), check_name);

TEST_P(ReferenceL1Test, Passes) { GetParam().run(reference_factory(Fault::None)); }

}  // namespace
}  // namespace gstack::phy::backend
