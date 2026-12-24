#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <vector>

#include "tests/core/fakes/fake_ausf.h"
#include "tests/core/fakes/fake_security.h"
#include "tests/core/fakes/fake_udm.h"

namespace gstack::core::fakes {
namespace {

constexpr std::string_view kSnn = "5G:mnc001.mcc001.3gppnetwork.org";
const Supi kSupi{"001010000000001"};
const PlmnId kHome{"001", "01"};

// What a USIM does with a challenge.
struct Challenge {
  Sqn sqn = 0;
  AmfField amf_field = 0;
  bool mac_ok = false;
};
Challenge open(const AkaKeys& keys, const Rand& rand, const Autn& autn) {
  const FakeAka usim(keys);
  const crypto::SecretBytes<6> ak = usim.generate(rand, 0, 0).ak;
  Challenge out;
  for (size_t i = 0; i < 6; ++i) {
    out.sqn = out.sqn << 8 | static_cast<uint8_t>(autn.v[i] ^ ak.data()[i]);
  }
  out.amf_field = static_cast<AmfField>(autn.v[6] << 8 | autn.v[7]);
  const auto mac = usim.generate(rand, out.sqn, out.amf_field).mac_a;
  out.mac_ok = std::equal(mac.begin(), mac.end(), autn.v.begin() + 8);
  return out;
}

class FakeSubscriberTest : public testing::Test {
 protected:
  FakeSubscriberTest() : ausf_(core_, udm_) {
    fake_security() = {};
    udm_.add(make_ims_subscriber(kSupi.imsi));
  }
  FakeCore core_;
  FakeUdm udm_{core_};
  FakeAusf ausf_;
};

TEST_F(FakeSubscriberTest, VectorsAdvanceTheSqnAndHoldForTheUsim) {
  // SEQ and IND (5 bits) advance together: 33, 66, ..., 31 * 33, then IND wraps.
  std::vector<Sqn> sqns;
  for (int i = 0; i < 33; ++i) {
    const Result<HomeAuthVector> vector = udm_.get_auth_vector(kSupi, kSnn, std::nullopt);
    ASSERT_TRUE(vector);
    const Challenge challenge =
        open(udm_.find(kSupi)->keys, vector.value().rand, vector.value().autn);
    EXPECT_TRUE(challenge.mac_ok);
    EXPECT_EQ(challenge.amf_field, 0x8000);
    sqns.push_back(challenge.sqn);
  }
  EXPECT_EQ(sqns[0], 33U);
  EXPECT_EQ(sqns[1], 66U);
  EXPECT_EQ(sqns[30], 31U * 33U);
  EXPECT_EQ(sqns[31], 32U << 5 | 0U);
  EXPECT_EQ(sqns[32], 33U << 5 | 1U);
  EXPECT_EQ(udm_.find(kSupi)->sqn, sqns.back());
  EXPECT_EQ(udm_.auth_vector_calls.size(), 33U);
}

TEST_F(FakeSubscriberTest, ResynchronizationFollowsTheRangeRule) {
  FakeSubscriber& subscriber = *udm_.find(kSupi);
  const FakeAka usim(subscriber.keys);
  const Rand rand{};
  const auto resync = [&](Sqn home, Sqn sqn_ms, bool good_mac) {
    subscriber.sqn = home;
    ResyncInfo info{rand, usim.make_auts(rand, sqn_ms)};
    info.auts.v[13] ^= good_mac ? 0 : 1;
    const Result<HomeAuthVector> vector = udm_.get_auth_vector(kSupi, kSnn, info);
    EXPECT_TRUE(vector);
    return open(subscriber.keys, vector.value().rand, vector.value().autn).sqn >> 5;
  };
  const Sqn delta = Sqn{1} << 28;
  // The home counter is behind: it jumps to SEQ_MS, but only with a valid MAC-S.
  EXPECT_EQ(resync(Sqn{10} << 5, Sqn{1000} << 5, true), 1001U);
  EXPECT_EQ(resync(Sqn{10} << 5, Sqn{1000} << 5, false), 11U);
  // SEQ_next = SEQ_MS is not accepted by the USIM, SEQ_MS + 1 is.
  EXPECT_EQ(resync(Sqn{999} << 5, Sqn{1000} << 5, true), 1001U);
  EXPECT_EQ(resync(Sqn{1000} << 5, Sqn{1000} << 5, true), 1001U);
  // An old AUTS does not turn the counter back.
  EXPECT_EQ(resync(Sqn{5000} << 5, Sqn{1000} << 5, true), 5001U);
  // The jump limit.
  EXPECT_EQ(resync((delta + 9) << 5, Sqn{10} << 5, true), delta + 10);
  EXPECT_EQ(resync((delta + 10) << 5, Sqn{10} << 5, true), 11U);
}

TEST_F(FakeSubscriberTest, ErrorsOfTheVectorRequest) {
  EXPECT_EQ(udm_.get_auth_vector(Supi{"001019999999999"}, kSnn, std::nullopt).error().code,
            Errc::not_found);
  HomeNetworkKey key{1, 1, {}};
  const Suci suci = conceal(kSupi, kHome, key);
  EXPECT_EQ(udm_.get_auth_vector(suci, kSnn, std::nullopt).error().code, Errc::not_found);
  udm_.home_keys.push_back(key);
  EXPECT_EQ(udm_.get_auth_vector(suci, kSnn, std::nullopt).value().supi, kSupi);
  udm_.auth_vector_faults.fail(Errc::io_error);
  const Sqn before = udm_.find(kSupi)->sqn;
  EXPECT_EQ(udm_.get_auth_vector(kSupi, kSnn, std::nullopt).error().code, Errc::io_error);
  EXPECT_EQ(udm_.find(kSupi)->sqn, before);
}

TEST_F(FakeSubscriberTest, SubscriptionDataFollowsTheDataModel) {
  // core-network.md 4.4
  const Result<AmSubscription> am = udm_.am_data(kSupi);
  ASSERT_TRUE(am);
  EXPECT_EQ(am.value().ue_ambr.dl, 1'000'000'000U);
  EXPECT_TRUE(am.value().ims_enabled);
  ASSERT_EQ(am.value().nssai.size(), 1U);
  EXPECT_EQ(am.value().nssai[0].snssai, (SNssai{1, SNssai::kNoSd}));

  const Result<SmSubscription> standard = udm_.sm_data(kSupi, {}, "");
  EXPECT_EQ(standard.value().dnn, "internet");
  EXPECT_EQ(standard.value().five_qi, 9);
  const Result<SmSubscription> ims = udm_.sm_data(kSupi, {}, "IMS");
  EXPECT_EQ(ims.value().dnn, "ims");
  EXPECT_EQ(ims.value().five_qi, 5);
  EXPECT_EQ(ims.value().session_ambr.ul, 4'000'000U);
  EXPECT_EQ(ims.value().arp.priority, 1);
  EXPECT_TRUE(ims.value().arp.can_preempt);

  EXPECT_EQ(udm_.sm_data(kSupi, {}, "corporate").error().code, Errc::not_found);
  EXPECT_EQ(udm_.sm_data(kSupi, {2, 5}, "ims").error().code, Errc::unsupported);
  EXPECT_EQ(udm_.sm_data(kSupi, {2, 5}, "").error().code, Errc::not_found);
  EXPECT_EQ(udm_.sm_data({"001019999999999"}, {}, "ims").error().code, Errc::not_found);
  EXPECT_EQ(udm_.am_data({"001019999999999"}).error().code, Errc::not_found);
  udm_.am_data_faults.fail(Errc::io_error);
  udm_.sm_data_faults.fail(Errc::io_error);
  EXPECT_EQ(udm_.am_data(kSupi).error().code, Errc::io_error);
  EXPECT_EQ(udm_.sm_data(kSupi, {}, "").error().code, Errc::io_error);
  EXPECT_EQ(udm_.sm_data_calls.at(1).dnn, "IMS");
  EXPECT_DEATH(udm_.add(make_subscriber(kSupi.imsi)), "the subscriber exists");
}

TEST_F(FakeSubscriberTest, AuthenticationSucceedsOnceWithTheRightAnswer) {
  const Result<SeAuthVector> started = ausf_.authenticate(conceal(kSupi, kHome), kSnn, {});
  ASSERT_TRUE(started);
  const SeAuthVector& vector = started.value();

  // The UE's side of TS 33.501 6.1.3.2 with its own keys.
  const AkaVector ue = FakeAka(udm_.find(kSupi)->keys).generate(vector.rand, 0, 0);
  const Key128 res_star = derive_res_star(ue.ck, ue.ik, kSnn, vector.rand, ue.res.bytes());
  EXPECT_EQ(res_star, ausf_.res_star(vector.ctx));
  EXPECT_EQ(derive_hres_star(vector.rand, res_star), vector.hxres_star);
  std::array<uint8_t, 6> sqn_xor_ak{};
  std::copy_n(vector.autn.v.begin(), 6, sqn_xor_ak.begin());

  const Result<AuthConfirmed> confirmed = ausf_.confirm(vector.ctx, res_star);
  ASSERT_TRUE(confirmed);
  EXPECT_EQ(confirmed.value().supi, kSupi);
  EXPECT_EQ(confirmed.value().kseaf,
            derive_kseaf(derive_kausf(ue.ck, ue.ik, kSnn, sqn_xor_ak), kSnn));
  EXPECT_EQ(ausf_.running(), 0U);
  EXPECT_EQ(ausf_.confirm(vector.ctx, res_star).error().code, Errc::invalid_state);
  EXPECT_EQ(core_.calls, (std::vector<std::string>{"Ausf.authenticate", "Udm.get_auth_vector",
                                                   "Ausf.confirm", "Ausf.confirm"}));
}

// core-network.md 8.2: a context belongs to its AuthCtxId, whatever others the subscriber has.
TEST_F(FakeSubscriberTest, ContextsOfOneSubscriberAreIndependent) {
  std::vector<AuthCtxId> contexts;
  contexts.reserve(5);
  for (int i = 0; i < 5; ++i) {
    contexts.push_back(ausf_.authenticate(conceal(kSupi, kHome), kSnn, {}).value().ctx);
  }
  EXPECT_EQ(ausf_.running(), 5U);
  ausf_.abandon(contexts.at(3), AbandonReason::connection_lost);
  EXPECT_FALSE(ausf_.confirm(contexts.at(1), ausf_.res_star(contexts.at(0))));
  for (const size_t i : {size_t{4}, size_t{0}, size_t{2}}) {
    EXPECT_TRUE(ausf_.confirm(contexts.at(i), ausf_.res_star(contexts.at(i))));
  }
  EXPECT_EQ(ausf_.running(), 0U);
}

TEST_F(FakeSubscriberTest, FailedAuthentications) {
  const AuthCtxId wrong = ausf_.authenticate(kSupi, kSnn, {}).value().ctx;
  EXPECT_EQ(ausf_.confirm(wrong, {}).error().code, Errc::permission_denied);
  EXPECT_EQ(ausf_.running(), 0U);
  const AuthCtxId abandoned = ausf_.authenticate(kSupi, kSnn, {}).value().ctx;
  EXPECT_NE(abandoned, wrong);
  ausf_.abandon(abandoned, AbandonReason::mac_failure);
  ausf_.abandon(abandoned, AbandonReason::timeout);  // unknown by now: ignored
  EXPECT_EQ(ausf_.confirm(abandoned, {}).error().code, Errc::invalid_state);

  udm_.auth_vector_faults.fail(Errc::io_error);
  EXPECT_EQ(ausf_.authenticate(kSupi, kSnn, {}).error().code, Errc::io_error);
  ausf_.authenticate_faults.fail(Errc::timeout);
  EXPECT_EQ(ausf_.authenticate(kSupi, kSnn, {}).error().code, Errc::timeout);
  EXPECT_EQ(udm_.auth_vector_calls.size(), 3U);
  ASSERT_EQ(ausf_.abandon_calls.size(), 2U);
  EXPECT_EQ(ausf_.abandon_calls[0].reason, AbandonReason::mac_failure);
}

TEST_F(FakeSubscriberTest, ASynchFailureNeedsTheOldContextAbandoned) {
  const SeAuthVector old = ausf_.authenticate(kSupi, kSnn, {}).value();
  const FakeAka usim(udm_.find(kSupi)->keys);
  const ResyncInfo info{old.rand, usim.make_auts(old.rand, Sqn{900} << 5)};
  EXPECT_DEATH((void)ausf_.authenticate(kSupi, kSnn, info), "abandon");
  ausf_.abandon(old.ctx, AbandonReason::synch_failure);
  const Result<SeAuthVector> next = ausf_.authenticate(kSupi, kSnn, info);
  ASSERT_TRUE(next);
  EXPECT_EQ(open(udm_.find(kSupi)->keys, next.value().rand, next.value().autn).sqn >> 5, 901U);
  EXPECT_EQ(ausf_.running(), 1U);
}

class FakeImsTest : public testing::Test {
 protected:
  FakeImsTest() {
    fake_security() = {};
    hss_.add(make_ims_record(kSupi.imsi, "900", "ims.example"));
    hss_.add(make_ims_record("001010000000002", "901", "ims.example"));
  }
  bool registered(const Impu& impu) { return hss_.locate(impu).value().registered; }

  FakeCore core_;
  FakeImsSubscriberData hss_{core_, "sip:scscf"};
  const Impi impi_{"001010000000001@ims.example"};
  const Impu sip_{"sip:+900@ims.example"}, tel_{"tel:+900"};
  const Impu temporary_{"sip:001010000000001@ims.example"};
};

TEST_F(FakeImsTest, RegistrationCoversTheWholeSet) {
  // ims.md 2.3: UAR and MAR with the temporary IMPU, then SAR
  // Nothing is assigned before MAR (ims.md 6.5: UAA 2001, then 2002).
  const Result<ScscfInfo> first = hss_.authorize(impi_, temporary_, "ims.example");
  EXPECT_EQ(first.value().name, "");
  EXPECT_FALSE(first.value().registered);
  EXPECT_TRUE(hss_.auth_vector(impi_, temporary_, std::nullopt));
  const Result<ScscfInfo> second = hss_.authorize(impi_, temporary_, "ims.example");
  EXPECT_EQ(second.value().name, "sip:scscf");
  EXPECT_FALSE(second.value().registered);
  EXPECT_EQ(hss_.assign_scscf(impi_, temporary_, "sip:other", ServerAssignment::registration)
                .error()
                .code,
            Errc::invalid_state);
  const Result<ImsProfile> profile =
      hss_.assign_scscf(impi_, temporary_, "sip:scscf", ServerAssignment::registration);
  ASSERT_TRUE(profile);
  ASSERT_EQ(profile.value().identities.size(), 3U);
  EXPECT_EQ(profile.value().identities[0].impu, sip_);
  EXPECT_FALSE(profile.value().identities[0].barred);
  EXPECT_EQ(profile.value().identities[2].impu, temporary_);
  EXPECT_TRUE(profile.value().identities[2].barred);
  EXPECT_TRUE(registered(sip_));
  EXPECT_TRUE(registered(tel_));
  EXPECT_TRUE(hss_.authorize(impi_, sip_, "").value().registered);
  EXPECT_FALSE(registered({"tel:+901"}));

  const std::optional<ImsProfile> withdrawn = hss_.withdraw(kSupi);
  ASSERT_TRUE(withdrawn);
  EXPECT_EQ(withdrawn->impi, impi_);
  EXPECT_FALSE(registered(tel_));
  EXPECT_EQ(hss_.locate(tel_).value().name, "");
  EXPECT_FALSE(hss_.withdraw(kSupi));
}

TEST_F(FakeImsTest, ALostLinkDeletesEveryRegistration) {
  ASSERT_TRUE(hss_.assign_scscf(impi_, sip_, "sip:scscf", ServerAssignment::registration));
  core_.run_event([&] { hss_.on_ims_state(ImsState::down); });
  core_.run_event([&] { hss_.on_ims_state(ImsState::up); });
  EXPECT_TRUE(registered(sip_));
  core_.run_event([&] { hss_.on_ims_state(ImsState::link_lost); });
  EXPECT_FALSE(registered(sip_));
  EXPECT_EQ(hss_.authorize(impi_, sip_, "").value().name, "");
}

TEST_F(FakeImsTest, EveryAssignmentTypeHasItsEffect) {
  // TS 29.228 6.1.2.1
  struct Case {
    ServerAssignment type;
    bool from_none, from_registered;
  };
  for (const Case& c : {Case{ServerAssignment::registration, true, true},
                        Case{ServerAssignment::re_registration, true, true},
                        Case{ServerAssignment::unregistered_user, false, true},
                        Case{ServerAssignment::timeout_deregistration, false, false},
                        Case{ServerAssignment::user_deregistration, false, false},
                        Case{ServerAssignment::administrative_deregistration, false, false},
                        Case{ServerAssignment::authentication_failure, false, true},
                        Case{ServerAssignment::authentication_timeout, false, true}}) {
    hss_.withdraw(kSupi);
    ASSERT_TRUE(hss_.assign_scscf(impi_, sip_, "s", c.type));
    EXPECT_EQ(registered(sip_), c.from_none) << static_cast<int>(c.type);
    ASSERT_TRUE(hss_.assign_scscf(impi_, sip_, "s", ServerAssignment::registration));
    ASSERT_TRUE(hss_.assign_scscf(impi_, sip_, "s", c.type));
    EXPECT_EQ(hss_.registered(kSupi), c.from_registered) << static_cast<int>(c.type);
  }
}

TEST_F(FakeImsTest, AProfileRequestNeedsTheAssignedName) {
  // TS 29.228 6.1.2.1, 8.1.2: type 0 changes nothing and has an error of its own.
  const auto request = [&](const char* name) {
    return hss_.assign_scscf(impi_, sip_, name, ServerAssignment::no_assignment);
  };
  EXPECT_EQ(request("s").error().code, Errc::permission_denied);
  ASSERT_TRUE(hss_.assign_scscf(impi_, sip_, "s", ServerAssignment::registration));
  EXPECT_TRUE(request("s"));
  EXPECT_EQ(request("other").error().code, Errc::permission_denied);
  EXPECT_TRUE(registered(sip_));
  // The name for the answer with 5005.
  EXPECT_EQ(hss_.assign_scscf(impi_, sip_, "other", ServerAssignment::re_registration).error().code,
            Errc::invalid_state);
  EXPECT_EQ(hss_.locate(sip_).value().name, "s");
}

TEST_F(FakeImsTest, ImsVectorsClearTheSeparationBit) {
  const Result<ImsAuthVector> vector = hss_.auth_vector(impi_, temporary_, std::nullopt);
  ASSERT_TRUE(vector);
  const AkaKeys keys = make_ims_record(kSupi.imsi, "900", "ims.example").keys;
  const Challenge challenge = open(keys, vector.value().rand, vector.value().autn);
  EXPECT_TRUE(challenge.mac_ok);
  EXPECT_EQ(challenge.amf_field, 0x0000);
  EXPECT_EQ(challenge.sqn, 33U);
  const AkaVector ue = FakeAka(keys).generate(vector.value().rand, 0, 0);
  EXPECT_EQ(ue.res, vector.value().xres);
  EXPECT_EQ(ue.ck, vector.value().ck);
  EXPECT_EQ(ue.ik, vector.value().ik);

  const ResyncInfo info{vector.value().rand,
                        FakeAka(keys).make_auts(vector.value().rand, Sqn{500} << 5)};
  const Result<ImsAuthVector> next = hss_.auth_vector(impi_, sip_, info);
  EXPECT_EQ(open(keys, next.value().rand, next.value().autn).sqn >> 5, 501U);
}

TEST_F(FakeImsTest, UnknownAndForeignIdentities) {
  const Impi other{"001010000000002@ims.example"};
  const Impi unknown{"x@ims.example"};
  for (const auto& [impi, impu, code] : {std::tuple{unknown, sip_, Errc::not_found},
                                         std::tuple{impi_, Impu{"tel:+9"}, Errc::not_found},
                                         std::tuple{other, sip_, Errc::invalid_argument}}) {
    EXPECT_EQ(hss_.authorize(impi, impu, "").error().code, code);
    EXPECT_EQ(hss_.auth_vector(impi, impu, {}).error().code, code);
    EXPECT_EQ(hss_.assign_scscf(impi, impu, "s", ServerAssignment::registration).error().code,
              code);
  }
  EXPECT_EQ(hss_.locate({"tel:+9"}).error().code, Errc::not_found);
  EXPECT_FALSE(hss_.registered(kSupi));

  for (Faults* faults : {&hss_.authorize_faults, &hss_.auth_vector_faults, &hss_.assign_faults,
                         &hss_.locate_faults}) {
    faults->fail(Errc::io_error);
  }
  EXPECT_EQ(hss_.authorize(impi_, sip_, "").error().code, Errc::io_error);
  EXPECT_EQ(hss_.auth_vector(impi_, sip_, {}).error().code, Errc::io_error);
  EXPECT_EQ(hss_.assign_scscf(impi_, sip_, "s", ServerAssignment::registration).error().code,
            Errc::io_error);
  EXPECT_EQ(hss_.locate(sip_).error().code, Errc::io_error);
  EXPECT_DEATH(hss_.add(make_ims_record("001010000000009", "900", "ims.example")),
               "another subscriber");
}

}  // namespace
}  // namespace gstack::core::fakes
