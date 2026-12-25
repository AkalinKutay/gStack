#include "tests/ran/fakes/fake_srb_pdcp.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "tests/ran/fakes/fake_rrc.h"

namespace gstack::ran::fakes {
namespace {

constexpr UeKey kUe{UeIndex{2}, 1};
constexpr BearerId kSrb1{.ue = kUe, .lcid = 1, .epoch = 1};
using Message = std::vector<uint8_t>;

SecurityConfig security(bool cipher, uint8_t key) {
  SecurityConfig config{};
  config.nea = NeaId::Nea2;
  config.nia = NiaId::Nia2;
  config.cipher = cipher;
  config.integrity = true;
  config.k_enc.fill(key);
  config.k_int.fill(key);
  return config;
}

ToySrbPdu ul(uint16_t sn, std::optional<uint8_t> cipher, std::optional<uint8_t> integrity) {
  return {
      .sn = sn, .cipher = cipher, .integrity = integrity, .message = {static_cast<uint8_t>(sn)}};
}

class FakeSrbPdcpTest : public testing::Test {
 protected:
  FakeSrbPdcpTest() : srb_(pdcp_.create(kSrb1, rrc_)) {}

  uint32_t send(const Message& message) { return srb_->send(ran_.buffer(message, 16)); }
  ToySrbPdu sent() {
    RlcSdu sdu{};
    EXPECT_TRUE(rings_->dl_srb.try_pop(sdu));
    const BufferPtr data = BufferPtr::adopt(sdu.sdu);
    epoch_ = sdu.bearer.epoch;
    sn_ = sdu.pdcp_sn;
    return decode_srb_pdu(data.bytes());
  }
  void receive(const ToySrbPdu& pdu, uint16_t epoch = 1) {
    srb_->on_sdu({.bearer = {.ue = kUe, .lcid = 1, .epoch = epoch},
                  .sdu = ran_.buffer(encode(pdu)).release(),
                  .barrier = false});
  }
  void barrier(uint16_t epoch) {
    srb_->on_sdu({.bearer = {.ue = kUe, .lcid = 1, .epoch = epoch}, .sdu = {}, .barrier = true});
  }

