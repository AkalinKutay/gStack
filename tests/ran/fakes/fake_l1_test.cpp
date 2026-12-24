#include "tests/ran/fakes/fake_l1.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

#include "common/buffer/pool.h"
#include "tests/common/rt_guard/require.h"

namespace gstack::ran::fakes {
namespace {

GSTACK_REQUIRE_RT_GUARD();

using phy::DetState;
using phy::ErrorCode;
using phy::MessageId;
using phy::PhyIndication;
using Wake = IPhyPort::Wake;
using Type = PhyIndication::Type;

constexpr Rnti kRnti = 0x4601;

// The reference cell: 7D1S2U with 6:4:4 symbols (phy.md 1.5), L = 2.
phy::ConfigRequest reference_config() {
  phy::ConfigRequest config{};
  config.carrier_n_rb = 51;
  config.sample_rate_hz = 23'040'000;
  config.dl_lead_slots = 2;
  config.tdd = {.period_slots = 10, .dl_slots = 7, .dl_symbols = 6, .ul_slots = 2, .ul_symbols = 4};
  config.ssb.period_ms = 20;
  config.ssb.offset_to_point_a = 28;  // the SSB touches CRB 14 ... 34
  config.ssb.k_ssb = 10;
  return config;
}

bool dl_slot(SlotPoint slot) { return slot.slot % 10 <= 7; }
bool ul_slot(SlotPoint slot) { return slot.slot % 10 >= 7; }
bool ssb_slot(SlotPoint slot) { return slot.slot == 0 && slot.sfn % 2 == 0; }

phy::PuschPdu pusch(uint32_t handle, uint8_t harq_id = 0, bool new_data = true, uint8_t rv = 0) {
  phy::PuschPdu pdu{};
  pdu.handle = handle;
  pdu.rnti = kRnti;
  pdu.harq_id = harq_id;
  pdu.new_data = new_data;
  pdu.rv = rv;
  pdu.tb_size_bytes = 100;
  pdu.ldpc_base_graph = 2;
  return pdu;
}

phy::PdschPdu pdsch(uint32_t tb_size_bytes, uint16_t pdu_index = 0) {
  phy::PdschPdu pdu{};
  pdu.pdu_index = pdu_index;
  pdu.tb_size_bytes = tb_size_bytes;
  pdu.tbs_lbrm_bytes = 10'000;
  pdu.bwp_size = 51;
  pdu.freq.type = phy::kFreqAllocRange;
  pdu.freq.n_vrb = 14;
  return pdu;
}

phy::PucchPdu pucch(uint32_t handle, uint16_t harq_bits, Rnti rnti = kRnti) {
  phy::PucchPdu pdu{};
  pdu.handle = handle;
  pdu.rnti = rnti;
  pdu.format = 2;
  pdu.harq_bits = harq_bits;
  return pdu;
}

FakeL1::PuschOutcome received(bool good, std::vector<uint8_t> tb = {}) {
  FakeL1::PuschOutcome outcome;
  outcome.state = DetState::Present;
  outcome.good = good;
  outcome.tb = std::move(tb);
  return outcome;
}

class FakeL1Test : public testing::Test {
 protected:
  void start() {
    control(phy::PhyControlRequest::Type::Config);
    control(phy::PhyControlRequest::Type::Start);
  }
  phy::ControlResponse control(phy::PhyControlRequest::Type type) {
    phy::PhyControlRequest request{};
    request.type = type;
    request.config = reference_config();
    EXPECT_TRUE(l1_.send_control(request));
    EXPECT_EQ(l1_.wait(tick_), Wake::Control);
    const std::vector<PhyIndication> found = poll_all();
    EXPECT_EQ(found.size(), 1U);
    EXPECT_EQ(found.at(0).type, Type::Control);
    return found.at(0).control;
  }

  std::vector<PhyIndication> poll_all() {
    std::vector<PhyIndication> found;
    PhyIndication indication{};
    while (l1_.poll(indication)) {
      found.push_back(indication);
      if (indication.type == Type::RxData) {
        data_.push_back(BufferPtr::adopt(indication.rx_data.tb));
      }
    }
    return found;
  }

  // One tick of a MAC with nothing to say, except for what was put into ul_ and dl_. The requests
  // go out in the tick whose target is a slot of the right kind.
  std::vector<PhyIndication> tick() {
    EXPECT_EQ(l1_.wait(tick_), Wake::Tick);
    std::vector<PhyIndication> found = poll_all();
    respond();
    l1_.yield();
    return found;
  }
  void respond() {
    const SlotPoint slot = tick_.target;
    if (dl_slot(slot)) {
      dl_.dl_tti.slot = dl_.ul_dci.slot = dl_.tx_data.slot = slot;
      if (ssb_slot(slot)) {
        dl_.dl_tti.ssb.push_back({.block_index = 0, .mib = 0x800001});
      }
      EXPECT_TRUE(l1_.send_dl(dl_));
      dl_ = {};
    }
    if (ul_slot(slot)) {
      ul_.slot = slot;
      ul_.pusch_due = slot + 5;
      EXPECT_TRUE(l1_.send_ul(ul_));
      ul_slots_.push_back(slot);
      ul_ = {};
    }
  }
  // Ticks until something other than an empty list comes back; fails after a frame.
  std::vector<PhyIndication> tick_until_result() {
    for (int i = 0; i < 20; ++i) {
      std::vector<PhyIndication> found = tick();
      if (!found.empty()) {
        return found;
      }
    }
    ADD_FAILURE() << "no result";
    return {};
  }
  std::vector<PhyIndication> stop() {
    phy::PhyControlRequest request{};
    request.type = phy::PhyControlRequest::Type::Stop;
    EXPECT_TRUE(l1_.send_control(request));
    std::vector<PhyIndication> found;
    while (l1_.wait(tick_) == Wake::Tick) {
      const std::vector<PhyIndication> more = poll_all();
      found.insert(found.end(), more.begin(), more.end());
      l1_.yield();
    }
    const std::vector<PhyIndication> more = poll_all();
    found.insert(found.end(), more.begin(), more.end());
    return found;
  }

