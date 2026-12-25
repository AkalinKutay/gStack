#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <utility>
#include <vector>

#include "tests/ran/pdcp/support.h"

namespace gstack::ran::test {
namespace {

SecurityConfig keys(uint8_t seed, bool cipher = true) {
  SecurityConfig config = security(NeaId::Nea2, NiaId::Nia2, true, seed);
  config.cipher = cipher;
  return config;
}

// One end of an SRB with everything around it.
class SrbEnd final : public ISrbSink {
 public:
  explicit SrbEnd(PdcpSide side, Lcid lcid = 1) : lcid_(lcid) {
    factory_ = make_srb_pdcp_factory(side, *ring_, *small, *large);
    srb = factory_->create(bearer(kEpoch), *this);
  }
  ~SrbEnd() override { take(); }
  SrbEnd(const SrbEnd&) = delete;
  SrbEnd& operator=(const SrbEnd&) = delete;

  uint32_t send(const Bytes& message) {
    return srb->send((message.size() > 2000 ? large : small).buffer(message, 16));
  }
  std::vector<Pdu> take() {
    std::vector<Pdu> pdus;
    for (RlcSdu sdu{}; ring_->try_pop(sdu);) {
      const BufferPtr buffer = BufferPtr::adopt(sdu.sdu);
      EXPECT_EQ(sdu.bearer.ue, kUe);
      EXPECT_EQ(sdu.bearer.lcid, lcid_);
      pdus.push_back({.epoch = sdu.bearer.epoch,
                      .sn = sdu.pdcp_sn,
                      .arrival_us = sdu.arrival_us,
                      .bytes = {buffer.bytes().begin(), buffer.bytes().end()}});
    }
    return pdus;
  }
  Bytes pdu(const Bytes& message) {
    send(message);
    return take().at(0).bytes;
  }
  void receive(const Bytes& pdu, uint16_t epoch = kEpoch) {
    srb->on_sdu(
        {.bearer = bearer(epoch), .sdu = blocks.buffer(pdu, 100).release(), .barrier = false});
  }
  void barrier(uint16_t epoch) {
    srb->on_sdu({.bearer = bearer(epoch), .sdu = {}, .barrier = true});
  }
  void secure(const SecurityConfig& config) {
    srb->set_tx_security(config);
    srb->set_rx_security(config);
  }
  BearerId bearer(uint16_t epoch) const { return {.ue = kUe, .lcid = lcid_, .epoch = epoch}; }

  void on_srb_sdu(UeKey ue, Lcid lcid, const BufferView& message) override {
    EXPECT_EQ(ue, kUe);
    EXPECT_EQ(lcid, lcid_);
    messages.emplace_back(message.bytes().begin(), message.bytes().end());
    if (on_message) {
      on_message(messages.back());
    }
  }
  void on_srb_stuck(UeKey ue, Lcid lcid) override {
    EXPECT_EQ(ue, kUe);
    EXPECT_EQ(lcid, lcid_);
    ++stuck;
  }
  void on_srb_integrity_failure(UeKey ue, Lcid lcid) override {
    EXPECT_EQ(ue, kUe);
    EXPECT_EQ(lcid, lcid_);
    ++failures;
  }

  bool on_srb_unprotected(UeKey ue, Lcid lcid, const BufferView& message) override {
    EXPECT_EQ(ue, kUe);
    EXPECT_EQ(lcid, 1);
    unprotected.emplace_back(message.bytes().begin(), message.bytes().end());
    return takes_unprotected;
  }

  Pool small{2304, 600}, large{9344, 128}, blocks{16384, 224};
  std::vector<Bytes> messages, unprotected;
  bool takes_unprotected = false;
  size_t failures = 0, stuck = 0;
  std::function<void(const Bytes&)> on_message;

 private:
  Lcid lcid_;
  std::unique_ptr<DlSrbRing> ring_ = std::make_unique<DlSrbRing>();
  std::unique_ptr<ISrbPdcpFactory> factory_;

