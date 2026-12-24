#pragma once

#include <gtest/gtest.h>

#include "tests/core/amf_gmm/support.h"
#include "tests/core/fakes/fake_security.h"

namespace gstack::core::amf::test {

// One subscriber with the toy algorithms, and a phone with its USIM.
class ToyNetwork : public testing::Test {
 protected:
  explicit ToyNetwork(GmmConfig config = {}, uint32_t first_nas_count = 0)
      : ue_(fakes::make_subscriber(kSupi.imsi)), n_(std::move(config)) {
    fakes::fake_security() = {};
    fakes::fake_security().first_nas_count = first_nas_count;
    ue_.first_count = first_nas_count;
    n_.udm.add(fakes::make_subscriber(kSupi.imsi));
    ue_.make_auts = [this](const Rand& rand, Sqn sqn) {
      return fakes::FakeAka(ue_.keys).make_auts(rand, sqn);
    };
  }

  // Registered, connection kFirst
  void register_ue() {
    n_.attach(kFirst, ue_);
    ASSERT_EQ(n_.state(kFirst), State::registered);
  }
  // Registered and idle; the next connection is kSecond.
  void register_and_release() {
    register_ue();
    n_.release(kFirst, ue_);
    ASSERT_EQ(n_.gmm.find(kFirst), nullptr);
  }
  UeContext& context() { return *n_.gmm.find(kSupi); }

  TestUe ue_;
  Network n_;
};

}  // namespace gstack::core::amf::test
