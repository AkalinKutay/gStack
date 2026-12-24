#include "common/log/log.h"

#include <gtest/gtest.h>

#include "core/ausf/ausf_service.h"
#include "core/udm/service/udm_service.h"
#include "tests/common/log/support.h"
#include "tests/core/aka/support.h"

// What the operator gets to see (core-network.md 2.5, 3.5): the UE is only told #9, #22 or nothing.
namespace gstack::core {
namespace {

using Lines = std::vector<std::string>;
using ausf::AusfService;
using test::from_hex;
using test::kSnn;
using test::make_sqn;
using testing::kOtherSupi;
using testing::kSupi;
using udm::UdmService;

class AkaLog : public log::LogTest, protected test::Home {
 protected:
  void SetUp() override {
    LogTest::SetUp();
    ASSERT_TRUE(log::init(config_, log::named("log")));
  }
  static Suci null_suci(const Supi& supi) {
    Bytes msin;
    for (size_t i = 5; i < supi.imsi.size(); i += 2) {
      msin.push_back(static_cast<uint8_t>((supi.imsi[i + 1] - '0') << 4 | (supi.imsi[i] - '0')));
    }
    return {{"001", "01"}, "0", 0, 0, msin};
  }
  void abandon(const SuciOrSupi& id, AbandonReason reason) {
    ausf.abandon(ausf.authenticate(id, kSnn, {}).value().ctx, reason);
  }

  UdmService udm{{"ims"}, store};
  AusfService ausf{{}, udm};
};

TEST_F(AkaLog, WhyAnAuthenticationEnded) {
  abandon(null_suci(kSupi), AbandonReason::mac_failure);
  abandon(kSupi, AbandonReason::mac_failure);
  abandon(kSupi, AbandonReason::non_5g_authentication);
  abandon(kSupi, AbandonReason::synch_failure);
  abandon(kSupi, AbandonReason::wrong_response);
  abandon(kSupi, AbandonReason::timeout);
  abandon(kSupi, AbandonReason::connection_lost);
  EXPECT_FALSE(ausf.confirm(ausf.authenticate(kSupi, kSnn, {}).value().ctx, {}));
  ausf.abandon(AuthCtxId{1}, AbandonReason::mac_failure);  // over long ago

  const std::string head = "[slot -] [CORE] ";
  const std::string supi = ": supi=" + kSupi.imsi;
  EXPECT_EQ(finish(),
            (Lines{head + "[E] MAC failure, K, OPc or the AMF field do not match the SIM" + supi,
                   head + "[W] MAC failure after a 5G-GUTI" + supi,
                   head + "[W] the UE saw the separation bit 0" + supi,
                   head + "[I] the SIM refused the SQN" + supi, head + "[W] wrong RES*" + supi,
                   head + "[I] no answer to the authentication" + supi,
                   head + "[I] connection lost during the authentication" + supi,
                   head + "[W] wrong RES*" + supi}));
}

TEST_F(AkaLog, WhyThereIsNoVector) {
  EXPECT_FALSE(udm.get_auth_vector(null_suci(kOtherSupi), kSnn, {}));
  // Profile B with the scheme output of an IMSI: 33 + 5 + 8 octets
  const Bytes output(46, 0xA5);
  EXPECT_FALSE(udm.get_auth_vector(Suci{{"999", "070"}, "1234", 2, 200, output}, kSnn, {}));
  // One that is much too long is cut.
  EXPECT_FALSE(udm.get_auth_vector(Suci{{"001", "01"}, "0", 0, 0, Bytes(60'000, 0xFF)}, kSnn, {}));
  store.write_fault = Errc::io_error;
  EXPECT_FALSE(udm.get_auth_vector(kSupi, kSnn, {}));

  std::string hex;
  for (size_t i = 0; i < output.size(); ++i) {
    hex += "a5";
  }
  const Lines lines = finish();
  ASSERT_EQ(lines.size(), 6U);
  const std::string head = "[slot -] [CORE] ";
  EXPECT_EQ(lines[0], head + "[W] unknown subscriber: supi=" + kOtherSupi.imsi);
  EXPECT_EQ(lines[1], head +
                          "[W] SUCI not opened: mcc=999 mnc=070 rid=1234 scheme=2 key_id=200 "
                          "reason=no such home network key");
  EXPECT_EQ(lines[2], head + "[W] SUCI not opened: octets=46 output=" + hex);
  EXPECT_EQ(lines[3], head +
                          "[W] SUCI not opened: mcc=001 mnc=01 rid=0 scheme=0 key_id=0 "
                          "reason=the SUCI does not hold an IMSI");
  EXPECT_EQ(lines[4], head + "[W] SUCI not opened: octets=60000 output=" + std::string(92, 'f'));
  EXPECT_EQ(lines[5],
            head + "[E] no authentication vector: supi=" + kSupi.imsi + " reason=injected fault");
}

TEST_F(AkaLog, WhatAutsDid) {
  usim.accept_up_to(make_sqn(700));
  const HomeAuthVector vector = udm.get_auth_vector(kSupi, kSnn, {}).value();
  ResyncInfo resync{vector.rand, usim.authenticate(vector.rand, vector.autn).auts};
  resync.auts.v[13] ^= 1;
  EXPECT_TRUE(udm.get_auth_vector(kSupi, kSnn, resync));
  resync.auts.v[13] ^= 1;
  EXPECT_TRUE(udm.get_auth_vector(kSupi, kSnn, resync));
  EXPECT_TRUE(udm.get_auth_vector(kSupi, kSnn, resync));  // in range by now
  EXPECT_EQ(finish(),
            (Lines{"[slot -] [CORE] [W] AUTS ignored, wrong MAC-S: supi=" + kSupi.imsi,
                   "[slot -] [CORE] [I] SQN counter set to that of the SIM: supi=" + kSupi.imsi}));
}

TEST_F(AkaLog, LimitsOfTheAusf) {
  auto now = std::chrono::steady_clock::time_point();
  AusfService small({std::chrono::seconds(1), 1}, udm, [&] { return now; });  // T3560, max_ues
  EXPECT_TRUE(small.authenticate(kSupi, kSnn, {}));
  EXPECT_FALSE(small.authenticate(kSupi, kSnn, {}));
  now += std::chrono::seconds(16);
  EXPECT_TRUE(small.authenticate(kSupi, kSnn, {}));
  const std::string head = "[slot -] [CORE] ";
  EXPECT_EQ(finish(), (Lines{head + "[W] authentication refused: running=1",
                             head + "[W] authentications expired: count=1"}));
}

}  // namespace
}  // namespace gstack::core