 public:
  std::unique_ptr<ISrbPdcp> srb;  // goes before what it uses
};

// TS 38.323 V17.5.0 6.3.4: before the security is active the MAC-I is there, of zeros.
TEST(PdcpSrb, WithoutSecurity) {
  SrbEnd gnb(PdcpSide::Gnb), ue(PdcpSide::Ue);
  EXPECT_EQ(gnb.send({1, 2, 3}), 0U);
  EXPECT_EQ(gnb.send({4}), 1U);
  const std::vector<Pdu> pdus = gnb.take();
  ASSERT_EQ(pdus.size(), 2U);
  EXPECT_EQ(pdus[0].bytes, (Bytes{0x00, 0x00, 1, 2, 3, 0, 0, 0, 0}));
  EXPECT_EQ(pdus[1].bytes, (Bytes{0x00, 0x01, 4, 0, 0, 0, 0}));
  EXPECT_EQ(pdus[1].sn, 1U);
  EXPECT_EQ(pdus[1].epoch, kEpoch);
  ue.receive(pdus[1].bytes);
  EXPECT_TRUE(ue.messages.empty());
  ue.receive(pdus[0].bytes);
  EXPECT_EQ(ue.messages, (std::vector<Bytes>{{1, 2, 3}, {4}}));
}

// ran-protocols.md 6.4: the SMC has integrity protection only, everything after it is ciphered. The
// SMComplete is not ciphered; what follows it may come first.
TEST(PdcpSrb, SecurityStartsBetweenTwoMessages) {
  SrbEnd gnb(PdcpSide::Gnb), ue(PdcpSide::Ue);
  gnb.srb->set_tx_security(keys(1, false));
  gnb.srb->set_rx_security(keys(1, false));
  const Bytes smc = gnb.pdu({0x51, 0x4C});
  EXPECT_EQ(Bytes(smc.begin(), smc.begin() + 4), (Bytes{0x00, 0x00, 0x51, 0x4C}));
  EXPECT_NE(Bytes(smc.end() - 4, smc.end()), Bytes(4, 0));
  gnb.srb->set_tx_security(keys(1));
  const Bytes next = gnb.pdu(Bytes(16, 7));
  EXPECT_NE(Bytes(next.begin() + 2, next.begin() + 18), Bytes(16, 7));

  ue.secure(keys(1, false));
  ue.receive(smc);
  ue.srb->set_rx_security(keys(1));
  ue.receive(next);
  EXPECT_EQ(ue.messages, (std::vector<Bytes>{{0x51, 0x4C}, Bytes(16, 7)}));

  const Bytes complete = ue.pdu({0xC0});
  ue.srb->set_tx_security(keys(1));
  const Bytes second = ue.pdu({0xC1}), third = ue.pdu({0xC2});
  gnb.on_message = [&](const Bytes& message) {
    if (message == Bytes{0xC0}) {
      gnb.srb->set_rx_security(keys(1));
    }
  };
  gnb.receive(third);
  gnb.receive(second);
  EXPECT_TRUE(gnb.messages.empty());
  gnb.receive(complete);
  EXPECT_EQ(gnb.messages, (std::vector<Bytes>{{0xC0}, {0xC1}, {0xC2}}));
  EXPECT_EQ(gnb.failures + ue.failures, 0U);
}

// TS 38.331 V17.18.0 5.3.4.3: a SecurityModeFailure comes without protection.
TEST(PdcpSrb, AnUnprotectedMessageAfterTheSmcIsReported) {
  SrbEnd gnb(PdcpSide::Gnb), ue(PdcpSide::Ue);
  gnb.secure(keys(1, false));
  gnb.receive(ue.pdu({0xFA}));
  EXPECT_EQ(gnb.failures, 1U);
  EXPECT_TRUE(gnb.messages.empty());
}

// ran-protocols.md 4.4, 6.3: what the UE has sent before the SecurityModeCommand reached it. It
// comes in its order, in front of the SecurityModeComplete.
TEST(PdcpSrb, UnprotectedMessagesCrossWithTheSmc) {
  SrbEnd gnb(PdcpSide::Gnb), ue(PdcpSide::Ue);
  gnb.takes_unprotected = true;
  const Bytes first = ue.pdu({1}), second = ue.pdu({2});
  gnb.secure(keys(1, false));
  ue.srb->set_tx_security(keys(1, false));
  const Bytes complete = ue.pdu({3});
  ue.srb->set_tx_security(keys(1));
  const Bytes later = ue.pdu({4});
  gnb.on_message = [&](const Bytes& message) {
    if (message == Bytes{3}) {
      EXPECT_EQ(gnb.unprotected, (std::vector<Bytes>{{1}, {2}}));
      gnb.srb->set_rx_security(keys(1));
    }
  };
  for (const Bytes& pdu : {later, complete, second, first}) gnb.receive(pdu);
  EXPECT_EQ(gnb.unprotected, (std::vector<Bytes>{{1}, {2}}));
  EXPECT_EQ(gnb.messages, (std::vector<Bytes>{{3}, {4}}));
  EXPECT_EQ(gnb.failures, 0U);
}

// The first message that is protected ends it: from then on nobody is asked, and COUNT stays for
// the message that belongs there.
TEST(PdcpSrb, NothingUnprotectedAfterTheFirstProtectedMessage) {
  for (const bool ciphered : {false, true}) {
    SCOPED_TRACE(ciphered);
    SrbEnd gnb(PdcpSide::Gnb), ue(PdcpSide::Ue), without_keys(PdcpSide::Ue);
    gnb.takes_unprotected = true;
    gnb.secure(keys(1, false));
    ue.srb->set_tx_security(keys(1, false));
    gnb.receive(ue.pdu({3}));
    if (ciphered) {
      gnb.srb->set_rx_security(keys(1));
      ue.srb->set_tx_security(keys(1));
    }
    without_keys.pdu({9});
    gnb.receive(without_keys.pdu({9}));
    EXPECT_TRUE(gnb.unprotected.empty());
    EXPECT_EQ(gnb.failures, 1U);
    gnb.receive(ue.pdu({4}));
    EXPECT_EQ(gnb.messages, (std::vector<Bytes>{{3}, {4}}));
  }
}

TEST(PdcpSrb, UnprotectedMessagesThatDoNotCount) {
  {  // The sink does not want it.
    SrbEnd gnb(PdcpSide::Gnb), ue(PdcpSide::Ue), without_keys(PdcpSide::Ue);
    gnb.secure(keys(1, false));
    ue.srb->set_tx_security(keys(1, false));
    gnb.receive(without_keys.pdu({9}));
    EXPECT_EQ(gnb.unprotected.size(), 1U);
    EXPECT_EQ(gnb.failures, 1U);
    gnb.receive(ue.pdu({3}));
    EXPECT_EQ(gnb.messages, (std::vector<Bytes>{{3}})) << "its COUNT is still free";
  }
  {  // The fifth
    SrbEnd gnb(PdcpSide::Gnb), ue(PdcpSide::Ue);
    gnb.takes_unprotected = true;
    gnb.secure(keys(1, false));
    for (uint8_t i = 0; i < 5; ++i) gnb.receive(ue.pdu({i}));
    EXPECT_EQ(gnb.unprotected.size(), 4U);
    EXPECT_EQ(gnb.failures, 1U);
  }
  {  // A MAC-I that is not zero
    SrbEnd gnb(PdcpSide::Gnb), ue(PdcpSide::Ue);
    gnb.takes_unprotected = true;
    gnb.secure(keys(1, false));
    Bytes pdu = ue.pdu({1});
    pdu.back() = 1;
    gnb.receive(pdu);
    EXPECT_TRUE(gnb.unprotected.empty());
    EXPECT_EQ(gnb.failures, 1U);
  }
  for (const bool srb2 : {true, false}) {  // SRB2, and keys with the cipher at once
    SCOPED_TRACE(srb2);
    const Lcid lcid = srb2 ? Lcid{2} : Lcid{1};
    SrbEnd gnb(PdcpSide::Gnb, lcid), ue(PdcpSide::Ue, lcid);
    gnb.takes_unprotected = true;
    gnb.secure(keys(1, !srb2));
    gnb.receive(ue.pdu({1}));
    EXPECT_TRUE(gnb.unprotected.empty());
    EXPECT_EQ(gnb.failures, 1U);
  }
}

TEST(PdcpSrb, ForgeriesAndRepetitionsAreDropped) {
  SrbEnd gnb(PdcpSide::Gnb), ue(PdcpSide::Ue);
  gnb.secure(keys(1));
  ue.secure(keys(1));
  std::vector<Bytes> pdus;
  for (uint8_t i = 0; i < 4; ++i) {
    pdus.push_back(ue.pdu({i, i}));
  }
  const auto forged = [&](size_t i) {
    Bytes pdu = pdus[i];
    pdu.at(2) ^= 0x10;
    return pdu;
  };
  gnb.receive(forged(0));
  EXPECT_EQ(gnb.failures, 1U);
  gnb.receive(forged(2));  // waits for its turn, and must not keep out the right one
  gnb.receive(pdus[2]);
  gnb.receive(forged(2));
  gnb.receive(forged(1));
  gnb.receive(pdus[0]);
  EXPECT_EQ(gnb.failures, 2U);  // the forged 1
  EXPECT_EQ(gnb.messages.size(), 1U);
  gnb.receive(pdus[1]);
  EXPECT_EQ(gnb.messages, (std::vector<Bytes>{{0, 0}, {1, 1}, {2, 2}}));
  gnb.receive(pdus[1]);
  gnb.receive(pdus[0]);
  EXPECT_EQ(gnb.failures, 2U);
  EXPECT_EQ(gnb.messages.size(), 3U);
  gnb.receive(Bytes{0x00, 0x03, 1, 2, 3, 4});  // no message in it
  gnb.receive(Bytes{0x00});
  gnb.receive(Bytes{});
  gnb.receive(pdus[3], 9);  // of another epoch
  EXPECT_EQ(gnb.messages.size(), 3U);
  EXPECT_EQ(gnb.failures, 2U);
}

// A repetition from before the SMC has no MAC-I. It is no attack and no reason to release the UE.
TEST(PdcpSrb, ARepetitionIsNotCheckedWithLaterKeys) {
  SrbEnd gnb(PdcpSide::Gnb), ue(PdcpSide::Ue);
  const Bytes setup_complete = ue.pdu({5});
  gnb.receive(setup_complete);
  gnb.secure(keys(1, false));
  gnb.receive(setup_complete);
  EXPECT_EQ(gnb.failures, 0U);
  EXPECT_EQ(gnb.messages.size(), 1U);
}

TEST(PdcpSrb, CountGoesOnWhereTheSnWraps) {
  SrbEnd gnb(PdcpSide::Gnb, 2), ue(PdcpSide::Ue, 2);
  gnb.secure(keys(1));
  ue.secure(keys(1));
  std::mt19937_64 random(1);
  std::vector<Bytes> waiting;
  constexpr uint32_t kMessages = 9000;
  for (uint32_t i = 0; i < kMessages; ++i) {
    EXPECT_EQ(gnb.send(bytes_of(i, 6)), i % 4096);
    waiting.push_back(gnb.take().at(0).bytes);
    if (waiting.size() == 8 || i + 1 == kMessages) {
      std::shuffle(waiting.begin(), waiting.end(), random);
      for (const Bytes& pdu : waiting) {
        ue.receive(pdu);
      }
      waiting.clear();
    }
  }
  EXPECT_EQ(ue.failures, 0U);
  ASSERT_EQ(ue.messages.size(), kMessages);
  for (uint32_t i = 0; i < kMessages; ++i) {
    ASSERT_EQ(ue.messages[i], bytes_of(i, 6));
  }
  // The SN before COUNT 0
  SrbEnd fresh(PdcpSide::Ue);
  fresh.receive(Bytes{0x0F, 0xFF, 1, 0, 0, 0, 0});
  EXPECT_TRUE(fresh.messages.empty());
}

// A UE that leaves out SN 0 must not keep the blocks of L1 or the messages of the others. What is
// lost will not come again, so the SRB is of no use until COUNT starts anew.
TEST(PdcpSrb, WhatWaitsIsLimited) {
  struct Case {
    size_t size, limit;
  };
  for (const Case& c : {Case{10, 64}, Case{9000, 16}}) {
    SrbEnd gnb(PdcpSide::Gnb), ue(PdcpSide::Ue);
    gnb.secure(keys(1));
    ue.secure(keys(1));
    const size_t blocks = gnb.blocks.free_blocks();
    const Bytes first = ue.pdu({0});
    for (uint32_t i = 1; i <= c.limit; ++i) {
      gnb.receive(ue.pdu(bytes_of(i, c.size)));
      EXPECT_EQ(gnb.blocks.free_blocks(), blocks);
      EXPECT_EQ(gnb.small.free_blocks(), 600 - (c.size == 10 ? i : 0));
      EXPECT_EQ(gnb.large.free_blocks(), 128 - (c.size == 10 ? 0 : i));
    }
    EXPECT_EQ(gnb.stuck, 0U);
    for (int i = 0; i < 3; ++i) {
      gnb.receive(ue.pdu(bytes_of(100, c.size)));
      EXPECT_EQ(gnb.stuck, 1U);
      EXPECT_EQ(gnb.blocks.free_blocks(), blocks);
      EXPECT_EQ(gnb.small.free_blocks(), 600U) << "nothing waits for the release";
      EXPECT_EQ(gnb.large.free_blocks(), 128U);
    }
    gnb.receive(first);
    EXPECT_TRUE(gnb.messages.empty());
    gnb.srb->reestablish(2, keys(2), false);
    ue.srb->reestablish(2, keys(2), false);
    const Bytes again = ue.pdu({7});
    gnb.receive(ue.pdu({8}), 2);
    gnb.receive(again, 2);
    EXPECT_EQ(gnb.messages, (std::vector<Bytes>{{7}, {8}}));
    EXPECT_EQ(gnb.stuck, 1U);
    EXPECT_EQ(gnb.failures, 0U);
  }
}

// What waited goes when COUNT starts anew, and its places are free for the next messages.
TEST(PdcpSrb, ANewEpochStartsWithEmptyRooms) {
  SrbEnd gnb(PdcpSide::Gnb), ue(PdcpSide::Ue);
  for (uint16_t epoch = 2; epoch < 8; ++epoch) {
    gnb.srb->reestablish(epoch, keys(static_cast<uint8_t>(epoch)), false);
    ue.srb->reestablish(epoch, keys(static_cast<uint8_t>(epoch)), false);
    EXPECT_EQ(gnb.small.free_blocks(), 600U);
    EXPECT_EQ(gnb.large.free_blocks(), 128U);
    ue.pdu({0});
    for (uint32_t i = 0; i < 16; ++i) {
      gnb.receive(ue.pdu(bytes_of(i, 9000)), epoch);
    }
    for (uint32_t i = 0; i < 64; ++i) {
      gnb.receive(ue.pdu(bytes_of(i, 10)), epoch);
    }
    EXPECT_EQ(gnb.small.free_blocks(), 600U - 64);
    EXPECT_EQ(gnb.large.free_blocks(), 128U - 16);
  }
  EXPECT_EQ(gnb.stuck, 0U);
}

// RLC has confirmed the message and the UE will not send it again.
TEST(PdcpSrb, AMessageThatCannotWaitIsReported) {
  SrbEnd gnb(PdcpSide::Gnb), ue(PdcpSide::Ue);
  const size_t blocks = gnb.blocks.free_blocks();
  ue.pdu({0});
  gnb.receive(ue.pdu({1}));
  const std::vector<BufferPtr> small = gnb.small.drain();
  EXPECT_EQ(gnb.stuck, 0U);
  gnb.receive(ue.pdu({2}));
  EXPECT_EQ(gnb.stuck, 1U);
  EXPECT_EQ(gnb.blocks.free_blocks(), blocks);
  EXPECT_EQ(gnb.large.free_blocks(), 128U) << "a small message takes no large block";
}

// TS 38.323 V17.5.0 4.3.1: a message has up to 9000 bytes.
TEST(PdcpSrb, TooLongIsMalformed) {
  SrbEnd gnb(PdcpSide::Gnb), ue(PdcpSide::Ue);
  Bytes pdu = ue.pdu(Bytes(9000, 1));
  pdu.push_back(0);
  gnb.receive(pdu);
  EXPECT_TRUE(gnb.messages.empty());
  pdu.at(1) = 1;  // SN
  gnb.receive(pdu);
  EXPECT_EQ(gnb.large.free_blocks(), 128U);
  pdu.at(1) = 0;
  pdu.pop_back();
  gnb.receive(pdu);
  EXPECT_EQ(gnb.messages, (std::vector<Bytes>{Bytes(9000, 1)}));
  EXPECT_EQ(gnb.stuck, 0U);
}

// TS 38.331 V17.18.0 6.2.2, segmentNumber: a UECapabilityInformation in 16 parts. RLC has to repeat
// the first one.
TEST(PdcpSrb, SixteenPartsMayWaitForTheFirstOne) {
  SrbEnd gnb(PdcpSide::Gnb), ue(PdcpSide::Ue);
  gnb.secure(keys(1));
  ue.secure(keys(1));
  std::vector<Bytes> parts, pdus;
  for (uint32_t i = 0; i < 16; ++i) {
    parts.push_back(bytes_of(i, 9000));
    pdus.push_back(ue.pdu(parts.back()));
  }
  for (size_t i = 1; i < 16; ++i) {
    gnb.receive(pdus[i]);
  }
  EXPECT_TRUE(gnb.messages.empty());
  gnb.receive(pdus[0]);
  EXPECT_EQ(gnb.messages, parts);
  EXPECT_EQ(gnb.stuck + gnb.failures, 0U);
  EXPECT_EQ(gnb.large.free_blocks(), 128U);
}

// --- Many UEs ---------------------------------------------------------------------------------

// ran-cp and ran-up with the pools of the gNB (ran-protocols.md 9.1), without security. An SDU that
// came in segments is in a block of pkt_slot or pkt_slot_large.
class ManyUes final : public ISrbSink, public IDrbSink {
 public:
  static constexpr size_t kSmall = 1024, kLarge = 128, kSlotLarge = 472;

