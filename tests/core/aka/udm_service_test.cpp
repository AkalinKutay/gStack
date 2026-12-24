#include "core/udm/service/udm_service.h"

#include <gtest/gtest.h>

#include "core/ausf/ausf_service.h"
#include "tests/core/aka/support.h"

namespace gstack::core::udm {
namespace {

using test::from_hex;
using test::kSnn;
using test::make_sqn;
using test::Usim;
using test::Vector;
using testing::kOtherSupi;
using testing::kSupi;

class UdmServiceTest : public test::AkaTest {
 protected:
  UdmService udm{{"ims"}, store};
};

// ---- Authentication vectors ----

TEST_F(UdmServiceTest, HomeVectorMatchesTheKeysOfThePhone) {
  const Result<HomeAuthVector> made = udm.get_auth_vector(kSupi, kSnn, {});
  ASSERT_TRUE(made);
  const HomeAuthVector& home = made.value();
  EXPECT_EQ(home.supi, kSupi);
  EXPECT_TRUE(test::separation_bit(home.autn));
  const Usim::Answer answer = usim.authenticate(home.rand, home.autn);
  ASSERT_EQ(answer.verdict, Usim::Verdict::accepted);
  const test::PhoneKeys phone = test::phone_keys(answer, kSnn, home.rand, home.autn);
  EXPECT_EQ(test::to_bytes(home.xres_star.bytes()), phone.res_star);
  EXPECT_EQ(test::to_bytes(home.kausf.bytes()), phone.kausf);
}

// Milenage has a RES of 8 octets only. RES, CK and IK of the SIM are those of the test data here;
// the phone makes RES* and its keys from them, and the AUSF confirms.
TEST(UdmServiceTuak, EveryLengthOfRes) {
  std::vector<size_t> lengths;
  for (const Vector& v : test::tuak_sets()) {
    SCOPED_TRACE(v.source);
    const testing::StoreDirectory directory;
    const auto db = directory.open();
    test::add_tuak_subscriber(*db, v);
    UdmService udm({"ims"}, *db, [&] { return test::fixed<Rand>(v["rand"]); });
    const Usim::Answer answer{Usim::Verdict::accepted, v["f2"], v["f3"], v["f4"], {}};

    const Result<HomeAuthVector> made = udm.get_auth_vector(kSupi, kSnn, {});
    ASSERT_TRUE(made) << made.error().message;
    const HomeAuthVector& home = made.value();
    const test::PhoneKeys keys = test::phone_keys(answer, kSnn, home.rand, home.autn);
    EXPECT_EQ(test::to_bytes(home.xres_star.bytes()), keys.res_star);
    EXPECT_EQ(test::to_bytes(home.kausf.bytes()), keys.kausf);

    ausf::AusfService ausf({}, udm);
    const SeAuthVector vector = ausf.authenticate(kSupi, kSnn, {}).value();
    const test::PhoneKeys next = test::phone_keys(answer, kSnn, vector.rand, vector.autn);
    const Result<AuthConfirmed> confirmed =
        ausf.confirm(vector.ctx, test::fixed<Key128>(next.res_star));
    ASSERT_TRUE(confirmed);
    EXPECT_EQ(test::to_bytes(confirmed.value().kseaf.bytes()), next.kseaf);
    lengths.push_back(v["f2"].size());
  }
  EXPECT_EQ(lengths, (std::vector<size_t>{4, 8, 16}));
}

TEST_F(UdmServiceTest, AutsReachesTheCounter) {
  usim.accept_up_to(make_sqn(400));
  const HomeAuthVector first = udm.get_auth_vector(kSupi, kSnn, {}).value();
  const Usim::Answer answer = usim.authenticate(first.rand, first.autn);
  ASSERT_EQ(answer.verdict, Usim::Verdict::synch_failure);
  const HomeAuthVector second =
      udm.get_auth_vector(kSupi, kSnn, ResyncInfo{first.rand, answer.auts}).value();
  EXPECT_EQ(usim.authenticate(second.rand, second.autn).verdict, Usim::Verdict::accepted);
}

TEST_F(UdmServiceTest, UnknownSupi) {
  const auto made = udm.get_auth_vector(kOtherSupi, kSnn, {});
  ASSERT_FALSE(made);
  EXPECT_EQ(made.error().code, Errc::not_found);
}

TEST_F(UdmServiceTest, DatabaseThatCannotWrite) {
  store.write_fault = Errc::io_error;
  const auto made = udm.get_auth_vector(kSupi, kSnn, {});
  ASSERT_FALSE(made);
  EXPECT_EQ(made.error().code, Errc::io_error);
}

// ---- SUCI ----

// The test data of TS 33.501 V17.16.0 C.4.3.1 and C.4.4.1: IMSI 274012001002086, key 27.
class SuciTest : public UdmServiceTest {
 protected:
  static inline const Supi kSuciSupi{"274012001002086"};
  static constexpr uint8_t kKeyId = 27;