  FakeRan ran_;
  FakeL1 l1_{ran_};
  phy::SlotIndication tick_{};
  phy::DlSlotRequest dl_;
  phy::UlTtiRequest ul_;
  std::vector<SlotPoint> ul_slots_;
  std::vector<BufferPtr> data_;
};
using FakeL1DeathTest = FakeL1Test;

TEST_F(FakeL1Test, FollowsTheStateMachine) {
  EXPECT_TRUE(l1_.idle());
  l1_.notify_command();
  EXPECT_FALSE(l1_.idle());
  EXPECT_EQ(l1_.wait(tick_), Wake::Command);

  // phy.md 6.3: the faulty field comes right before the answer.
  l1_.fail_control(ErrorCode::InvalidConfig, 7);
  phy::PhyControlRequest request{};
  request.type = phy::PhyControlRequest::Type::Config;
  request.config = reference_config();
  ASSERT_TRUE(l1_.send_control(request));
  EXPECT_EQ(l1_.wait(tick_), Wake::Control);
  const std::vector<PhyIndication> refused = poll_all();
  ASSERT_EQ(refused.size(), 2U);
  EXPECT_EQ(refused[0].error.pdu_type, phy::PduType::ConfigField);
  EXPECT_EQ(refused[0].error.pdu, 7U);
  EXPECT_EQ(refused[1].control.message, MessageId::Config);
  EXPECT_EQ(refused[1].control.code, ErrorCode::InvalidConfig);
  start();
  EXPECT_TRUE(l1_.running());

  // phy.md 6.2: target = slot on the air + L + 1, one tick for every slot.
  tick();
  const SlotPoint first = l1_.on_air();
  EXPECT_EQ(tick_.target, first + 3);
  EXPECT_EQ(tick_.air_start_sample, uint64_t{slot_index(first) + 3} * 11'520);
  for (int i = 1; i <= 40; ++i) {
    tick();
    EXPECT_EQ(l1_.on_air(), first + i);
    EXPECT_EQ(tick_.target, first + i + 3);
  }
  EXPECT_LT(l1_.on_air().sfn, first.sfn) << "the SFN did not wrap";
  EXPECT_FALSE(l1_.dl_requests.empty());

  const std::vector<PhyIndication> found = stop();
  ASSERT_EQ(found.size(), 1U);
  EXPECT_EQ(found[0].control.message, MessageId::Stop);
  EXPECT_FALSE(l1_.running());
  EXPECT_TRUE(l1_.idle());
  const SlotPoint last = l1_.on_air();
  const uint64_t last_ns = tick_.mono_ns;
  start();
  EXPECT_TRUE(l1_.running());
  tick();
  EXPECT_EQ(l1_.on_air(), last + 1) << "the clock runs on over Stop and Start";
  EXPECT_GT(tick_.mono_ns, last_ns);
}

TEST_F(FakeL1Test, ReportsAPuschAndItsUciOnce) {
  start();
  l1_.on_pusch = [](const phy::PuschPdu&, SlotPoint) {
    FakeL1::PuschOutcome outcome = received(true, {1, 2, 3});
    outcome.ticks = 5;
    outcome.uci.harq = {.state = DetState::Present, .bits = {true, false, true}};
    outcome.uci.csi1.state = DetState::Dtx;
    return outcome;
  };
  phy::PuschPdu pdu = pusch(7);
  pdu.uci.harq_bits = 3;
  pdu.uci.csi1_bits = 4;
  ul_.pusch.push_back(pdu);
  std::vector<PhyIndication> found = tick_until_result();
  const SlotPoint sent = ul_slots_.at(0);

  // The UCI does not wait for the LDPC decoder: slot + 2, the data in slot + 5.
  ASSERT_EQ(found.size(), 1U);
  EXPECT_EQ(l1_.on_air(), sent + 2);
  EXPECT_EQ(found[0].slot, sent);
  ASSERT_EQ(found[0].type, Type::Uci);
  const phy::UciEntry& uci = found[0].uci;
  EXPECT_EQ(uci.handle, 7U);
  EXPECT_EQ(uci.source, phy::UciEntry::Source::Pusch);
  EXPECT_EQ(uci.harq.n_bits, 3);
  EXPECT_EQ(uci.harq.detection.state, DetState::Present);
  EXPECT_EQ(uci.payload[0], 0b1010'0000);  // the first bit is the most significant one
  EXPECT_EQ(uci.csi1.bit_offset, 3);
  EXPECT_EQ(uci.csi1.n_bits, 4);
  EXPECT_EQ(uci.csi1.detection.state, DetState::Dtx);
  EXPECT_EQ(uci.sr.n_bits, 0);
  EXPECT_EQ(l1_.open_results(), 1U);
  EXPECT_EQ(l1_.tb_ul_held(), 1U);

  found = tick_until_result();
  EXPECT_EQ(l1_.on_air(), sent + 5);
  ASSERT_EQ(found.size(), 2U);
  ASSERT_EQ(found[0].type, Type::Crc);
  EXPECT_TRUE(found[0].crc.tb_ok);
  EXPECT_EQ(found[0].crc.handle, 7U);
  ASSERT_EQ(found[1].type, Type::RxData);
  EXPECT_EQ(found[1].rx_data.handle, 7U);
  ASSERT_EQ(data_.size(), 1U);
  ASSERT_EQ(data_[0].bytes().size(), 100U);
  EXPECT_EQ(copy_of(data_[0].bytes().first(4)), (std::vector<uint8_t>{1, 2, 3, 0}));
  EXPECT_EQ(l1_.open_results(), 0U);
  EXPECT_EQ(l1_.tb_ul_held(), 0U);
}

TEST_F(FakeL1Test, WithoutAUeEverythingIsDtx) {
  start();
  ul_.pusch.push_back(pusch(1));
  ul_.pucch.push_back(pucch(2, 1, kRnti + 1));
  std::set<uint32_t> handles;
  while (l1_.open_results() > 0 || handles.empty()) {
    for (const PhyIndication& found : tick()) {
      if (found.type == Type::Crc) {
        EXPECT_EQ(found.crc.pusch.state, DetState::Dtx);
        EXPECT_FALSE(found.crc.tb_ok);
        handles.insert(found.crc.handle);
      } else {
        ASSERT_EQ(found.type, Type::Uci);
        EXPECT_EQ(found.uci.harq.detection.state, DetState::Dtx);
        handles.insert(found.uci.handle);
      }
    }
  }
  EXPECT_EQ(handles, (std::set<uint32_t>{1, 2}));
  EXPECT_EQ(l1_.tb_ul_held(), 0U);
}

// phy.md 6.1: which records exist, and what a retransmission can be decoded with.
TEST_F(FakeL1Test, KeepsHarqRecordsLikeL1) {
  start();
  DetState state = DetState::Present;
  bool good = false;
  l1_.on_pusch = [&](const phy::PuschPdu&, SlotPoint) {
    FakeL1::PuschOutcome outcome = received(good);
    outcome.state = state;
    return outcome;
  };
  const auto send = [&](bool new_data, uint8_t rv) {
    static uint32_t handle = 100;
    ul_.pusch.push_back(pusch(++handle, 3, new_data, rv));
    std::vector<PhyIndication> found = tick_until_result();
    EXPECT_EQ(found.at(0).type, Type::Crc);
    return found.at(0).crc;
  };
  // The first transmission is lost; RV 2 alone does not decode, although the channel is good now.
  state = DetState::Dtx;
  EXPECT_EQ(send(true, 0).pusch.state, DetState::Dtx);
  EXPECT_EQ(l1_.tb_ul_held(), 0U);
  state = DetState::Present;
  good = true;
  EXPECT_FALSE(send(false, 2).tb_ok);
  EXPECT_EQ(l1_.tb_ul_held(), 1U);
  EXPECT_TRUE(send(false, 0).tb_ok);
  EXPECT_EQ(l1_.tb_ul_held(), 0U);

  // A retransmission is combined with what came before; a DTX in between changes nothing.
  good = false;
  EXPECT_FALSE(send(true, 0).tb_ok);
  state = DetState::Dtx;
  EXPECT_FALSE(send(false, 2).tb_ok);
  EXPECT_EQ(l1_.tb_ul_held(), 1U);
  state = DetState::Present;
  good = true;
  EXPECT_TRUE(send(false, 2).tb_ok);

  // A new TB replaces a record, also if the UE does not send it.
  good = false;
  send(true, 0);
  EXPECT_EQ(l1_.tb_ul_held(), 1U);
  state = DetState::Dtx;
  send(true, 0);
  EXPECT_EQ(l1_.tb_ul_held(), 0U);
}

TEST_F(FakeL1Test, ReleaseDetachesARunningDecoder) {
  start();
  l1_.on_pusch = [](const phy::PuschPdu& pdu, SlotPoint) {
    FakeL1::PuschOutcome outcome = received(true, {static_cast<uint8_t>(pdu.handle)});
    outcome.ticks = 7;
    return outcome;
  };
  // Slot 8 carries a TB; the request for slot 9 releases the process and uses it again.
  while (tick_.target.slot % 10 != 7) {
    tick();
  }
  ul_.pusch.push_back(pusch(1, 5));
  tick();
  ul_.harq_release.push_back({.rnti = kRnti, .harq_mask = 1U << 5});
  ul_.pusch.push_back(pusch(2, 5));
  tick();
  std::map<uint32_t, phy::CrcEntry> results;
  while (results.size() < 2) {
    for (const PhyIndication& found : tick()) {
      if (found.type == Type::Crc) {
        EXPECT_TRUE(results.emplace(found.crc.handle, found.crc).second);
      } else {
        EXPECT_EQ(found.rx_data.handle, 2U);
      }
    }
  }
  EXPECT_EQ(results.at(1).pusch.state, DetState::NotProcessed);
  EXPECT_FALSE(results.at(1).tb_ok);
  EXPECT_TRUE(results.at(2).tb_ok);
  ASSERT_EQ(data_.size(), 1U);
  EXPECT_EQ(data_[0].bytes()[0], 2);
  EXPECT_EQ(l1_.tb_ul_held(), 0U);
}

// L2 gives up a process, or the UE, and sends nothing in its place.
TEST_F(FakeL1Test, ReleaseAloneFreesTheRecord) {
  start();
  bool good = false;
  l1_.on_pusch = [&](const phy::PuschPdu&, SlotPoint) {
    FakeL1::PuschOutcome outcome = received(good);
    outcome.ticks = good ? 7 : 2;
    return outcome;
  };
  ul_.pusch.push_back(pusch(1, 5));
  tick_until_result();
  EXPECT_EQ(l1_.tb_ul_held(), 1U);
  ul_.harq_release.push_back({.rnti = kRnti, .harq_mask = 0xFFFF});
  for (int i = 0; i < 20; ++i) {
    tick();
  }
  EXPECT_EQ(l1_.tb_ul_held(), 0U);

  good = true;  // and now while the decoder runs
  while (tick_.target.slot % 10 != 7) {
    tick();
  }
  ul_.pusch.push_back(pusch(2, 5));
  tick();
  ul_.harq_release.push_back({.rnti = kRnti, .harq_mask = 1U << 5});
  const std::vector<PhyIndication> found = tick_until_result();
  ASSERT_EQ(found.size(), 1U);
  EXPECT_EQ(found[0].crc.handle, 2U);
  EXPECT_EQ(found[0].crc.pusch.state, DetState::NotProcessed);
  // The decoder of slot 8 gives up as soon as slot 9 with the HarqRelease is over, not in slot 15.
  EXPECT_EQ(l1_.on_air(), found[0].slot + 3);
  EXPECT_EQ(l1_.tb_ul_held(), 0U);
}

TEST_F(FakeL1Test, AnEmptyPoolStopsTheDecoderOnly) {
  FakeRan ran;
  FakeL1 l1(ran, 1);
  // The only block is with L2.
  std::vector<BufferPtr> held;
  phy::PhyControlRequest request{};
  request.config = reference_config();
  for (const auto type :
       {phy::PhyControlRequest::Type::Config, phy::PhyControlRequest::Type::Start}) {
    request.type = type;
    PhyIndication control{};
    ASSERT_TRUE(l1.send_control(request));
    ASSERT_EQ(l1.wait(tick_), Wake::Control);
    ASSERT_TRUE(l1.poll(control));
    ASSERT_FALSE(l1.poll(control));
  }
  l1.on_pusch = [](const phy::PuschPdu&, SlotPoint) { return received(true); };
  std::vector<std::pair<uint32_t, bool>> crcs;
  std::vector<uint32_t> exhausted;
  uint32_t handle = 0;
  for (int i = 0; i < 40; ++i) {
    ASSERT_EQ(l1.wait(tick_), Wake::Tick);
    PhyIndication found{};
    while (l1.poll(found)) {
      if (found.type == Type::RxData) {
        held.push_back(BufferPtr::adopt(found.rx_data.tb));
      } else if (found.type == Type::Crc) {
        EXPECT_EQ(found.crc.pusch.state, DetState::Present);
        crcs.emplace_back(found.crc.handle, found.crc.tb_ok);
      } else {
        EXPECT_EQ(found.error.code, ErrorCode::PoolExhausted);
        EXPECT_EQ(found.error.pdu_type, phy::PduType::Pusch);
        EXPECT_EQ(found.error.pdu, crcs.back().first + 1) << "not right before its Crc";
        exhausted.push_back(found.error.pdu);
      }
    }
    const SlotPoint slot = tick_.target;
    if (dl_slot(slot)) {
      phy::DlSlotRequest dl;
      dl.dl_tti.slot = dl.ul_dci.slot = dl.tx_data.slot = slot;
      if (ssb_slot(slot)) {
        dl.dl_tti.ssb.push_back({.block_index = 0, .mib = 0});
      }
      ASSERT_TRUE(l1.send_dl(dl));
    }
    if (ul_slot(slot)) {
      phy::UlTtiRequest ul;
      ul.slot = slot;
      ul.pusch_due = slot + 5;
      if (slot.slot % 10 == 8 && handle < 3) {
        ++handle;
        // The second TB waits for a block; its retransmission comes when L2 has given one back.
        ul.pusch.push_back(pusch(handle, handle == 1 ? 0 : 1, handle != 3, handle == 3 ? 2 : 0));
        if (handle == 3) {
          held.clear();
        }
      }
      ASSERT_TRUE(l1.send_ul(ul));
    }
    l1.yield();
  }
  EXPECT_EQ(crcs, (std::vector<std::pair<uint32_t, bool>>{{1, true}, {2, false}, {3, true}}));
  EXPECT_EQ(exhausted, std::vector<uint32_t>{2});
}

TEST_F(FakeL1Test, SendsEveryDlSlotAndReportsTheMissedOnes) {
  start();
  std::map<uint32_t, FakeL1::DlOutcome> faults;
  std::vector<uint32_t> on_air;
  std::vector<uint8_t> bytes;
  l1_.on_dl = [&](const FakeL1::DlSlot& slot) {
    const uint32_t index = slot_index(slot.request.dl_tti.slot);
    on_air.push_back(index);
    for (const std::span<const uint8_t> tb : slot.tbs) {
      bytes = copy_of(tb);
    }
    const auto fault = faults.find(index);
    return fault == faults.end() ? FakeL1::DlOutcome::Sent : fault->second;
  };
  while (tick_.target.slot != 0 || ssb_slot(tick_.target)) {
    tick();
  }
  const SlotPoint base = tick_.target;
  faults[slot_index(base + 1)] = FakeL1::DlOutcome::LateRequest;
  faults[slot_index(base + 2)] = FakeL1::DlOutcome::SlotMissed;
  faults[slot_index(base + 3)] = FakeL1::DlOutcome::SlotMissedUnreported;
  const std::array<uint8_t, 3> data{9, 8, 7};
  BufferPtr tb = ran_.buffer(data);
  dl_.dl_tti.pdsch.push_back(pdsch(3, 4));
  dl_.tx_data.tbs.push_back({.pdu_index = 4, .tb = tb.release()});
  on_air.clear();

  std::vector<std::pair<uint32_t, ErrorCode>> errors;
  while (l1_.on_air() != base + 10) {
    for (const PhyIndication& found : tick()) {
      ASSERT_EQ(found.type, Type::Error);
      EXPECT_EQ(found.error.message, MessageId::DlTti);
      EXPECT_EQ(found.slot, l1_.on_air());
      errors.emplace_back(slot_index(found.slot), found.error.code);
    }
  }
  EXPECT_EQ(errors, (std::vector<std::pair<uint32_t, ErrorCode>>{
                        {slot_index(base + 1), ErrorCode::LateRequest},
                        {slot_index(base + 2), ErrorCode::SlotMissed}}));
  EXPECT_EQ(bytes, (std::vector<uint8_t>{9, 8, 7}));
  // Slots 8 and 9 have no DL symbols.
  std::vector<uint32_t> expected;
  for (int i = -2; i <= 10; ++i) {
    if (dl_slot(base + i)) {
      expected.push_back(slot_index(base + i));
    }
  }
  EXPECT_EQ(on_air, expected);
}

TEST_F(FakeL1Test, ALateUlRequestIsClosedAsNotProcessed) {
  start();
  l1_.on_pusch = [](const phy::PuschPdu&, SlotPoint) { return received(true); };
  l1_.on_prach = [](const phy::PrachPdu&, SlotPoint) { return std::vector<phy::RachEntry>(1); };
  bool late = true;
  l1_.ul_late = [&](SlotPoint) { return late; };
  ul_.pusch.push_back(pusch(1));
  ul_.pucch.push_back(pucch(2, 2, kRnti + 1));
  ul_.prach.push_back({});
  std::vector<PhyIndication> found = tick_until_result();
  ASSERT_EQ(found.size(), 1U);
  EXPECT_EQ(found[0].error.message, MessageId::UlTti);
  EXPECT_EQ(found[0].error.code, ErrorCode::LateRequest);
  EXPECT_EQ(found[0].error.pdu_type, phy::PduType::None);
  late = false;
  found = tick();
  ASSERT_EQ(found.size(), 2U);
  EXPECT_EQ(found[0].uci.harq.detection.state, DetState::NotProcessed);
  EXPECT_EQ(found[1].crc.pusch.state, DetState::NotProcessed);
  EXPECT_FALSE(found[1].crc.tb_ok);
  EXPECT_EQ(l1_.open_results(), 0U);

  ul_.prach.push_back({});
  found = tick_until_result();
  ASSERT_EQ(found.size(), 1U);
  EXPECT_EQ(found[0].type, Type::Rach);
  EXPECT_EQ(l1_.on_air(), found[0].slot + 2);
}

// phy.md 6.4: L2 has to look at ind_ul once more after the ControlResponse.
TEST_F(FakeL1Test, StopClosesWhatIsOpen) {
  start();
  l1_.on_pusch = [](const phy::PuschPdu&, SlotPoint) {
    FakeL1::PuschOutcome outcome = received(true);
    outcome.ticks = 9;
    return outcome;
  };
  BufferPtr tb = ran_.buffer(std::array<uint8_t, 2>{1, 2});
  while (tick_.target.slot % 10 != 7) {
    tick();
  }
  ul_.pusch.push_back(pusch(1));  // slot 8: being decoded at Stop
  tick();
  ul_.pusch.push_back(pusch(2, 1));  // slot 9: not received before Stop
  tick();
  dl_.dl_tti.pdsch.push_back(pdsch(2));
  dl_.tx_data.tbs.push_back({.pdu_index = 0, .tb = tb.release()});
  tick();  // slot 0: not sent before Stop
  tick();

  const std::vector<PhyIndication> found = stop();
  ASSERT_EQ(found.size(), 3U);
  EXPECT_EQ(found[0].type, Type::Control);
  EXPECT_EQ(found[1].crc.handle + found[2].crc.handle, 3U);
  for (size_t i : {1U, 2U}) {
    EXPECT_EQ(found[i].type, Type::Crc);
    EXPECT_EQ(found[i].crc.pusch.state, DetState::NotProcessed);
  }
  EXPECT_TRUE(data_.empty());
  EXPECT_EQ(l1_.open_results(), 0U);
  EXPECT_EQ(l1_.tb_ul_held(), 0U);
}

// phy.md 6.4: a TB that is decoded when Stop comes has its usual result, with the data after the
// ControlResponse. Only the decoders that still run are cancelled.
TEST_F(FakeL1Test, StopReportsWhatIsDecoded) {
  start();
  l1_.on_pusch = [](const phy::PuschPdu& pdu, SlotPoint) {
    FakeL1::PuschOutcome outcome = received(true, {static_cast<uint8_t>(pdu.handle)});
    outcome.ticks = static_cast<int32_t>(pdu.handle);
    return outcome;
  };
  while (tick_.target.slot % 10 != 7) {
    tick();
  }
  const SlotPoint slot = tick_.target + 1;
  for (const uint32_t handle : {2U, 3U, 4U, 5U}) {  // ready so many ticks after the slot
    phy::PuschPdu pdu = pusch(handle);
    pdu.rnti = static_cast<Rnti>(kRnti + handle);
    ul_.pusch.push_back(pdu);
  }
  while (l1_.on_air() != slot + 1) {
    EXPECT_TRUE(tick().empty());
  }
  const std::vector<PhyIndication> found = stop();  // one tick, then the ControlResponse
  std::vector<std::tuple<Type, uint32_t, bool>> results;
  for (const PhyIndication& result : found) {
    if (result.type == Type::Crc) {
      results.emplace_back(result.type, result.crc.handle, result.crc.tb_ok);
      EXPECT_EQ(result.crc.pusch.state,
                result.crc.tb_ok ? DetState::Present : DetState::NotProcessed);
    } else {
      results.emplace_back(result.type, result.type == Type::RxData ? result.rx_data.handle : 0,
                           true);
    }
  }
  EXPECT_EQ(results, (std::vector<std::tuple<Type, uint32_t, bool>>{{Type::Crc, 2, true},
                                                                    {Type::RxData, 2, true},
                                                                    {Type::Control, 0, true},
                                                                    {Type::Crc, 3, true},
                                                                    {Type::RxData, 3, true},
                                                                    {Type::Crc, 4, false},
                                                                    {Type::Crc, 5, false}}));
  ASSERT_EQ(data_.size(), 2U);
  EXPECT_EQ(data_[1].bytes()[0], 3);
  EXPECT_EQ(l1_.open_results(), 0U);
  EXPECT_EQ(l1_.tb_ul_held(), 0U);
}

// The rule of phy.md 6.2, over random requests, results, late slots, releases and stops. What is
// expected comes from the requests alone.
TEST_F(FakeL1Test, EveryPduGetsExactlyOneResult) {
  ran_.stop_recording();
  std::mt19937 random(1);
  const auto chance = [&](unsigned percent) { return random() % 100 < percent; };
  const auto state = [&] {
    return chance(70) ? DetState::Present : chance(80) ? DetState::Dtx : DetState::NotProcessed;
  };
  const auto part = [&](DetState found, uint16_t bits) {
    FakeL1::UciPart result{.state = found, .bits = std::vector<bool>(bits)};
    result.crc = chance(10) ? phy::CrcStatus::Fail : phy::CrcStatus::Ok;
    return result;
  };
  l1_.on_pusch = [&](const phy::PuschPdu& pdu, SlotPoint) {
    FakeL1::PuschOutcome outcome;
    outcome.state = state();
    outcome.good = chance(60);
    outcome.deadline_hit = chance(10);
    outcome.pool_exhausted = chance(5);
    outcome.ticks = 2 + static_cast<int32_t>(random() % 12);
    outcome.uci.ticks = 2 + static_cast<int32_t>(random() % 3);
    outcome.uci.harq = part(outcome.state, pdu.uci.harq_bits);
    outcome.uci.csi1 = part(outcome.state, pdu.uci.csi1_bits);
    return outcome;
  };
  l1_.on_pucch = [&](const phy::PucchPdu& pdu, SlotPoint) {
    FakeL1::UciOutcome outcome;
    outcome.ticks = 2 + static_cast<int32_t>(random() % 6);
    outcome.harq = part(state(), pdu.harq_bits);
    return outcome;
  };
  l1_.ul_late = [&](SlotPoint) { return chance(5); };

  struct Expected {
    SlotPoint slot{};
    int crc = 0, uci = 0, data = 0;
    int crc_seen = 0, uci_seen = 0, data_seen = 0;
  };
  std::map<uint32_t, Expected> expected;
  struct Process {
    bool busy = false, retransmit = false;
    uint32_t handle = 0;  // of the transmission that counts
  };
  std::map<std::pair<Rnti, uint8_t>, Process> processes;
  uint32_t handle = 0;
  size_t pdus = 0, stops = 0, exhausted = 0, after_stop = 0;

  const auto check = [&](const std::vector<PhyIndication>& found) {
    for (size_t i = 0; i < found.size(); ++i) {
      if (found[i].type == Type::Crc) {
        const phy::CrcEntry& crc = found[i].crc;
        Expected& pdu = expected.at(crc.handle);
        ++pdu.crc_seen;
        pdu.data = crc.tb_ok ? 1 : 0;
        EXPECT_EQ(found[i].slot, pdu.slot);
        EXPECT_TRUE(!crc.tb_ok || crc.pusch.state == DetState::Present);
        ASSERT_TRUE(!crc.tb_ok || (i + 1 < found.size() && found[i + 1].type == Type::RxData &&
                                   found[i + 1].rx_data.handle == crc.handle));
        Process& process = processes[{crc.rnti, crc.harq_id}];
        if (process.busy && process.handle == crc.handle) {
          process = {.busy = false, .retransmit = !crc.tb_ok, .handle = 0};
        }
      } else if (found[i].type == Type::RxData) {
        ++expected.at(found[i].rx_data.handle).data_seen;
        after_stop += l1_.running() ? 0U : 1U;
      } else if (found[i].type == Type::Error && found[i].error.code == ErrorCode::PoolExhausted) {
        // Right before its Crc
        ASSERT_LT(i + 1, found.size());
        ASSERT_EQ(found[i + 1].type, Type::Crc);
        EXPECT_EQ(found[i].error.pdu, found[i + 1].crc.handle);
        EXPECT_FALSE(found[i + 1].crc.tb_ok);
        ++exhausted;
      } else if (found[i].type == Type::Uci) {
        ++expected.at(found[i].uci.handle).uci_seen;
        EXPECT_EQ(found[i].slot, expected.at(found[i].uci.handle).slot);
      }
      if (found[i].type != Type::Control && found[i].type != Type::Error && l1_.running()) {
        EXPECT_GE(slot_distance(l1_.on_air(), found[i].slot), 2);
      }
    }
    data_.clear();
  };

  start();
  for (int i = 0; i < 20'000; ++i) {
    if (random() % 500 == 0) {
      l1_.stop_ticks = static_cast<int32_t>(random() % 5);
      check(stop());
      ++stops;
      // Nothing is open and L1 holds no block.
      for (const auto& [id, pdu] : expected) {
        ASSERT_EQ(pdu.crc_seen, pdu.crc) << id;
        ASSERT_EQ(pdu.uci_seen, pdu.uci) << id;
        ASSERT_EQ(pdu.data_seen, pdu.data) << id;
      }
      pdus += expected.size();
      expected.clear();
      processes.clear();
      ASSERT_EQ(l1_.tb_ul_held(), 0U);
      start();
    }
    ASSERT_EQ(l1_.wait(tick_), Wake::Tick);
    check(poll_all());
    if (ul_slot(tick_.target)) {
      for (Rnti rnti = kRnti; rnti < kRnti + 6; ++rnti) {
        const auto id = static_cast<uint8_t>(random() % 4);
        Process& process = processes[{rnti, id}];
        if (chance(10)) {
          ul_.harq_release.push_back({.rnti = rnti, .harq_mask = static_cast<uint16_t>(1U << id)});
          process = {};
        }
        const auto harq_bits = static_cast<uint16_t>(random() % 3);
        if (chance(50) && !process.busy) {
          phy::PuschPdu pdu = pusch(++handle, id, !process.retransmit || chance(20),
                                    static_cast<uint8_t>(random() % 4));
          pdu.rnti = rnti;
          pdu.uci.harq_bits = harq_bits;
          ul_.pusch.push_back(pdu);
          process = {.busy = true, .retransmit = false, .handle = handle};
          expected[handle] = {.slot = tick_.target, .crc = 1, .uci = harq_bits > 0 ? 1 : 0};
        } else if (chance(50)) {
          ul_.pucch.push_back(pucch(++handle, static_cast<uint16_t>(harq_bits + 1), rnti));
          expected[handle] = {.slot = tick_.target, .crc = 0, .uci = 1};
        }
      }
    }
    respond();
    l1_.yield();
  }
  check(stop());
  EXPECT_EQ(l1_.open_results(), 0U);
  EXPECT_GT(pdus, 15'000U);
  EXPECT_GT(stops, 20U);
  EXPECT_GT(exhausted, 100U);
  EXPECT_GT(after_stop, 5U);
}

TEST_F(FakeL1Test, IsUsableOnTheRealTimePath) {
  start();
  l1_.on_pusch = [](const phy::PuschPdu&, SlotPoint) { return received(true); };
  const rt::RtScope real_time;
  for (int i = 0; i < 20; ++i) {
    ASSERT_EQ(l1_.wait(tick_), Wake::Tick);
    PhyIndication found{};
    while (l1_.poll(found)) {
      if (found.type == Type::RxData) {
        BufferPtr::adopt(found.rx_data.tb);
      }
    }
    if (ul_slot(tick_.target)) {
      ul_.pusch.push_back(pusch(static_cast<uint32_t>(i), static_cast<uint8_t>(i % 16)));
    }
    if (dl_slot(tick_.target)) {
      dl_.dl_tti.slot = dl_.ul_dci.slot = dl_.tx_data.slot = tick_.target;
      if (ssb_slot(tick_.target)) {
        dl_.dl_tti.ssb.push_back({.block_index = 0, .mib = 0});
      }
      ASSERT_TRUE(l1_.send_dl(dl_));
      dl_ = {};
    }
    if (ul_slot(tick_.target)) {
      ul_.slot = tick_.target;
      ul_.pusch_due = tick_.target + 5;
      ASSERT_TRUE(l1_.send_ul(ul_));
      ul_ = {};
    }
    l1_.yield();
  }
}

TEST_F(FakeL1Test, AFullRingTakesNothing) {
  start();
  EXPECT_EQ(l1_.wait(tick_), Wake::Tick);
  poll_all();
  while (!dl_slot(tick_.target)) {
    respond();
    l1_.yield();
    EXPECT_EQ(l1_.wait(tick_), Wake::Tick);
    poll_all();
  }
  dl_.dl_tti.slot = dl_.ul_dci.slot = dl_.tx_data.slot = tick_.target;
  dl_.dl_tti.pdsch.push_back(pdsch(1));
  BufferPtr tb = ran_.buffer(std::array<uint8_t, 1>{1});
  const BufferRef ref = tb.share();
  dl_.tx_data.tbs.push_back({.pdu_index = 0, .tb = ref});
  l1_.full.fail();
  EXPECT_FALSE(l1_.send_dl(dl_));
  BufferPtr::adopt(ref);  // still the caller's
}

TEST_F(FakeL1DeathTest, MistakesOfMacAbort) {
  phy::PhyControlRequest request{};
  request.config = reference_config();
  request.type = phy::PhyControlRequest::Type::Start;
  EXPECT_DEATH(l1_.send_control(request), "Start without Config");
  EXPECT_DEATH(l1_.wait(tick_), "would never return");
  request.type = phy::PhyControlRequest::Type::Config;
  EXPECT_DEATH(
      {
        l1_.send_control(request);
        l1_.send_control(request);
      },
      "not answered yet");
  request.type = phy::PhyControlRequest::Type::Stop;
  EXPECT_DEATH(l1_.send_control(request), "not running");
  start();
  request.type = phy::PhyControlRequest::Type::Config;
  EXPECT_DEATH(l1_.send_control(request), "Config while running");

  while (tick_.target.slot != 6) {
    tick();
  }
  // The next target is slot 7, with symbols in both directions.
  EXPECT_DEATH(l1_.send_dl(dl_), "in a tick");
  EXPECT_DEATH(l1_.yield(), "end of a tick");
  ASSERT_EQ(l1_.wait(tick_), Wake::Tick);
  poll_all();
  EXPECT_DEATH(l1_.wait(tick_), "no yield");
  EXPECT_DEATH(
      {
        l1_.yield();
        l1_.wait(tick_);
      },
      "no DlSlotRequest");
  const SlotPoint slot = tick_.target;
  dl_.dl_tti.slot = dl_.ul_dci.slot = slot;
  dl_.tx_data.slot = slot + 1;
  EXPECT_DEATH(l1_.send_dl(dl_), "another slot");
  dl_.tx_data.slot = slot;
  dl_.dl_tti.ssb.push_back({});
  EXPECT_DEATH(l1_.send_dl(dl_), "SsbPdu missing or misplaced");
  dl_.dl_tti.ssb.clear();
  dl_.dl_tti.pdsch.push_back({});
  EXPECT_DEATH(l1_.send_dl(dl_), "not one TB for every PdschPdu");
  dl_.dl_tti.pdsch.clear();
  ASSERT_TRUE(l1_.send_dl(dl_));
  EXPECT_DEATH(l1_.send_dl(dl_), "more than one DlSlotRequest");
  EXPECT_DEATH(
      {
        l1_.yield();
        l1_.wait(tick_);
      },
      "no UlTtiRequest");

  ul_.slot = slot;
  ul_.pusch_due = slot + 1;
  ul_.pusch.push_back(pusch(1));
  EXPECT_DEATH(l1_.send_ul(ul_), "pusch_due");
  ul_.pusch_due = slot + 5;
  ul_.pusch.push_back(pusch(2, 1));
  EXPECT_DEATH(l1_.send_ul(ul_), "two PUSCHs");
  ul_.pusch[1].rnti = kRnti + 1;
  ul_.pusch[1].handle = 1;
  EXPECT_DEATH(l1_.send_ul(ul_), "without a result yet");
  ul_.pusch.pop_back();
  ul_.pucch.push_back(pucch(3, 1));
  EXPECT_DEATH(l1_.send_ul(ul_), "one PUCCH or one PUSCH");
  ul_.pucch.clear();
  ul_.harq_release.push_back({.rnti = kRnti, .harq_mask = 0});
  EXPECT_DEATH(l1_.send_ul(ul_), "without a process");
  ul_.harq_release.clear();
  ASSERT_TRUE(l1_.send_ul(ul_));
  l1_.yield();
}

// phy.md 2.3, 4.1, 6.3: what L1 answers with InvalidPdu
TEST_F(FakeL1DeathTest, InvalidPdschsAbort) {
  start();
  while (tick_.target.sfn != 3 || tick_.target.slot != 19) {
    tick();
  }
  const std::array<uint8_t, 2> data{1, 2};
  const auto send = [&](const phy::PdschPdu& pdu) {
    const SlotPoint slot = tick_.target;
    dl_ = {};
    dl_.dl_tti.slot = dl_.ul_dci.slot = dl_.tx_data.slot = slot;
    if (ssb_slot(slot)) {
      dl_.dl_tti.ssb.push_back({.block_index = 0, .mib = 0x800001});
    }
    dl_.dl_tti.pdsch.push_back(pdu);
    dl_.tx_data.tbs.push_back({.pdu_index = 0, .tb = ran_.buffer(data).release()});
    EXPECT_TRUE(l1_.send_dl(dl_));
    dl_ = {};
  };
  const auto range = [&](uint16_t start_vrb, uint16_t n_vrb) {
    phy::PdschPdu pdu = pdsch(2);
    pdu.freq.start_vrb = start_vrb;
    pdu.freq.n_vrb = n_vrb;
    return pdu;
  };
  const auto next_slot = [&] {
    ASSERT_EQ(l1_.wait(tick_), Wake::Tick);
    poll_all();
  };

  next_slot();  // slot 0 of an even frame: with the SSB on CRB 14 ... 34
  ASSERT_TRUE(ssb_slot(tick_.target));
  EXPECT_DEATH(send(range(0, 0)), "without an RB");
  EXPECT_DEATH(send(range(35, 17)), "leaves the BWP");
  phy::PdschPdu pdu = pdsch(2);
  pdu.tbs_lbrm_bytes = 0;
  EXPECT_DEATH(send(pdu), "tbs_lbrm_bytes");
  EXPECT_DEATH(send(range(0, 15)), "RBs of the SSB");
  EXPECT_DEATH(send(range(34, 17)), "RBs of the SSB");
  // The CORESET and the start of the BWP count (6.3).
  pdu = range(13, 1);
  pdu.bwp_start_crb = 1;
  EXPECT_DEATH(send(pdu), "RBs of the SSB");
  pdu = range(0, 2);
  pdu.vrb_context = phy::kVrbCss;
  pdu.coreset_start_prb = 13;
  EXPECT_DEATH(send(pdu), "RBs of the SSB");
  pdu.coreset_start_prb = 50;
  EXPECT_DEATH(send(pdu), "leaves the BWP");
  pdu = range(0, 0);
  pdu.freq.type = phy::kFreqAllocBitmap;
  EXPECT_DEATH(send(pdu), "without an RB");
  pdu.freq.vrb_bitmap[1] = 0x02;  // VRB 14
  EXPECT_DEATH(send(pdu), "RBs of the SSB");
  pdu.freq.vrb_bitmap[1] = 0x04;  // VRB 13
  pdu.vrb_interleaved = true;
  EXPECT_DEATH(send(pdu), "type of the allocation");
  pdu.vrb_interleaved = false;
  pdu.freq.vrb_bitmap[6] = 0x10;  // VRB 51
  EXPECT_DEATH(send(pdu), "leaves the BWP");
  pdu.freq.vrb_bitmap[6] = 0x20;  // VRB 50
  send(pdu);
  l1_.yield();

  next_slot();  // without the SSB
  send(range(0, 51));
  l1_.yield();
}

TEST_F(FakeL1DeathTest, HarqMistakesAbort) {
  start();
  bool good = false;
  int32_t ticks = 2;
  l1_.on_pusch = [&](const phy::PuschPdu&, SlotPoint) {
    FakeL1::PuschOutcome outcome = received(good);
    outcome.ticks = ticks;
    return outcome;
  };
  const auto send = [&](phy::PuschPdu pdu) {
    ul_.pusch.push_back(pdu);
    tick_until_result();
  };
  send(pusch(1));
  phy::PuschPdu wrong = pusch(2, 0, false, 2);
  wrong.tb_size_bytes = 101;
  EXPECT_DEATH(send(wrong), "TB size or base graph changed");
  good = true;
  send(pusch(3, 0, false, 2));
  EXPECT_DEATH(send(pusch(4, 0, false, 3)), "was decoded");
  ticks = 15;
  while (tick_.target.slot % 10 != 7) {
    tick();
  }
  ul_.pusch.push_back(pusch(5));
  tick();
  ul_.pusch.push_back(pusch(6, 0, false, 2));
  tick();
  EXPECT_DEATH(
      for (int i = 0; i < 5; ++i) { tick(); }, "while the process is being decoded");
}

TEST_F(FakeL1DeathTest, ATbMustNotChangeAfterItWasSent) {
  start();
  while (tick_.target.slot != 1) {
    tick();
  }
  const BufferPtr tb = ran_.buffer(std::array<uint8_t, 2>{1, 2});
  dl_.dl_tti.pdsch.push_back(pdsch(2));
  dl_.tx_data.tbs.push_back({.pdu_index = 0, .tb = tb.share()});
  tick();
  tb.bytes()[1] = 3;
  EXPECT_DEATH(
      for (int i = 0; i < 5; ++i) { tick(); }, "changed after it was sent");
  tb.bytes()[1] = 2;
}

TEST_F(FakeL1DeathTest, StopAndPollHaveAnOrder) {
  start();
  tick();
  phy::PhyControlRequest request{};
  request.type = phy::PhyControlRequest::Type::Stop;
  l1_.stop_ticks = 3;
  ASSERT_TRUE(l1_.send_control(request));
  ASSERT_EQ(l1_.wait(tick_), Wake::Tick);
  poll_all();
  EXPECT_DEATH(respond(), "while the cell is not running");
  l1_.yield();
  while (l1_.wait(tick_) == Wake::Tick) {
    poll_all();
    l1_.yield();
  }
  EXPECT_DEATH(l1_.wait(tick_), "before poll\\(\\) has returned false");
  poll_all();
}

}  // namespace
}  // namespace gstack::ran::fakes