  // The message with this COUNT < 2^12. false: RLC has no block to put it together.
  bool send_srb(uint16_t ue, Lcid lcid, uint32_t count, size_t size) {
    Bytes pdu{static_cast<uint8_t>(count >> 8), static_cast<uint8_t>(count)};
    pdu.resize(2 + size, 0x55);
    pdu.resize(2 + size + 4, 0);  // MAC-I of zeros: TS 38.323 V17.5.0 6.3.4
    std::unique_ptr<ISrbPdcp>& srb = srbs_[{ue, lcid}];
    const BearerId bearer{.ue = key(ue), .lcid = lcid, .epoch = 1};
    if (!srb) {
      srb = srb_factory_->create(bearer, *this);
    }
    return send(
        pdu, [&](const RlcRxSdu& sdu) { srb->on_sdu(sdu); }, bearer);
  }
  void close_srb(uint16_t ue, Lcid lcid) { srbs_.erase({ue, lcid}); }
  bool send_drb(uint16_t ue, uint32_t count, size_t size) {
    std::array<uint8_t, 3> header{};
    SnFormat(18).write_header(header, pdcp::kDataPdu, count);
    Bytes pdu(header.begin(), header.end());
    pdu.resize(3 + size, 0x55);
    const BearerId bearer{.ue = key(ue), .lcid = drb_lcid(1), .epoch = 1};
    DrbPdcp& drb = drbs_[ue];
    if (drb.rx == nullptr) {
      drb = drb_factory_->open(bearer, am_config(), SecurityConfig{}, *this);
    }
    return send(
        pdu, [&](const RlcRxSdu& sdu) { drb.rx->on_sdu(sdu); }, bearer);
  }
  ManyUes() = default;
  ManyUes(const ManyUes&) = delete;
  ManyUes& operator=(const ManyUes&) = delete;
  ~ManyUes() override {
    for (const auto& [ue, drb] : drbs_) {
      drb_factory_->close(drb);
    }
  }