  FakeRan ran_;
  std::unique_ptr<Rings> rings_ = std::make_unique<Rings>();
  FakeRrc rrc_{ran_};
  FakeSrbPdcp pdcp_{ran_, *rings_};
  std::unique_ptr<ISrbPdcp> srb_;
  uint16_t epoch_ = 0;
  uint32_t sn_ = 0;
};
using FakeSrbPdcpDeathTest = FakeSrbPdcpTest;

// ran-protocols.md 6.4: the SMC with integrity only, then the cipher; the SMComplete unciphered,
// and ciphered messages behind it may overtake it in RLC.
TEST_F(FakeSrbPdcpTest, SwitchesSecurityBetweenTwoMessages) {
  EXPECT_EQ(send({9}), 0U);
  EXPECT_EQ(sent().integrity, std::nullopt);
  srb_->set_tx_security(security(false, 0xA));
  srb_->set_rx_security(security(false, 0xA));
  EXPECT_EQ(send({1, 2, 3}), 1U);
  srb_->set_tx_security(security(true, 0xA));
  EXPECT_EQ(send({4}), 2U);
  ToySrbPdu pdu = sent();
  EXPECT_EQ(pdu.message, (Message{1, 2, 3}));
  EXPECT_EQ(pdu.integrity, 0xA);
  EXPECT_EQ(pdu.cipher, std::nullopt);
  pdu = sent();
  EXPECT_EQ(sn_, 2U);
  EXPECT_EQ(epoch_, 1);
  EXPECT_EQ(pdu.cipher, 0xA);

  rrc_.on_srb = [&](UeKey, Lcid, std::span<const uint8_t> message) {
    if (message[0] == 0) {  // SMComplete
      srb_->set_rx_security(security(true, 0xA));
    }
  };
  receive(ul(1, 0xA, 0xA));
  EXPECT_TRUE(rrc_.srb_sdus.empty());
  receive(ul(0, std::nullopt, 0xA));
  ASSERT_EQ(rrc_.srb_sdus.size(), 2U);
  EXPECT_EQ(rrc_.srb_sdus[1].bytes, Message{1});
  EXPECT_EQ(rrc_.srb_sdus[1].ue, kUe);
  EXPECT_TRUE(rrc_.srb_integrity_failures.empty());
}

TEST_F(FakeSrbPdcpTest, DropsRepeatedAndForgedMessages) {
  srb_->set_rx_security(security(true, 0xA));
  receive(ul(0, 0xA, 0xA));
  receive(ul(0, 0xA, 0xA));
  receive(ul(1, 0xA, 0xB));  // another key
  EXPECT_EQ(rrc_.srb_sdus.size(), 1U);
  EXPECT_EQ(rrc_.srb_integrity_failures.size(), 1U);
  receive(ul(1, 0xA, 0xA));
  EXPECT_EQ(rrc_.srb_sdus.size(), 2U);
  // SecurityModeFailure and everything else without protection (TS 38.331 5.3.4.3)
  receive(ul(2, std::nullopt, std::nullopt));
  EXPECT_EQ(rrc_.srb_integrity_failures.size(), 2U);
}

// ISrbSink::on_srb_unprotected(); FakeRrc wants none of them.
TEST_F(FakeSrbPdcpTest, AsksForUnprotectedMessagesAfterTheSmc) {
  struct Sink final : ISrbSink {
    void on_srb_sdu(UeKey, Lcid, const BufferView&) override { ++messages; }
    void on_srb_integrity_failure(UeKey, Lcid) override { ++failures; }
    void on_srb_stuck(UeKey, Lcid) override {}
    bool on_srb_unprotected(UeKey, Lcid, const BufferView&) override {
      ++unprotected;
      return true;
    }
    int messages = 0, failures = 0, unprotected = 0;
  } sink;
  srb_ = nullptr;
  srb_ = pdcp_.create({.ue = kUe, .lcid = 1, .epoch = 1}, sink);
  srb_->set_rx_security(security(false, 0xA));
  receive(ul(0, std::nullopt, std::nullopt));
  receive(ul(1, std::nullopt, 0xA));
  EXPECT_EQ(sink.unprotected, 1);
  EXPECT_EQ(sink.messages, 1);
  receive(ul(2, std::nullopt, std::nullopt));
  EXPECT_EQ(sink.unprotected, 1);
  EXPECT_EQ(sink.failures, 1);
}

TEST_F(FakeSrbPdcpTest, CountGoesOnWhereTheSnWraps) {
  for (uint32_t i = 0; i < 5000; ++i) {
    EXPECT_EQ(send({1}), i % 4096);
    sent();
    receive(ul(static_cast<uint16_t>(i % 4096), std::nullopt, std::nullopt));
  }
  EXPECT_EQ(rrc_.srb_sdus.size(), 5000U);
}

// 9.5, key refresh: the RRCReconfiguration and everything from the UE until the barrier use the old
// key and epoch.
TEST_F(FakeSrbPdcpTest, AKeyRefreshWaitsForTheBarrier) {
  srb_->set_tx_security(security(true, 0xA));
  srb_->set_rx_security(security(true, 0xA));
  send({1});
  sent();
  srb_->reestablish(2, security(true, 0xB), true);
  EXPECT_TRUE(pdcp_.entity(kUe, 1).refresh_waits());
  EXPECT_EQ(send({2}), 1U);
  EXPECT_EQ(sent().cipher, 0xA);
  EXPECT_EQ(epoch_, 1);
  receive(ul(0, 0xA, 0xA));
  EXPECT_EQ(rrc_.srb_sdus.size(), 1U);
  barrier(2);
  EXPECT_FALSE(pdcp_.entity(kUe, 1).refresh_waits());
  EXPECT_EQ(send({3}), 0U);
  EXPECT_EQ(sent().cipher, 0xB);
  EXPECT_EQ(epoch_, 2);
  receive(ul(1, 0xA, 0xA), 1);  // late
  receive(ul(0, 0xB, 0xB), 2);
  EXPECT_EQ(rrc_.srb_sdus.size(), 2U);
  EXPECT_TRUE(rrc_.srb_integrity_failures.empty());
}

// 9.5, re-establishment: at once, and it ends a refresh that waits.
TEST_F(FakeSrbPdcpTest, AReestablishmentTakesEffectAtOnce) {
  srb_->set_tx_security(security(true, 0xA));
  srb_->set_rx_security(security(true, 0xA));
  receive(ul(1, 0xA, 0xA));  // waits for SN 0
  srb_->reestablish(2, security(true, 0xB), true);
  srb_->reestablish(3, security(false, 0xC), false);
  EXPECT_EQ(send({1}), 0U);  // RRCReestablishment
  srb_->set_tx_security(security(true, 0xC));
  srb_->set_rx_security(security(true, 0xC));
  const ToySrbPdu pdu = sent();
  EXPECT_EQ(epoch_, 3);
  EXPECT_EQ(pdu.integrity, 0xC);
  EXPECT_EQ(pdu.cipher, std::nullopt);
  receive(ul(0, 0xA, 0xA), 1);  // from before the barrier
  barrier(3);
  EXPECT_TRUE(rrc_.srb_sdus.empty());
  receive(ul(0, 0xC, 0xC), 3);
  EXPECT_EQ(rrc_.srb_sdus.size(), 1U);
  EXPECT_TRUE(rrc_.srb_integrity_failures.empty()) << "SN 1 of the old epoch was kept";
  EXPECT_EQ(pdcp_.entity(kUe, 1).bearer().epoch, 3);
}

// 9.5: the next refresh waits for its own barrier; that of the re-establishment before it is late.
TEST_F(FakeSrbPdcpTest, ABarrierOfAnotherEpochDoesNotEndARefresh) {
  srb_->reestablish(2, security(true, 0xB), false);
  srb_->reestablish(3, security(true, 0xC), true);
  barrier(2);
  EXPECT_TRUE(pdcp_.entity(kUe, 1).refresh_waits());
  send({1});
  EXPECT_EQ(sent().cipher, 0xB);
  EXPECT_EQ(epoch_, 2);
  barrier(3);
  EXPECT_FALSE(pdcp_.entity(kUe, 1).refresh_waits());
  send({2});
  EXPECT_EQ(sent().cipher, 0xC);
  EXPECT_EQ(epoch_, 3);
}

// TS 38.323 V17.5.0 5.2.2.1: with RX_DELIV = 0 the SNs from Window_Size = 2048 on belong to the
// past.
TEST_F(FakeSrbPdcpTest, TheWindowIsHalfOfTheSns) {
  const auto plain = [](uint16_t sn) { return ul(sn, std::nullopt, std::nullopt); };
  receive(plain(2048));
  receive(plain(2047));
  for (uint16_t sn = 0; sn < 2047; ++sn) {
    receive(plain(sn));
  }
  EXPECT_EQ(rrc_.srb_sdus.size(), 2048U) << "2047 waited, 2048 was dropped";
  receive(plain(2048));
  EXPECT_EQ(rrc_.srb_sdus.size(), 2049U);
}

TEST_F(FakeSrbPdcpDeathTest, MisuseAborts) {
  EXPECT_DEATH(pdcp_.create(kSrb1, rrc_), "exists already");
  EXPECT_DEATH(pdcp_.create({.ue = kUe, .lcid = 4, .epoch = 1}, rrc_), "SRB1 or SRB2");
  EXPECT_DEATH(srb_->send(ran_.buffer(Message{1}, 1)), "no room");
  EXPECT_DEATH(srb_->send(ran_.buffer(Message(100), FakeRan::kBlockBytes - 103)), "no room");
  EXPECT_DEATH(srb_->send({}), "without a message");
  EXPECT_DEATH(srb_->on_sdu({.bearer = kSrb1, .sdu = {}, .barrier = false}), "barrier has no data");
  SecurityConfig cipher_only = security(true, 1);
  cipher_only.integrity = false;
  EXPECT_DEATH(srb_->set_tx_security(cipher_only), "never ciphered alone");
  EXPECT_DEATH(srb_->reestablish(1, security(true, 1), false), "twice");
  EXPECT_DEATH(srb_->reestablish(2, {}, false), "needs AS security");
  srb_->reestablish(2, security(true, 1), true);
  EXPECT_DEATH(srb_->reestablish(3, security(true, 1), true), "second key refresh");
  EXPECT_DEATH(srb_->set_tx_security(security(true, 1)), "at the barrier");
  send({1});
  EXPECT_DEATH(send({1}), "second message before the barrier");
}

TEST_F(FakeSrbPdcpDeathTest, DestructionFromInsideTheSinkAborts) {
  rrc_.on_srb = [&](UeKey, Lcid, std::span<const uint8_t>) { srb_.reset(); };
  EXPECT_DEATH(receive(ul(0, std::nullopt, std::nullopt)), "from inside on_srb_sdu");
  rrc_.on_srb = nullptr;
  EXPECT_EQ(pdcp_.count(), 1U);
  srb_.reset();
  EXPECT_EQ(pdcp_.count(), 0U);
}

}  // namespace
}  // namespace gstack::ran::fakes
