#include "core/udm/arpf/arpf.h"

#include <gtest/gtest.h>

#include <set>

#include "tests/core/aka/support.h"

namespace gstack::core::udm {
namespace {

using test::from_hex;
using test::make_sqn;
using test::to_bytes;
using test::Usim;
using test::Vector;
using testing::kSupi;
using Verdict = Usim::Verdict;

class ArpfTest : public test::AkaTest {
 protected:
  AuthenticationVector vector_5g(const std::optional<ResyncInfo>& resync = {}) {
    Result<AuthenticationVector> made = arpf.vector_5g(kSupi, resync);
    EXPECT_TRUE(made) << (made ? "" : made.error().message);
    return made ? made.value() : AuthenticationVector{};
  }
  AuthenticationVector vector_ims(AuthApp app = AuthApp::usim,
                                  const std::optional<ResyncInfo>& resync = {}) {
    Result<AuthenticationVector> made = arpf.vector_ims(kSupi, app, resync);
    EXPECT_TRUE(made) << (made ? "" : made.error().message);
    return made ? made.value() : AuthenticationVector{};
  }
  // The SIM refuses the next vector and asks for resynchronisation.
  ResyncInfo refused() {
    const AuthenticationVector vector = vector_5g();
    const Usim::Answer answer = usim.authenticate(vector.rand, vector.autn);
    EXPECT_EQ(answer.verdict, Verdict::synch_failure);
    return {vector.rand, answer.auts};
  }