  void on_srb_sdu(UeKey ue, Lcid lcid, const BufferView& message) override {
    messages[{index(ue), lcid}].push_back(message.bytes().size());
  }
  void on_srb_integrity_failure(UeKey, Lcid) override { ADD_FAILURE(); }
  void on_srb_stuck(UeKey ue, Lcid lcid) override { ++stuck[{index(ue), lcid}]; }
  void on_drb_sdu(const BearerId& bearer, uint32_t, BufferPtr sdu) noexcept override {
    drb_bytes[index(bearer.ue)] += sdu.bytes().size();
  }
  void on_drb_integrity_failure(const BearerId&, uint32_t) noexcept override {}
  void on_count_threshold(const BearerId&, uint32_t) noexcept override {}

  Pool pkt_cp{2304, kSmall}, pkt_cp_large{9344, kLarge};
  Pool pkt_slot{2304, 6672}, pkt_slot_large{9344, kSlotLarge};
  Pool pkt_up{2304, 1024}, pkt_up_large{9344, 512};
  using Srb = std::pair<uint16_t, Lcid>;
  std::map<Srb, std::vector<size_t>> messages;  // their sizes
  std::map<Srb, size_t> stuck;
  std::map<uint16_t, size_t> drb_bytes;

 private:
  using SnFormat = pdcp::SnFormat;
  static UeKey key(uint16_t ue) { return {UeIndex{ue}, 1}; }
  static uint16_t index(UeKey ue) { return static_cast<uint16_t>(ue.index); }

