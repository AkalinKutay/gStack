#include "ran/rrc/codec/downlink.h"

#include <gtest/gtest.h>

#include <numeric>
#include <string>
#include <utility>
#include <vector>

#include "ran/rrc/codec/broadcast.h"
#include "tests/ran/rrc_codec/support.h"

// Every message against the octets of pycrate.
namespace gstack::ran::rrc::test {
namespace {

using Occasion = Reconfiguration::Occasion;

Bytes counting(uint8_t first, size_t size) {
  Bytes octets(size);
  std::iota(octets.begin(), octets.end(), first);
  return octets;
}

// --- Broadcast --------------------------------------------------------------------------------

TEST(RrcBroadcast, MibAndSib1Of20And40Mhz) {
  for (const uint16_t mhz : kBandwidthsMhz) {
    const CellConfig cell = make_test_cell(mhz);
    const std::string suffix = std::to_string(mhz) + "mhz";
    const Result<uint32_t> mib = encode_mib(cell);
    ASSERT_TRUE(mib);
    const Bytes expected = downlink("mib_" + suffix);
    ASSERT_EQ(expected.size(), 3U);
    EXPECT_EQ(mib.value(), uint32_t{expected[0]} << 16 | uint32_t{expected[1]} << 8 | expected[2]);
    EXPECT_EQ(cell.phy.ssb.mib, mib.value());
    expect_octets(encode_sib1(cell, {}), downlink("sib1_" + suffix));
  }
}

TEST(RrcBroadcast, Sib2AndItsScheduling) {
  CellConfig cell = make_test_cell(20);
  cell.ims_emergency_support = true;
  expect_octets(encode_sib1(cell, {.sib2 = true}), downlink("sib1_with_sib2"));
  expect_octets(encode_si(cell), downlink("si_sib2"));
}

TEST(RrcBroadcast, Paging) {
  const std::vector<FiveGSTmsi> ues = {{.amf_set = 1, .amf_pointer = 0, .tmsi = 0x12345678},
                                       {.amf_set = 1023, .amf_pointer = 63, .tmsi = 0xFFFFFFFE}};
  expect_octets(encode_paging(ues), downlink("paging"));
  EXPECT_FALSE(encode_paging({}));
  EXPECT_TRUE(encode_paging(std::vector<FiveGSTmsi>(kMaxPagingRecords, ues[0])));
  EXPECT_FALSE(encode_paging(std::vector<FiveGSTmsi>(kMaxPagingRecords + 1, ues[0])));
}

TEST(RrcBroadcast, ValuesThatSib1CannotCarry) {
  const auto refused = [](const std::string& field, auto change) {
    CellConfig cell = make_test_cell(20);
    change(cell);
    expect_refused(encode_sib1(cell, {}), field);
  };
  refused("preamble_target_power_dbm", [](CellConfig& c) { c.preamble_target_power_dbm = -103; });
  refused("p0_nominal_pusch_dbm", [](CellConfig& c) { c.p0_nominal_pusch_dbm = -95; });
  refused("p0_nominal_pucch_dbm", [](CellConfig& c) { c.p0_nominal_pucch_dbm = -99; });
  refused("q_rx_lev_min_dbm", [](CellConfig& c) { c.q_rx_lev_min_dbm = -129; });
  refused("Q-RxLevMin", [](CellConfig& c) { c.q_rx_lev_min_dbm = -142; });
  refused("ra_response_window_slots", [](CellConfig& c) { c.ra_response_window_slots = 40; });
  refused("ra_response_window_slots", [](CellConfig& c) { c.ra_response_window_slots = 12; });
  refused("tdd.period_slots", [](CellConfig& c) { c.phy.tdd.period_slots = 6; });
  refused("t311_ms", [](CellConfig& c) { c.timers.t311_ms = 2000; });
  refused("time_alignment_ms", [](CellConfig& c) { c.time_alignment_ms = 1000; });
  refused("si_modification_period_frames",
          [](CellConfig& c) { c.si_modification_period_frames = 200; });
  refused("si_modification_period_frames",
          [](CellConfig& c) { c.si_modification_period_frames = 384; });
  refused("pdsch_alloc", [](CellConfig& c) { c.pdsch_alloc[0].n_symbols = 14; });
  const CellConfig cell = make_test_cell(20);
  expect_refused(encode_sib1(cell, {.sib2 = true, .period_frames = 32, .window_slots = 30}),
                 "sib2.window_slots");
  expect_refused(encode_sib1(cell, {.sib2 = true, .period_frames = 8, .window_slots = 320}),
                 "sib2.window_slots");
  // Without SIB2 its values are not looked at.
  EXPECT_TRUE(encode_sib1(cell, {.sib2 = false, .period_frames = 7, .window_slots = 7}));
}

// The other patterns of phy.md 1.5: 2.5 ms, DDDSU
TEST(RrcBroadcast, AnotherTddPattern) {
  CellConfig cell = make_test_cell(20);
  const Bytes before = encode_sib1(cell, {}).value();
  cell.phy.tdd = {
      .period_slots = 5, .dl_slots = 3, .dl_symbols = 10, .ul_slots = 1, .ul_symbols = 2};
  const Result<Bytes> after = encode_sib1(cell, {});
  ASSERT_TRUE(after) << after.error().message;
  EXPECT_NE(after.value(), before);
}

// --- Connection -------------------------------------------------------------------------------

TEST(RrcDownlink, Setup) {
  for (const uint16_t mhz : kBandwidthsMhz) {
    const CellConfig cell = make_test_cell(mhz);
    expect_octets(encode_setup(0, cell, make_test_ue(cell)),
                  downlink("rrc_setup_" + std::to_string(mhz) + "mhz"));
  }
}

TEST(RrcDownlink, MessagesWithoutConfiguration) {
  expect_octets(encode_reject(16), downlink("rrc_reject"));
  EXPECT_FALSE(encode_reject(0));
  EXPECT_FALSE(encode_reject(17));
  expect_octets(encode_security_mode_command(1, {.nea = NeaId::Nea2, .nia = NiaId::Nia2}),
                downlink("security_mode_command"));
  expect_octets(encode_capability_enquiry(2, 78), downlink("ue_capability_enquiry"));
  expect_octets(encode_information_transfer(3, counting(0, 40)),
                downlink("dl_information_transfer"));
  expect_octets(encode_reestablishment(2, 0), downlink("rrc_reestablishment"));
  expect_octets(encode_release(1), downlink("rrc_release"));
  EXPECT_FALSE(encode_release(4));  // the transaction identifier has two bits
}

// --- Reconfiguration --------------------------------------------------------------------------

TEST(RrcReconfiguration, DefaultDrb) {
  Change change(make_test_cell(20));
  change.connect();
  change.l2_before = make_test_ue(change.cell);
  change.drbs_before.clear();
  change.nas.push_back(counting(64, 40));
  change.nas.push_back({0x7E, 0x00});
  expect_octets(change.encode(3), downlink("reconfiguration_default_drb"));
}

// A call of session 2 begins and ends; the session has its default DRB 2 for flow 5.
Change make_call() {
  Change change(make_test_cell(20));
  change.connect();
  for (UeL2Config* const l2 : {&change.l2_before, &change.l2_after}) {
    l2->channels.push_back(data_channel(2));
  }
  DrbConfig ims = data_drb(2, 2, 1U << 5, true);
  ims.cipher = false;
  ims.integrity = true;
  change.drbs_before.push_back(ims);
  change.drbs_after = change.drbs_before;
  change.drbs_after.push_back(voice_drb(3, 2, 2));
  change.l2_after.channels.push_back(voice_channel(3));
  change.l2_after.sched.drx = {.enabled = true,
                               .long_cycle_ms = 40,
                               .start_offset_ms = 3,
                               .on_duration_ms = 10,
                               .inactivity_ms = 10,
                               .rtt_dl_symbols = 56,
                               .rtt_ul_symbols = 56,
                               .retx_dl_slots = 16,
                               .retx_ul_slots = 16};
  return change;
}
TEST(RrcReconfiguration, VoiceDrbAndDrx) {
  Change begin = make_call();
  begin.nas.push_back(counting(0, 16));
  expect_octets(begin.encode(0), downlink("reconfiguration_voice_drb"));

  Change end = make_call();
  std::swap(end.l2_before, end.l2_after);
  std::swap(end.drbs_before, end.drbs_after);
  expect_octets(end.encode(1), downlink("reconfiguration_voice_end"));
}

TEST(RrcReconfiguration, KeyRefresh) {
  Change change(make_test_cell(20));
  change.connect();
  change.occasion = Occasion::KeyRefresh;
  change.refresh = {
      .c_rnti = 0xF001, .t304_ms = 1000, .key_set_change = true, .next_hop_chaining_count = 0};
  expect_octets(change.encode(2), downlink("reconfiguration_key_refresh"));
}

TEST(RrcReconfiguration, UlResourcesAgain) {
  Change change(make_test_cell(20));
  change.connect();
  change.occasion = Occasion::UlResourcesLost;
  expect_octets(change.encode(3), downlink("reconfiguration_ul_resources"));
}

TEST(RrcReconfiguration, AfterReestablishment) {
  Change change(make_test_cell(20));
  change.connect();
  change.occasion = Occasion::AfterReestablishment;
  expect_octets(change.encode(0), downlink("reconfiguration_after_reestablishment"));
}

TEST(RrcReconfiguration, FlowsMoveBetweenDrbs) {
  Change change(make_test_cell(20));
  change.connect();
  change.drbs_before[0].sdap.qfi_mask = 1U << 7 | 1U << 8 | 1U << 9;
  change.drbs_after[0].sdap.qfi_mask = 1U << 9;
  change.drbs_after[0].pdcp.discard_ms = 300;
  change.drbs_after.push_back(data_drb(4, 1, 1U << 7 | 1U << 10, false));
  LogicalChannelConfig channel = data_channel(4);
  channel.priority = 13;
  channel.pbr_kbyte_s = 0;
  change.l2_after.channels.push_back(channel);
  expect_octets(change.encode(1), downlink("reconfiguration_flows"));
}

}  // namespace
}  // namespace gstack::ran::rrc::test
