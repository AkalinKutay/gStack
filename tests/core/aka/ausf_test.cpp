#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <string>
#include <vector>

#include "core/ausf/ausf_service.h"
#include "core/security/api.h"
#include "tests/core/aka/usim.h"
#include "tests/core/fakes/fake_udm.h"
#include "tests/core/security/support.h"

namespace gstack::core::ausf {
namespace {

using namespace std::chrono_literals;
using test::to_bytes;
using test::Usim;

constexpr std::string_view kSnn = "5G:mnc001.mcc001.3gppnetwork.org";
constexpr uint32_t kLimit = 8;
constexpr auto kLifeTime = 96s;  // 16 x T3560
constexpr std::array kAllReasons = {
    AbandonReason::mac_failure,   AbandonReason::non_5g_authentication,
    AbandonReason::synch_failure, AbandonReason::wrong_response,
    AbandonReason::timeout,       AbandonReason::connection_lost};

Supi supi(int number) { return {std::to_string(1'010'000'000'000 + number).insert(0, "00")}; }

class AusfTest : public ::testing::Test {
 protected:
  AusfTest() {
    for (int i = 0; i < 40; ++i) {
      udm.add(fakes::make_subscriber(supi(i).imsi));
    }
  }

  SeAuthVector start(const SuciOrSupi& id) {
    Result<SeAuthVector> made = ausf.authenticate(id, kSnn, {});
    EXPECT_TRUE(made) << (made ? "" : made.error().message);
    return made ? made.value() : SeAuthVector{};
  }
  // What the phone with the SIM of `number` makes of a challenge.
  test::PhoneKeys phone(int number, const SeAuthVector& vector) {
    const AkaKeys& keys = udm.find(supi(number))->keys;
    Usim usim(to_bytes(keys.k.bytes()), to_bytes(keys.opc.bytes()));
    const Usim::Answer answer = usim.authenticate(vector.rand, vector.autn);
    EXPECT_EQ(answer.verdict, Usim::Verdict::accepted);
    return test::phone_keys(answer, kSnn, vector.rand, vector.autn);
  }
  Key128 res_star(int number, const SeAuthVector& vector) {
    return test::fixed<Key128>(phone(number, vector).res_star);
  }
  Errc confirm_error(AuthCtxId ctx, const Key128& res_star) {
    const Result<AuthConfirmed> confirmed = ausf.confirm(ctx, res_star);
    EXPECT_FALSE(confirmed);
    return confirmed ? Errc::internal : confirmed.error().code;
  }

