#include <gtest/gtest.h>

#include <initializer_list>
#include <set>

#include "tests/core/amf_gmm/support.h"

namespace gstack::core::amf::test {
namespace {

GmmConfig good() {
  GmmConfig config;
  config.plmn = kPlmn;
  return config;
}

TEST(GmmConfig, DefaultsAreValid) { EXPECT_TRUE(validate(good())); }

TEST(GmmConfig, RefusesWhatHasNoCoding) {
  const auto refused = [](auto change) {
    GmmConfig config = good();
    change(config);
    return !validate(config);
  };
  EXPECT_TRUE(refused([](GmmConfig& c) { c.plmn = {}; }));
  EXPECT_TRUE(refused([](GmmConfig& c) { c.plmn.mnc = "1"; }));
  EXPECT_TRUE(refused([](GmmConfig& c) { c.set_id = 1024; }));
  EXPECT_TRUE(refused([](GmmConfig& c) { c.pointer = 64; }));
  EXPECT_TRUE(refused([](GmmConfig& c) { c.tracking_areas.clear(); }));
  EXPECT_TRUE(refused([](GmmConfig& c) { c.tracking_areas = {0x1000000}; }));
  EXPECT_TRUE(refused([](GmmConfig& c) { c.tracking_areas.assign(17, 1); }));
  EXPECT_TRUE(refused([](GmmConfig& c) { c.slices.clear(); }));
  EXPECT_TRUE(refused([](GmmConfig& c) { c.slices.assign(9, SNssai{}); }));
  EXPECT_TRUE(refused([](GmmConfig& c) { c.integrity_order.clear(); }));
  EXPECT_TRUE(refused([](GmmConfig& c) { c.ciphering_order.clear(); }));
  EXPECT_TRUE(refused([](GmmConfig& c) { c.timers.t3560 = 0s; }));
  EXPECT_TRUE(refused([](GmmConfig& c) { c.timers.t3512 = 1s; }));
  EXPECT_FALSE(refused([](GmmConfig& c) { c.timers.t3512 = 2s; }));
  EXPECT_TRUE(refused([](GmmConfig& c) { c.timers.t3346 = 1s; }));
  EXPECT_TRUE(refused([](GmmConfig& c) { c.timers.t3346 = 41s; }));
  EXPECT_TRUE(refused([](GmmConfig& c) { c.max_ues = 0; }));
  EXPECT_FALSE(refused([](GmmConfig& c) { c.max_ues = 32'767; }));
  EXPECT_TRUE(refused([](GmmConfig& c) { c.max_ues = 32'768; }));
  EXPECT_TRUE(refused([](GmmConfig& c) { c.max_ues = 1U << 31; }));  // Gmm::timers() would be 0
}

// The timers of the network follow the value that the UE gets, not the one it cannot get.
TEST(GmmConfig, ReachableTimerFollowsTheCodedT3512) {
  GmmTimers timers;
  EXPECT_EQ(timers.coded_t3512().octet, 0x05);  // unit 000, 10 minutes, times 5
  EXPECT_EQ(timers.reachable(), 54min);
  timers.t3512 = 54min;  // TS 24.008 table 10.5.163a has 50 and 60 minutes
  EXPECT_EQ(timers.coded_t3512().octet, 0x05);
  EXPECT_EQ(timers.reachable(), 54min);
  timers.t3512 = 63s;
  EXPECT_EQ(timers.reachable(), 62s + 4min);
}

// TS 24.501 9.12.1: an MNC of two digits gets a 0 in front.
TEST(GmmConfig, ServingNetworkName) {
  EXPECT_EQ(serving_network_name({"001", "01"}), "5G:mnc001.mcc001.3gppnetwork.org");
  EXPECT_EQ(serving_network_name({"315", "010"}), "5G:mnc010.mcc315.3gppnetwork.org");
}

TEST(SelectAlgorithms, FirstOfTheListThatTheUeSupports) {
  const GmmConfig config = good();
  const auto select = [&](uint8_t ea, uint8_t ia) {
    return select_algorithms(config, {{ea, ia}, 2});
  };
  // Bit 8 is algorithm 0, bit 7 algorithm 1, bit 6 algorithm 2 (TS 24.501 9.11.3.54).
  EXPECT_EQ(select(0xF0, 0x70), (SelectedAlgorithms{IntegrityAlg::nia2, CipherAlg::nea2}));
  EXPECT_EQ(select(0xC0, 0x40), (SelectedAlgorithms{IntegrityAlg::nia1, CipherAlg::nea1}));
  EXPECT_EQ(select(0x80, 0x20), (SelectedAlgorithms{IntegrityAlg::nia2, CipherAlg::nea0}));
  EXPECT_FALSE(select(0xE0, 0x80));  // NIA0 only, which is off by default
  EXPECT_FALSE(select(0xE0, 0x10));  // NIA3 only
  EXPECT_FALSE(select(0x00, 0xE0));
}

nas::Nssai<8> request(std::initializer_list<SNssai> slices) {
  nas::Nssai<8> out;
  for (const SNssai& slice : slices) {
    out.push_back({slice, {}});
  }
  return out;
}

std::vector<SNssai> list(const nas::Nssai<8>& slices) {
  std::vector<SNssai> out;
  for (const nas::SliceId& slice : slices) {
    out.push_back(slice.snssai);
  }
  return out;
}

TEST(SelectSlices, TS24501_5_5_1_2_4) {
  const SNssai embb{1}, iot{3, 7}, other{2}, unknown{9};
  const std::vector<SNssai> configured{embb, iot};
  const std::vector<SubscribedNssai> subscribed{{embb, true}, {iot, false}, {other, true}};

  SliceSelection s = select_slices(configured, subscribed, request({iot, unknown, iot}));
  EXPECT_EQ(list(s.allowed), std::vector<SNssai>{iot});
  ASSERT_EQ(s.rejected.size(), 1U);
  EXPECT_EQ(s.rejected[0].snssai, unknown);
  EXPECT_EQ(s.rejected[0].cause, nas::SliceRejectCause::not_available_in_plmn);

  // Subscribed, but not configured
  s = select_slices(configured, subscribed, request({other}));
  EXPECT_EQ(list(s.allowed), std::vector<SNssai>{embb});
  EXPECT_EQ(s.rejected.size(), 1U);

  s = select_slices(configured, subscribed, std::nullopt);
  EXPECT_EQ(list(s.allowed), std::vector<SNssai>{embb});
  EXPECT_TRUE(s.rejected.empty());

  s = select_slices({iot}, subscribed, request({embb}));
  EXPECT_TRUE(s.allowed.empty());
  EXPECT_EQ(s.rejected.size(), 1U);
}

// TS 24.501 figures 9.11.3.75.2 and 9.11.3.75.4: type of list 000 and the number of elements
// minus one; then length and cause, SST, SD.
TEST(ExtendedRejectedNssai, Coding) {
  nas::RejectedNssai rejected;
  rejected.push_back({SNssai{2}, nas::SliceRejectCause::not_available_in_plmn});
  EXPECT_EQ(hex(extended_rejected_nssai(rejected)), "001002");
  rejected.push_back(
      {SNssai{3, 0x010203}, nas::SliceRejectCause::not_available_in_registration_area});
  EXPECT_EQ(hex(extended_rejected_nssai(rejected)), "0110024103010203");
}

uint32_t scripted_random() {
  static const std::vector<uint32_t> values{5, 5, 5, 6, 0xFFFFFFFF};
  static size_t next = 0;
  return values.at(next++);
}

TEST(GutiTable, NoValueIsUsedTwice) {
  GmmConfig config = good();
  config.region_id = 2;
  config.set_id = 3;
  config.pointer = 4;
  GutiTable table(config, scripted_random);
  TimerWheel wheel(1, 1'000'000, 0);
  Network network;  // for the reference in the contexts only
  UeContext a(network.gmm, {"001010000000001"}, wheel), b(network.gmm, {"001010000000002"}, wheel);

  const nas::Guti first = table.allocate(a);
  EXPECT_EQ(first, (nas::Guti{*nas::Plmn::from(kPlmn), 2, {3, 4, 5}}));
  const nas::Guti second = table.allocate(b);
  EXPECT_EQ(second.s_tmsi.tmsi, 6U);  // 5 is in use
  EXPECT_EQ(table.find(first), &a);
  EXPECT_EQ(table.find(second.s_tmsi), &b);

  nas::Guti foreign = first;
  foreign.plmn = *nas::Plmn::from({"001", "02"});
  EXPECT_EQ(table.find(foreign), nullptr);
  foreign = first;
  foreign.amf_region_id = 1;
  EXPECT_EQ(table.find(foreign), nullptr);
  foreign = first;
  foreign.s_tmsi.amf_set_id = 1;
  EXPECT_EQ(table.find(foreign), nullptr);
  foreign = first;
  foreign.s_tmsi.amf_pointer = 0;
  EXPECT_EQ(table.find(foreign), nullptr);

  table.release(first);
  EXPECT_EQ(table.find(first), nullptr);
  EXPECT_EQ(table.find(second), &b);
}

TEST(GutiTable, RandomSourceDoesNotRepeat) {
  std::set<uint32_t> values;
  for (int i = 0; i < 1000; ++i) {
    values.insert(secure_random());
  }
  EXPECT_GE(values.size(), 999U);  // a repetition has a chance of 1 in 8600
}

}  // namespace
}  // namespace gstack::core::amf::test