  SuciTest() {
    EXPECT_TRUE(db->add(testing::make_subscriber(kSuciSupi), testing::milenage_secrets()));
    for (const Vector& v : test::vectors("ecies")) {
      if (v.has("icb")) {
        profiles.push_back(v);
      }
    }
    EXPECT_EQ(profiles.size(), 2U);
  }
  static Suci suci(const Vector& v, uint8_t key_id) {
    using test::operator+;
    return {{"274", "012"},
            "678",
            v["scheme"].at(0),
            key_id,
            v["public_key"] + v["ciphertext"] + v["mac"]};
  }
  void add_key(const Vector& v, uint8_t key_id) const {
    ASSERT_TRUE(
        db->add_home_key({key_id, v["scheme"].at(0), test::fixed<Key256>(v["private_key"])}));
  }
  Errc refusal(const Suci& suci) {
    const auto made = udm.get_auth_vector(suci, kSnn, {});
    EXPECT_FALSE(made);
    EXPECT_EQ(db->aka_record(kSuciSupi, AuthApp::usim).value().sqn, 0U);
    return made ? Errc::internal : made.error().code;
  }

  std::vector<Vector> profiles;
};

TEST_F(SuciTest, EveryScheme) {
  const Suci null{{"274", "012"}, "0", 0, 0, from_hex("00012080f6")};  // C.4.2.1
  EXPECT_EQ(udm.get_auth_vector(null, kSnn, {}).value().supi, kSuciSupi);
  uint8_t key_id = kKeyId;
  for (const Vector& v : profiles) {
    add_key(v, key_id);
    const auto made = udm.get_auth_vector(suci(v, key_id), kSnn, {});
    ASSERT_TRUE(made) << v << made.error().message;
    EXPECT_EQ(made.value().supi, kSuciSupi);
    EXPECT_EQ(usim.authenticate(made.value().rand, made.value().autn).verdict,
              Usim::Verdict::accepted);
    ++key_id;
  }
}

// core-network.md 8.2: all of these are answered with #9.
TEST_F(SuciTest, Refusals) {
  const Vector& a = profiles.at(0);
  const Vector& b = profiles.at(1);
  EXPECT_EQ(refusal(suci(a, kKeyId)), Errc::not_found);  // no key at all
  add_key(a, kKeyId);
  EXPECT_EQ(refusal(suci(a, kKeyId + 1)), Errc::not_found);
  EXPECT_EQ(refusal(suci(a, 0)), Errc::not_found);
  EXPECT_EQ(refusal(suci(b, kKeyId)), Errc::not_found);  // the key is for the other profile
  Suci wrong_mac = suci(a, kKeyId);
  wrong_mac.output.back() ^= 0x01;
  EXPECT_EQ(refusal(wrong_mac), Errc::permission_denied);
  EXPECT_EQ(refusal({{"274", "012"}, "0", 0, 0, from_hex("0a")}), Errc::parse_error);
  EXPECT_EQ(refusal({{"274", "012"}, "0", 0, 0, {}}), Errc::parse_error);
  EXPECT_EQ(refusal({{"274", "012"}, "0", 0, 0, from_hex("00012080f7")}), Errc::not_found);
}

// Congestion (#22) and not #9: the SUCI is right.
TEST_F(SuciTest, UnreadableHomeKeyIsAnErrorOfTheDatabase) {
  add_key(profiles.at(0), kKeyId);
  testing::RawDatabase(directory.files().database)
      .run("UPDATE home_key SET priv_enc = zeroblob(60)");
  ASSERT_EQ(db->home_key(kKeyId).error().code, Errc::permission_denied);
  EXPECT_EQ(refusal(suci(profiles.at(0), kKeyId)), Errc::io_error);
}

// ---- Subscription data ----

TEST_F(UdmServiceTest, AmData) {
  const SNssai second{1, 0x00ABCD};
  ASSERT_TRUE(db->add_slice(kSupi, {second, false}));
  ASSERT_TRUE(db->change(kSupi,
                         [](SubscriberRecord& subscriber) {
                           subscriber.ue_ambr = {2'000'000, 1'000'000};
                         },
                         {}));
  AmSubscription data = udm.am_data(kSupi).value();
  EXPECT_EQ(data.ue_ambr.dl, 2'000'000U);
  EXPECT_EQ(data.ue_ambr.ul, 1'000'000U);
  ASSERT_EQ(data.nssai.size(), 2U);
  EXPECT_EQ(data.nssai[0].snssai, SNssai{});
  EXPECT_TRUE(data.nssai[0].is_default);
  EXPECT_EQ(data.nssai[1].snssai, second);
  EXPECT_FALSE(data.nssai[1].is_default);
  EXPECT_FALSE(data.blocked);
  EXPECT_FALSE(data.ims_enabled);

  ASSERT_TRUE(
      db->change(kSupi, [](SubscriberRecord& subscriber) { subscriber.blocked = true; }, {}));
  EXPECT_TRUE(udm.am_data(kSupi).value().blocked);
  EXPECT_EQ(udm.am_data(kOtherSupi).error().code, Errc::not_found);
}

// core-network.md 4.4: the IMS record and a session row of the IMS DNN, both.
TEST_F(UdmServiceTest, ImsIsEnabledWithRecordAndSession) {
  const ImsRecord record = make_ims_record(kSupi, "491700000001", 2).value();
  ASSERT_TRUE(db->set_ims(record, {}, SNssai{}));
  EXPECT_TRUE(udm.am_data(kSupi).value().ims_enabled);
  EXPECT_TRUE(UdmService({"IMS"}, store).am_data(kSupi).value().ims_enabled);
  EXPECT_FALSE(UdmService({"voice"}, store).am_data(kSupi).value().ims_enabled);
  EXPECT_FALSE(UdmService({""}, store).am_data(kSupi).value().ims_enabled);

  ASSERT_TRUE(db->remove_session(kSupi, SNssai{}, "ims"));
  EXPECT_FALSE(udm.am_data(kSupi).value().ims_enabled);

  ASSERT_TRUE(db->remove_ims(kSupi));
  ASSERT_TRUE(db->add_session(kSupi, ims_session()));
  EXPECT_FALSE(udm.am_data(kSupi).value().ims_enabled);
}

TEST_F(UdmServiceTest, SmData) {
  const SNssai second{1, 0x00ABCD};
  ASSERT_TRUE(db->add_slice(kSupi, {second, false}));
  SessionRecord camera = internet_session(second);
  camera.data.dnn = "camera";
  camera.data.session_ambr = {3'000'000, 4'000'000};
  camera.data.five_qi = 7;
  camera.data.arp = {3, true, true};
  camera.data.integrity = UpSecurityPolicy::required;
  camera.data.static_ipv4 = Ipv4{0x0A2D0005};
  camera.is_default = false;
  ASSERT_TRUE(db->add_session(kSupi, camera));
  ASSERT_TRUE(db->add_session(kSupi, ims_session()));

  // By name, whatever the case (TS 23.003 V17.11.0 9.1)
  for (const std::string_view dnn : {"camera", "CamERA"}) {
    const SmSubscription data = udm.sm_data(kSupi, second, dnn).value();
    EXPECT_EQ(data.dnn, "camera");
    EXPECT_EQ(data.type, PduSessionType::ipv4);
    EXPECT_EQ(data.session_ambr.dl, 3'000'000U);
    EXPECT_EQ(data.session_ambr.ul, 4'000'000U);
    EXPECT_EQ(data.five_qi, 7);
    EXPECT_EQ(data.arp.priority, 3);
    EXPECT_TRUE(data.arp.can_preempt);
    EXPECT_TRUE(data.arp.preemptable);
    EXPECT_EQ(data.integrity, UpSecurityPolicy::required);
    EXPECT_EQ(data.ciphering, std::nullopt);
    EXPECT_EQ(data.static_ipv4, Ipv4{0x0A2D0005});
  }
  EXPECT_EQ(udm.sm_data(kSupi, SNssai{}, "ims").value().five_qi, 5);

  // Without a name: the default of the slice, and not the only session of the other one
  EXPECT_EQ(udm.sm_data(kSupi, SNssai{}, "").value().dnn, "internet");
  EXPECT_EQ(udm.sm_data(kSupi, second, "").error().code, Errc::not_found);

  // #70 and #27
  EXPECT_EQ(udm.sm_data(kSupi, second, "INTERNET").error().code, Errc::unsupported);
  EXPECT_EQ(udm.sm_data(kSupi, SNssai{}, "camera").error().code, Errc::unsupported);
  EXPECT_EQ(udm.sm_data(kSupi, SNssai{2, SNssai::kNoSd}, "camera").error().code, Errc::unsupported);
  EXPECT_EQ(udm.sm_data(kSupi, second, "camer").error().code, Errc::not_found);
  EXPECT_EQ(udm.sm_data(kSupi, second, "cameras").error().code, Errc::not_found);
  EXPECT_EQ(udm.sm_data(kOtherSupi, SNssai{}, "internet").error().code, Errc::not_found);
}

// Two slices with the same DNN are two subscriptions.
TEST_F(UdmServiceTest, SmDataOfTheRequestedSlice) {
  const SNssai second{2, SNssai::kNoSd};
  ASSERT_TRUE(db->add_slice(kSupi, {second, false}));
  SessionRecord session = internet_session(second);
  session.data.five_qi = 8;
  ASSERT_TRUE(db->add_session(kSupi, session));
  EXPECT_EQ(udm.sm_data(kSupi, SNssai{}, "internet").value().five_qi, 9);
  EXPECT_EQ(udm.sm_data(kSupi, second, "internet").value().five_qi, 8);
  EXPECT_EQ(udm.sm_data(kSupi, second, "").value().five_qi, 8);
}

}  // namespace
}  // namespace gstack::core::udm