  Arpf arpf{store};
};

// ---- Vectors ----

// A whole AUTN from the test data: SQN xor f5, AMF, f1. The store holds the SQN before that of the
// set. An AMF without the separation bit can only come out of the vector for IMS.
TEST(ArpfTestData, Milenage) {
  int count = 0;
  for (const Vector& v : test::vectors("milenage")) {
    SCOPED_TRACE(v.source);
    const testing::StoreDirectory directory;
    const auto db = directory.open();
    const auto amf = static_cast<AmfField>(test::number(v["amf"]));
    const Sqn sqn = test::number(v["sqn"]);
    SubscriberRecord subscriber = testing::make_subscriber();
    subscriber.amf_field = static_cast<AmfField>(amf | 0x8000);
    subscriber.sqn = test::sqn_before(sqn);
    AkaSecrets secrets;
    ASSERT_TRUE(secrets.k.assign(v["k"]) && secrets.opc.assign(v["opc"]));
    ASSERT_TRUE(db->add(subscriber, secrets));
    Arpf arpf(*db, [&] { return test::fixed<Rand>(v["rand"]); });

    const Result<AuthenticationVector> made =
        (amf & 0x8000) != 0 ? arpf.vector_5g(kSupi, {}) : arpf.vector_ims(kSupi, AuthApp::usim, {});
    ASSERT_TRUE(made) << made.error().message;
    Bytes sqn_xor_ak = v["sqn"];
    for (size_t i = 0; i < sqn_xor_ak.size(); ++i) {
      sqn_xor_ak[i] ^= v["f5"][i];
    }
    using test::operator+;
    EXPECT_EQ(to_bytes(made.value().rand.v), v["rand"]);
    EXPECT_EQ(to_bytes(made.value().autn.v), sqn_xor_ak + v["amf"] + v["f1"]);
    EXPECT_EQ(to_bytes(made.value().res.bytes()), v["f2"]);
    EXPECT_EQ(to_bytes(made.value().ck.bytes()), v["f3"]);
    EXPECT_EQ(to_bytes(made.value().ik.bytes()), v["f4"]);
    EXPECT_EQ(db->aka_record(kSupi, AuthApp::usim).value().sqn, sqn);
    ++count;
  }
  EXPECT_EQ(count, 26);
}

// MAC-A has 64 bits here (TS 35.231 V17.0.0 7.2), as in set 6.3 only.
TEST(ArpfTestData, Tuak) {
  int count = 0;
  int with_mac = 0;
  for (const Vector& v : test::tuak_sets()) {
    SCOPED_TRACE(v.source);
    const testing::StoreDirectory directory;
    const auto db = directory.open();
    test::add_tuak_subscriber(*db, v);
    Arpf arpf(*db, [&] { return test::fixed<Rand>(v["rand"]); });

    const Result<AuthenticationVector> made = arpf.vector_5g(kSupi, {});
    ASSERT_TRUE(made) << made.error().message;
    const Bytes autn = to_bytes(made.value().autn.v);
    for (size_t i = 0; i < 6; ++i) {
      EXPECT_EQ(autn[i], v["sqn"][i] ^ v["f5"][i]);
    }
    EXPECT_EQ(Bytes(autn.begin() + 6, autn.begin() + 8), v["amf"]);
    if (v["f1"].size() == 8) {
      EXPECT_EQ(Bytes(autn.begin() + 8, autn.end()), v["f1"]);
      ++with_mac;
    }
    EXPECT_EQ(to_bytes(made.value().res.bytes()), v["f2"]);
    EXPECT_EQ(to_bytes(made.value().ck.bytes()), v["f3"]);
    EXPECT_EQ(to_bytes(made.value().ik.bytes()), v["f4"]);
    ++count;
  }
  EXPECT_EQ(count, 3);  // 6.3, 6.4 and 6.6
  EXPECT_EQ(with_mac, 1);
}

TEST_F(ArpfTest, RandDiffersInEveryVector) {
  std::set<std::array<uint8_t, 16>> all;
  std::array<std::set<uint8_t>, 16> values;  // of each octet
  for (int i = 0; i < 50; ++i) {
    const Rand rand = vector_5g().rand;
    all.insert(rand.v);
    for (size_t octet = 0; octet < values.size(); ++octet) {
      values[octet].insert(rand.v[octet]);
    }
  }
  EXPECT_EQ(all.size(), 50U);
  // 50 random octets have 45 values on average; 25 or fewer do not happen by chance.
  for (size_t octet = 0; octet < values.size(); ++octet) {
    EXPECT_GT(values[octet].size(), 25U) << octet;
  }
}

TEST_F(ArpfTest, SeparationBitTellsTheTwoUses) {
  ASSERT_TRUE(
      db->change(kSupi, [](SubscriberRecord& subscriber) { subscriber.amf_field = 0x8123; }, {}));
  const AuthenticationVector for_5g = vector_5g();
  const AuthenticationVector for_ims = vector_ims();
  // The other bits belong to the operator (TS 33.102 V17.0.0 Annex H).
  EXPECT_EQ(Bytes(for_5g.autn.v.begin() + 6, for_5g.autn.v.begin() + 8), from_hex("8123"));
  EXPECT_EQ(Bytes(for_ims.autn.v.begin() + 6, for_ims.autn.v.begin() + 8), from_hex("0123"));
  EXPECT_EQ(usim.authenticate(for_5g.rand, for_5g.autn).verdict, Verdict::accepted);
  EXPECT_EQ(usim.authenticate(for_ims.rand, for_ims.autn).verdict, Verdict::accepted);
}

// ---- Counters ----

TEST_F(ArpfTest, FirstVectorsOfANewSubscriber) {
  for (Sqn seq = 1; seq <= 40; ++seq) {
    const AuthenticationVector vector = vector_5g();
    ASSERT_EQ(usim.sqn_of(vector.rand, vector.autn), make_sqn(seq, seq % 32));
    ASSERT_EQ(sqn(), make_sqn(seq, seq % 32));
    ASSERT_EQ(usim.authenticate(vector.rand, vector.autn).verdict, Verdict::accepted);
  }
}

// core-network.md 3.3: one counter for both; the SIM takes the vectors in any order as long as they
// are among the last 32.
TEST_F(ArpfTest, FiveGAndImsVectorsDoNotRefuseEachOther) {
  std::vector<AuthenticationVector> made;
  for (int round = 0; round < 20; ++round) {
    made.clear();
    for (int i = 0; i < 16; ++i) {
      made.push_back(vector_5g());
      made.push_back(vector_ims());
    }
    for (auto vector = made.rbegin(); vector != made.rend(); ++vector) {
      ASSERT_EQ(usim.authenticate(vector->rand, vector->autn).verdict, Verdict::accepted);
    }
  }
}

TEST_F(ArpfTest, IsimHasACounterOfItsOwn) {
  Usim isim = add_isim();
  set_sqn(make_sqn(100));
  const AuthenticationVector vector = vector_ims(AuthApp::isim);
  EXPECT_EQ(isim.authenticate(vector.rand, vector.autn).verdict, Verdict::accepted);
  EXPECT_EQ(usim.authenticate(vector.rand, vector.autn).verdict, Verdict::mac_failure);
  EXPECT_EQ(sqn(AuthApp::isim), 33U);
  EXPECT_EQ(sqn(AuthApp::usim), make_sqn(100));

  isim.accept_up_to(make_sqn(500));
  const AuthenticationVector refused = vector_ims(AuthApp::isim);
  const Usim::Answer answer = isim.authenticate(refused.rand, refused.autn);
  ASSERT_EQ(answer.verdict, Verdict::synch_failure);
  const AuthenticationVector next =
      vector_ims(AuthApp::isim, ResyncInfo{refused.rand, answer.auts});
  EXPECT_EQ(isim.authenticate(next.rand, next.autn).verdict, Verdict::accepted);
  EXPECT_EQ(sqn(AuthApp::isim), make_sqn(501, 1));
  EXPECT_EQ(sqn(AuthApp::usim), make_sqn(100));
}

TEST_F(ArpfTest, EndOfTheCounter) {
  set_sqn(0xFFFF'FFFF'FFC0);
  EXPECT_TRUE(arpf.vector_5g(kSupi, {}));
  const Result<AuthenticationVector> made = arpf.vector_5g(kSupi, {});
  ASSERT_FALSE(made);
  EXPECT_EQ(made.error().code, Errc::no_resource);
  EXPECT_EQ(sqn(), 0xFFFF'FFFF'FFE1U);
}

// ---- AUTS: the three cases of TS 33.102 V17.0.0 6.3.5 ----

TEST_F(ArpfTest, AutsSetsTheCounterThatIsBehind) {
  usim.accept_up_to(make_sqn(7000, 9));
  const AuthenticationVector vector = vector_5g(refused());
  EXPECT_EQ(usim.sqn_of(vector.rand, vector.autn), make_sqn(7001, 10));
  EXPECT_EQ(sqn(), make_sqn(7001, 10));
  EXPECT_EQ(usim.authenticate(vector.rand, vector.autn).verdict, Verdict::accepted);
}

TEST_F(ArpfTest, AutsSetsTheCounterThatIsTooFarAhead) {
  usim.accept_up_to(make_sqn(100));
  set_sqn(make_sqn(Sqn{1} << 40));
  const AuthenticationVector vector = vector_5g(refused());
  EXPECT_EQ(sqn(), make_sqn(101, 1));
  EXPECT_EQ(usim.authenticate(vector.rand, vector.autn).verdict, Verdict::accepted);
}

// Even the last number of the counter is no dead end.
TEST_F(ArpfTest, AutsSetsTheCounterThatIsAtItsEnd) {
  usim.accept_up_to(make_sqn(100));
  const ResyncInfo auts = [&] {
    set_sqn(0);
    return refused();
  }();
  set_sqn(0xFFFF'FFFF'FFFF);
  const AuthenticationVector vector = vector_5g(auts);
  EXPECT_EQ(sqn(), make_sqn(101, 1));
  EXPECT_EQ(usim.authenticate(vector.rand, vector.autn).verdict, Verdict::accepted);
}

TEST_F(ArpfTest, AutsLeavesACounterInRange) {
  usim.accept_up_to(make_sqn(7000));
  const ResyncInfo auts = refused();
  // The first one that the SIM accepts, and the last one.
  for (const Sqn next_seq : {Sqn{7001}, Sqn{7000} + (Sqn{1} << 28)}) {
    set_sqn(make_sqn(next_seq - 1, 4));
    vector_5g(auts);
    EXPECT_EQ(sqn(), make_sqn(next_seq, 5));
  }
  // Just outside
  for (const Sqn next_seq : {Sqn{7000}, Sqn{7001} + (Sqn{1} << 28)}) {
    set_sqn(make_sqn(next_seq - 1, 4));
    vector_5g(auts);
    EXPECT_EQ(sqn(), make_sqn(7001, 1));
  }
}

// A repeated or delayed AUTS must not bring back numbers that were used.
TEST_F(ArpfTest, OldAutsDoesNotTakeTheCounterBack) {
  usim.accept_up_to(make_sqn(7000));
  const ResyncInfo auts = refused();
  for (Sqn i = 1; i <= 5; ++i) {
    const AuthenticationVector vector = vector_5g(auts);
    EXPECT_EQ(sqn(), make_sqn(7000 + i, i));
    EXPECT_EQ(usim.authenticate(vector.rand, vector.autn).verdict, Verdict::accepted);
  }
}

TEST_F(ArpfTest, WrongAutsLeavesTheCounter) {
  usim.accept_up_to(make_sqn(7000));
  const ResyncInfo good = refused();
  for (size_t octet = 0; octet < good.auts.v.size(); ++octet) {
    SCOPED_TRACE(octet);
    ResyncInfo bad = good;
    bad.auts.v[octet] ^= 0x01;
    set_sqn(make_sqn(3, 3));
    vector_5g(bad);
    EXPECT_EQ(sqn(), make_sqn(4, 4));
  }
  ResyncInfo other_rand = good;
  other_rand.rand.v[0] ^= 0x01;
  set_sqn(make_sqn(3, 3));
  vector_5g(other_rand);
  EXPECT_EQ(sqn(), make_sqn(4, 4));
}

// ---- Failures ----

TEST_F(ArpfTest, NoVectorWithoutAWrittenSqn) {
  for (const Errc fault : {Errc::io_error, Errc::permission_denied, Errc::invalid_argument}) {
    store.write_fault = fault;
    store.writes = 0;
    const Result<AuthenticationVector> made = arpf.vector_5g(kSupi, {});
    ASSERT_FALSE(made);
    EXPECT_EQ(made.error().code, Errc::io_error);
    EXPECT_EQ(store.writes, 1);
    EXPECT_EQ(sqn(), 0U);
  }
}

TEST_F(ArpfTest, UnknownSubscriber) {
  EXPECT_EQ(arpf.vector_5g(testing::kOtherSupi, {}).error().code, Errc::not_found);
  EXPECT_EQ(arpf.vector_ims(kSupi, AuthApp::isim, {}).error().code, Errc::not_found);
  store.before_write = [&] { EXPECT_TRUE(db->remove(kSupi)); };
  EXPECT_EQ(arpf.vector_5g(kSupi, {}).error().code, Errc::not_found);
}

// The AMF would take permission_denied for a wrong SUCI (udm/api.h).
TEST_F(ArpfTest, UnreadableKeysAreAnErrorOfTheDatabase) {
  testing::RawDatabase(directory.files().database)
      .run("UPDATE subscriber SET k_enc = zeroblob(44)");
  ASSERT_EQ(db->aka_record(kSupi, AuthApp::usim).error().code, Errc::permission_denied);
  EXPECT_EQ(arpf.vector_5g(kSupi, {}).error().code, Errc::io_error);
  EXPECT_EQ(store.writes, 0);
}

// ---- gstack-subscriber at work between the read and the write ----

TEST_F(ArpfTest, ReadsAgainAfterAChange) {
  const Vector other = test::vectors("milenage").at(1);
  AkaSecrets secrets;
  ASSERT_TRUE(secrets.k.assign(other["k"]) && secrets.opc.assign(other["opc"]));
  store.before_write = [&] {
    if (store.writes > 1) {
      return;
    }
    EXPECT_TRUE(db->change(
        kSupi, [](SubscriberRecord& subscriber) { subscriber.sqn = make_sqn(900); }, secrets));
  };
  const AuthenticationVector vector = vector_5g();
  EXPECT_EQ(sqn(), make_sqn(901, 1));
  Usim new_usim(other["k"], other["opc"]);
  new_usim.accept_up_to(make_sqn(900));
  EXPECT_EQ(new_usim.authenticate(vector.rand, vector.autn).verdict, Verdict::accepted);
}

TEST_F(ArpfTest, JudgesAutsByTheNewCounter) {
  usim.accept_up_to(make_sqn(7000));
  const ResyncInfo auts = refused();
  store.writes = 0;
  store.before_write = [&] {
    if (store.writes == 1) {
      set_sqn(make_sqn(8000));
    }
  };
  vector_5g(auts);
  EXPECT_EQ(sqn(), make_sqn(8001, 1));
}

TEST_F(ArpfTest, GivesUpIfTheCounterNeverStays) {
  Sqn moving = 0;
  store.before_write = [&] { set_sqn(moving += 32); };
  const Result<AuthenticationVector> made = arpf.vector_5g(kSupi, {});
  ASSERT_FALSE(made);
  // invalid_state would mean another S-CSCF to the callers in IMS.
  EXPECT_EQ(made.error().code, Errc::io_error);
  EXPECT_LE(store.writes, 10);
  EXPECT_EQ(sqn(), moving);
}

}  // namespace
}  // namespace gstack::core::udm