  fakes::FakeCore core;
  fakes::FakeUdm udm{core};
  std::chrono::steady_clock::time_point now{1h};
  AusfService ausf{{6s, kLimit}, udm, [this] { return now; }};
};

TEST_F(AusfTest, RightAnswer) {
  const SeAuthVector vector = start(supi(0));
  const test::PhoneKeys keys = phone(0, vector);
  // The check of the AMF, TS 33.501 V17.16.0 6.1.3.2.0 step 9
  EXPECT_EQ(to_bytes(vector.hxres_star.bytes()), test::hres_star(vector.rand, keys.res_star));
  const Result<AuthConfirmed> confirmed =
      ausf.confirm(vector.ctx, test::fixed<Key128>(keys.res_star));
  ASSERT_TRUE(confirmed);
  EXPECT_EQ(confirmed.value().supi, supi(0));
  EXPECT_EQ(to_bytes(confirmed.value().kseaf.bytes()), keys.kseaf);
  EXPECT_EQ(ausf.running(), 0U);
}

TEST_F(AusfTest, OneAnswerPerChallenge) {
  const SeAuthVector right = start(supi(0));
  const Key128 answer = res_star(0, right);
  EXPECT_TRUE(ausf.confirm(right.ctx, answer));
  EXPECT_EQ(confirm_error(right.ctx, answer), Errc::invalid_state);

  const SeAuthVector wrong = start(supi(0));
  EXPECT_EQ(confirm_error(wrong.ctx, answer), Errc::permission_denied);
  EXPECT_EQ(ausf.running(), 0U);
  EXPECT_EQ(confirm_error(wrong.ctx, res_star(0, wrong)), Errc::invalid_state);
}

TEST_F(AusfTest, EveryBitOfTheAnswerCounts) {
  for (size_t bit = 0; bit < 128; ++bit) {
    const SeAuthVector vector = start(supi(0));
    Key128 answer = res_star(0, vector);
    answer.data()[bit / 8] ^= static_cast<uint8_t>(1U << (bit % 8));
    ASSERT_EQ(confirm_error(vector.ctx, answer), Errc::permission_denied) << bit;
  }
}

TEST_F(AusfTest, UnknownContexts) {
  EXPECT_EQ(confirm_error(AuthCtxId{1}, {}), Errc::invalid_state);
  const SeAuthVector vector = start(supi(0));
  const AuthCtxId unknown{vector.ctx.value + 1};
  EXPECT_EQ(confirm_error(unknown, res_star(0, vector)), Errc::invalid_state);
  ausf.abandon(unknown, AbandonReason::timeout);
  EXPECT_EQ(ausf.running(), 1U);
  EXPECT_TRUE(ausf.confirm(vector.ctx, res_star(0, vector)));
}

TEST_F(AusfTest, EveryReasonEndsTheContext) {
  for (const AbandonReason reason : kAllReasons) {
    SCOPED_TRACE(static_cast<int>(reason));
    const SeAuthVector other = start(supi(1));
    const SeAuthVector vector = start(supi(0));
    ausf.abandon(vector.ctx, reason);
    EXPECT_EQ(ausf.running(), 1U);
    EXPECT_EQ(confirm_error(vector.ctx, res_star(0, vector)), Errc::invalid_state);
    ausf.abandon(vector.ctx, reason);
    EXPECT_TRUE(ausf.confirm(other.ctx, res_star(1, other)));
  }
}

TEST_F(AusfTest, PassesTheRequestOn) {
  const ResyncInfo resync{{{1, 2, 3}}, {{4, 5, 6}}};
  const Suci suci{{"001", "01"}, "0", 0, 0, test::from_hex("0000000010")};
  ASSERT_TRUE(ausf.authenticate(suci, kSnn, resync));
  ASSERT_EQ(udm.auth_vector_calls.size(), 1U);
  const auto& call = udm.auth_vector_calls[0];
  EXPECT_EQ(std::get<Suci>(call.id).output, suci.output);
  EXPECT_EQ(call.snn, kSnn);
  ASSERT_TRUE(call.resync);
  EXPECT_EQ(call.resync->rand.v, resync.rand.v);
  EXPECT_EQ(call.resync->auts.v, resync.auts.v);
}

TEST_F(AusfTest, ErrorsOfTheUdm) {
  for (const Errc code :
       {Errc::not_found, Errc::permission_denied, Errc::parse_error, Errc::io_error}) {
    udm.auth_vector_faults.fail(code);
    const Result<SeAuthVector> made = ausf.authenticate(supi(0), kSnn, {});
    ASSERT_FALSE(made);
    EXPECT_EQ(made.error().code, code);
    EXPECT_EQ(ausf.running(), 0U);
  }
}

// ---- Several contexts of one subscriber ----

// core-network.md 8.2: whoever repeats a SUCI or 5G-GUTI must not disturb the phone.
TEST_F(AusfTest, ContextsOfOneSubscriberAreIndependent) {
  const Suci suci{{"001", "01"}, "0", 0, 0, test::from_hex("0000000001")};  // MSIN 0000000010
  const SeAuthVector phone_first = start(suci);
  const SeAuthVector by_suci = start(suci);
  const SeAuthVector by_supi = start(supi(10));
  const SeAuthVector phone_second = start(supi(10));
  EXPECT_EQ(ausf.running(), 4U);
  // No way of ending one of them ends another.
  ausf.abandon(by_suci.ctx, AbandonReason::connection_lost);
  EXPECT_EQ(confirm_error(by_supi.ctx, res_star(10, phone_first)), Errc::permission_denied);
  EXPECT_EQ(ausf.running(), 2U);
  EXPECT_TRUE(ausf.confirm(phone_second.ctx, res_star(10, phone_second)));
  const Result<AuthConfirmed> confirmed = ausf.confirm(phone_first.ctx, res_star(10, phone_first));
  ASSERT_TRUE(confirmed);
  EXPECT_EQ(confirmed.value().supi, supi(10));
}

TEST_F(AusfTest, RepeatedRequestsLeaveThePhoneAlone) {
  const Suci suci{{"001", "01"}, "0", 0, 0, test::from_hex("0000000010")};  // MSIN 0000000001
  const SeAuthVector real = start(suci);
  uint32_t copies = 0;
  for (int i = 0; i < 20'000; ++i) {
    if (ausf.authenticate(suci, kSnn, {})) {
      ++copies;
    }
    ASSERT_LE(ausf.running(), kLimit);
  }
  EXPECT_EQ(copies, kLimit - 1);
  EXPECT_EQ(udm.auth_vector_calls.size(), kLimit);
  EXPECT_TRUE(ausf.confirm(real.ctx, res_star(1, real)));
}

// ---- Life time and limits ----

TEST_F(AusfTest, LifeTime) {
  const SeAuthVector in_time = start(supi(0));
  const SeAuthVector late = start(supi(1));
  now += kLifeTime - 1ns;
  EXPECT_TRUE(ausf.confirm(in_time.ctx, res_star(0, in_time)));
  now += 1ns;
  EXPECT_EQ(confirm_error(late.ctx, res_star(1, late)), Errc::invalid_state);
  EXPECT_EQ(ausf.running(), 0U);
}

// Three times the same challenge, each repeated until T3560 has run out for the fifth time
TEST_F(AusfTest, LifeTimeFollowsT3560) {
  for (const std::chrono::seconds t3560 : {1s, 6s, 20s}) {
    AusfService other({t3560, kLimit}, udm, [this] { return now; });
    const SeAuthVector vector = other.authenticate(supi(0), kSnn, {}).value();
    now += 15 * t3560;
    EXPECT_TRUE(other.confirm(vector.ctx, res_star(0, vector))) << t3560.count();
  }
}

TEST_F(AusfTest, ExpiredContextsLeaveWithTheNextRequest) {
  start(supi(0));
  now += kLifeTime / 2;
  const SeAuthVector young = start(supi(1));
  now += kLifeTime / 2;
  start(supi(2));
  EXPECT_EQ(ausf.running(), 2U);
  EXPECT_TRUE(ausf.confirm(young.ctx, res_star(1, young)));
}

TEST_F(AusfTest, LimitRefusesWithoutAskingTheUdm) {
  std::vector<SeAuthVector> open;
  for (uint32_t i = 0; i < kLimit; ++i) {
    open.push_back(start(supi(static_cast<int>(i))));
  }
  const size_t asked = udm.auth_vector_calls.size();
  const Result<SeAuthVector> refused = ausf.authenticate(supi(30), kSnn, {});
  ASSERT_FALSE(refused);
  EXPECT_EQ(refused.error().code, Errc::no_resource);
  EXPECT_EQ(udm.auth_vector_calls.size(), asked);
  EXPECT_EQ(ausf.running(), kLimit);

  // The running ones go on, and each that ends makes room.
  EXPECT_TRUE(ausf.confirm(open.at(0).ctx, res_star(0, open.at(0))));
  start(supi(30));
  ausf.abandon(open.at(1).ctx, AbandonReason::connection_lost);
  start(supi(31));
  EXPECT_FALSE(ausf.authenticate(supi(32), kSnn, {}));
  now += kLifeTime;
  start(supi(32));
  EXPECT_EQ(ausf.running(), 1U);
}

// Somebody who plays a phone can send any number of registrations with any SUCI.
TEST_F(AusfTest, RefusedRequestsTakeNoMemory) {
  start(supi(5));
  for (int i = 0; i < 20'000; ++i) {
    const auto low = static_cast<uint8_t>(i % 10);
    const Bytes msin{0x99, 0x99, 0x99, static_cast<uint8_t>(i / 10 % 10), low};
    ASSERT_FALSE(ausf.authenticate(Suci{{"001", "01"}, "0", 0, 0, msin}, kSnn, {}));
    ASSERT_EQ(ausf.running(), 1U);
  }
}

}  // namespace
}  // namespace gstack::core::ausf