  template <class F>
  bool send(const Bytes& pdu, F to_pdcp, const BearerId& bearer) {
    BufferPtr block = (pdu.size() <= 2304 ? *pkt_slot : *pkt_slot_large).try_acquire();
    if (!block) {
      return false;
    }
    std::copy(pdu.begin(), pdu.end(), block.bytes().begin());
    block.set_window(0, static_cast<uint32_t>(pdu.size()));
    to_pdcp({.bearer = bearer, .sdu = block.release(), .barrier = false});
    return true;
  }

  std::unique_ptr<DlSrbRing> dl_srb_ = std::make_unique<DlSrbRing>();
  std::unique_ptr<DlSduRing> dl_sdu_ = std::make_unique<DlSduRing>();
  std::unique_ptr<ISrbPdcpFactory> srb_factory_ =
      make_srb_pdcp_factory(PdcpSide::Gnb, *dl_srb_, *pkt_cp, *pkt_cp_large);
  std::unique_ptr<IDrbPdcpFactory> drb_factory_ = make_drb_pdcp_factory(
      PdcpSide::Gnb, {.out = *dl_sdu_, .packets = *pkt_up, .large_packets = *pkt_up_large},
      {.drbs = 4, .tx_sdus = 512});
  std::map<Srb, std::unique_ptr<ISrbPdcp>> srbs_;
  std::map<uint16_t, DrbPdcp> drbs_;
};

// Three UEs take all large blocks they can get: SDUs that they do not complete, gaps on a DRB, and
// gaps on both SRBs, which can stay for ever.
TEST(PdcpSrb, ThreeUesCannotTakeTheLargeBlocks) {
  constexpr size_t kIncomplete = 64 + 3 * 2;  // ran-protocols.md 3.5
  ManyUes ran;
  std::vector<BufferPtr> incomplete;
  for (size_t i = 0; i < kIncomplete; ++i) {
    incomplete.push_back((*ran.pkt_slot_large).try_acquire());
  }
  for (uint32_t count = 1; count <= 64; ++count) {
    for (uint16_t ue = 0; ue < 3; ++ue) {
      for (const Lcid lcid : {Lcid{1}, Lcid{2}}) {
        ran.send_srb(ue, lcid, count, 9000);
      }
    }
  }
  EXPECT_EQ(ran.pkt_slot_large.free_blocks(), ManyUes::kSlotLarge - kIncomplete);
  EXPECT_EQ(ran.pkt_cp_large.free_blocks(), ManyUes::kLarge) << "until the UEs are released";
  EXPECT_EQ(ran.stuck.size(), 6U);
  for (const auto& [srb, times] : ran.stuck) {
    EXPECT_EQ(times, 1U);
  }
  for (uint32_t count = 1; count <= 200; ++count) {
    for (uint16_t ue = 0; ue < 3; ++ue) {
      ran.send_drb(ue, count, 9000);
    }
  }
  EXPECT_GE(ran.pkt_slot_large.free_blocks(), ManyUes::kSlotLarge - kIncomplete - 128);  // 9.3

  EXPECT_TRUE(ran.send_drb(3, 0, 9000));
  EXPECT_EQ(ran.drb_bytes[3], 9000U);
  EXPECT_TRUE(ran.send_srb(3, 1, 1, 9000));
  EXPECT_TRUE(ran.send_srb(3, 1, 0, 100));
  EXPECT_EQ((ran.messages[{3, 1}]), (std::vector<size_t>{100, 9000}));
}

// The same UEs keep just below what gets them released. Every SRB still has blocks of its own.
TEST(PdcpSrb, EverySrbHasRoomOfItsOwn) {
  ManyUes ran;
  const auto fill = [&](size_t size, const std::vector<uint32_t>& waiting) {
    for (size_t i = 0; i < waiting.size(); ++i) {
      const auto ue = static_cast<uint16_t>(i / 2);
      const Lcid lcid = i % 2 == 0 ? 1 : 2;
      for (uint32_t k = 0; k < waiting[i]; ++k) {
        ran.send_srb(ue, lcid, (size == 9000 ? 1 : 100) + k, size);
      }
    }
  };
  fill(9000, {16, 2, 16, 2, 1, 1});  // 32 besides the own ones: what they share
  fill(100, {64, 8, 64, 8, 4, 4});   // 128
  EXPECT_TRUE(ran.stuck.empty());
  EXPECT_EQ(ran.pkt_cp_large.free_blocks(), ManyUes::kLarge - 38);
  EXPECT_EQ(ran.pkt_cp.free_blocks(), ManyUes::kSmall - 152);
  for (const Lcid lcid : {Lcid{1}, Lcid{2}}) {
    for (uint32_t count = 1; count <= 4; ++count) {
      ran.send_srb(3, lcid, count, 100);
    }
    ran.send_srb(3, lcid, 5, 9000);
    ran.send_srb(3, lcid, 0, 100);
    EXPECT_EQ((ran.messages[{3, lcid}]), (std::vector<size_t>{100, 100, 100, 100, 100, 9000}));
  }
  EXPECT_TRUE(ran.stuck.empty());
  ran.send_srb(4, 1, 1, 9000);
  ran.send_srb(4, 1, 2, 9000);
  EXPECT_EQ((ran.stuck[{4, 1}]), 1U) << "nothing is left to share";
}

// One UE on both SRBs. A UECapabilityInformation of another one still finds room for 15 parts.
TEST(PdcpSrb, AUeGetsHalfOfWhatIsShared) {
  struct Case {
    size_t size;
    uint32_t first, second;  // on SRB1, on SRB2
  };
  for (const Case& c : {Case{9000, 16, 1 + 1}, Case{100, 64, 4 + 4}}) {
    ManyUes ran;
    for (uint32_t count = 1; count <= c.first; ++count) {
      ran.send_srb(0, 1, count, c.size);
    }
    for (uint32_t count = 1; count <= c.second; ++count) {
      ran.send_srb(0, 2, count, c.size);
    }
    EXPECT_TRUE(ran.stuck.empty());
    for (uint32_t count = 1; count < c.first; ++count) {
      ran.send_srb(1, 1, count, c.size);
    }
    ran.send_srb(1, 1, 0, c.size);
    EXPECT_EQ((ran.messages[{1, 1}]), std::vector<size_t>(c.first, c.size));
    EXPECT_TRUE(ran.stuck.empty());
    ran.send_srb(0, 2, c.second + 1, c.size);
    EXPECT_EQ((ran.stuck[{0, 2}]), 1U);
  }
}

// An SRB that ends with messages waiting gives their places back.
TEST(PdcpSrb, AClosedSrbLeavesTheRooms) {
  ManyUes ran;
  for (uint16_t round = 0; round < 8; ++round) {
    const auto ue = static_cast<uint16_t>(round % 4);
    for (uint32_t count = 1; count <= 16; ++count) {
      ran.send_srb(ue, 1, count, 9000);
    }
    for (uint32_t count = 17; count <= 80; ++count) {
      ran.send_srb(ue, 1, count, 100);
    }
    EXPECT_EQ(ran.pkt_cp_large.free_blocks(), ManyUes::kLarge - 16);
    EXPECT_EQ(ran.pkt_cp.free_blocks(), ManyUes::kSmall - 64);
    ran.close_srb(ue, 1);
  }
  EXPECT_TRUE(ran.stuck.empty());
}

// However many UEs leave a gap: RRC has room for the messages to all of them, 16 for each and some
// for paging and system information, and no small message takes a large block (9.1).
TEST(PdcpSrb, ThereIsAlwaysRoomForDlMessages) {
  ManyUes ran;
  for (const size_t size : {size_t{100}, size_t{9000}}) {
    for (uint16_t ue = 0; ue < 32; ++ue) {
      for (const Lcid lcid : {Lcid{1}, Lcid{2}}) {
        for (uint32_t k = 0; k < (size == 100 ? 63U : 15U); ++k) {
          ran.send_srb(ue, lcid, (size == 100 ? 1 : 100) + k, size);
        }
      }
    }
    EXPECT_GE(ran.pkt_cp.free_blocks(), 32U * 16 + 128);
    EXPECT_GE(ran.pkt_cp_large.free_blocks(), size == 100 ? ManyUes::kLarge : 32);
  }
}

// ran-protocols.md 9.5: until the barrier the old keys and the old epoch, in both directions.
TEST(PdcpSrb, AKeyRefreshWaitsForTheBarrier) {
  SrbEnd gnb(PdcpSide::Gnb), ue(PdcpSide::Ue);
  gnb.secure(keys(1));
  ue.secure(keys(1));
  gnb.srb->reestablish(2, keys(2), true);
  EXPECT_EQ(gnb.send({1}), 0U);  // RRCReconfiguration
  std::vector<Pdu> pdus = gnb.take();
  EXPECT_EQ(pdus[0].epoch, 1);
  ue.receive(pdus[0].bytes);
  EXPECT_EQ(ue.messages.size(), 1U);
  const Bytes before = ue.pdu({2}), lost = ue.pdu({3});
  gnb.receive(before);
  EXPECT_EQ(gnb.messages.size(), 1U);
  gnb.receive(ue.pdu({4}));  // waits, and is discarded at the barrier
  gnb.barrier(1);
  gnb.barrier(3);
  EXPECT_EQ(gnb.send({9}), 1U);
  EXPECT_EQ(gnb.take()[0].epoch, 1);
  gnb.barrier(2);
  EXPECT_EQ(gnb.send({5}), 0U);
  pdus = gnb.take();
  EXPECT_EQ(pdus[0].epoch, 2);
  ue.srb->reestablish(2, keys(2), false);
  ue.receive(pdus[0].bytes, 2);
  EXPECT_EQ(ue.messages.back(), Bytes{5});
  gnb.receive(lost, 1);
  gnb.receive(ue.pdu({6}), 2);
  gnb.receive(ue.pdu({7}), 2);
  EXPECT_EQ(gnb.messages, (std::vector<Bytes>{{2}, {6}, {7}}));
  EXPECT_EQ(gnb.failures + ue.failures, 0U);
}

// 9.5: at once, and a refresh that waits is void.
TEST(PdcpSrb, AReestablishmentTakesEffectAtOnce) {
  SrbEnd gnb(PdcpSide::Gnb), ue(PdcpSide::Ue);
  gnb.secure(keys(1));
  ue.secure(keys(1));
  const Bytes old = ue.pdu({1}), waits = ue.pdu({2});
  gnb.receive(waits);
  gnb.srb->reestablish(2, keys(2), true);
  gnb.srb->reestablish(3, keys(3, false), false);
  EXPECT_EQ(gnb.send({0xAE}), 0U);  // RRCReestablishment: protected, not ciphered
  const std::vector<Pdu> pdus = gnb.take();
  EXPECT_EQ(pdus[0].epoch, 3);
  EXPECT_EQ(pdus[0].bytes[2], 0xAE);
  gnb.secure(keys(3));
  gnb.barrier(2);
  gnb.barrier(3);
  gnb.receive(old, 1);
  ue.srb->reestablish(3, keys(3), false);
  gnb.receive(ue.pdu({3}), 3);
  gnb.receive(ue.pdu({4}), 3);
  EXPECT_EQ(gnb.messages, (std::vector<Bytes>{{3}, {4}}));
  EXPECT_EQ(gnb.failures, 0U);
}

// The sink may send, change the keys and re-establish; more messages can follow.
TEST(PdcpSrb, TheSinkMayCallBack) {
  SrbEnd gnb(PdcpSide::Gnb), ue(PdcpSide::Ue);
  const Bytes first = ue.pdu({1}), second = ue.pdu({2}), third = ue.pdu({3});
  gnb.on_message = [&](const Bytes& message) {
    gnb.send(message);
    if (message == Bytes{2}) {
      gnb.srb->reestablish(2, keys(2), false);
    }
  };
  gnb.receive(second);
  gnb.receive(third);
  gnb.receive(first);
  EXPECT_EQ(gnb.messages, (std::vector<Bytes>{{1}, {2}}));
  EXPECT_EQ(gnb.take().size(), 2U);
  ue.srb->reestablish(2, keys(2), false);
  gnb.on_message = nullptr;
  gnb.receive(ue.pdu({4}), 2);
  EXPECT_EQ(gnb.messages.back(), Bytes{4});
}

TEST(PdcpSrbDeathTest, Misuse) {
  SrbEnd gnb(PdcpSide::Gnb);
  EXPECT_DEATH(SrbEnd(PdcpSide::Gnb, 4), "SRB1 or SRB2");
  EXPECT_DEATH(gnb.srb->send({}), "without a message");
  EXPECT_DEATH(gnb.srb->send(gnb.small.buffer(Bytes{1}, 1)), "no room");
  EXPECT_DEATH(gnb.srb->send(gnb.small.buffer(Bytes(2300, 1), 2)), "no room");
  SecurityConfig cipher_only = keys(1);
  cipher_only.integrity = false;
  EXPECT_DEATH(gnb.srb->set_tx_security(cipher_only), "integrity");
  EXPECT_DEATH(gnb.srb->reestablish(1, keys(1), false), "epochs go up");
  EXPECT_DEATH(gnb.srb->reestablish(2, SecurityConfig{}, false), "needs AS security");
  gnb.srb->reestablish(2, keys(1), true);
  EXPECT_DEATH(gnb.srb->reestablish(3, keys(1), true), "second key refresh");
  EXPECT_DEATH(gnb.srb->set_tx_security(keys(1)), "at the barrier");
  EXPECT_DEATH(gnb.srb->set_rx_security(keys(1)), "at the barrier");
  EXPECT_DEATH(
      {
        for (int i = 0; i < 513; ++i) {
          gnb.srb->send(gnb.small.buffer(Bytes{1}, 2));
        }
      },
      "dl_srb is full");
}

}  // namespace
}  // namespace gstack::ran::test
