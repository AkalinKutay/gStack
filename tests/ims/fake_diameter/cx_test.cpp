#include "tests/ims/fake_diameter/control.h"
#include "tests/ims/fake_diameter/node_fixture.h"

namespace gstack::fake_diameter {
namespace {

// Requests as Kamailio sends them, answers with the AVPs of TS 29.229 V17.3.0 6.1.
class Cx : public NodeTest {
 protected:
  Cx() { connect_all(); }

  Message uar(uint32_t type = 0, std::string_view impi = kImpi,
              std::string_view impu = kTemporaryImpu) {
    return reply(kIcscf, icscf_.user_authorization(impi, impu, type));
  }
  Message mar(ByteView resync = {}, std::string_view name = kScscfName) {
    return reply(kScscf, scscf_.multimedia_auth(kImpi, kTemporaryImpu, name, resync));
  }
  Message sar(uint32_t type, std::string_view name = kScscfName) {
    return reply(kScscf, scscf_.server_assignment(kImpi, kTemporaryImpu, name, type));
  }
  Message lir(std::string_view impu) { return reply(kIcscf, icscf_.location_info(impu)); }
};

constexpr std::string_view kUar =
    "01 0000f0 c0 00012c 01000000 00000051 00000052"
    "00000107 40 00001a 'icscf.ims.test;7;1' 0000"
    "00000108 40 000016 'icscf.ims.test' 0000"
    "00000128 40 000010 'ims.test'"
    "0000011b 40 000010 'ims.test'"
    "00000104 40 000020 0000010a 40 00000c 000028af 00000102 40 00000c 01000000"
    "00000115 40 00000c 00000001"
    "00000001 40 000020 '001010000000001@ims.test'"
    "00000259 c0 000026 000028af 'sip:+447700900123@ims.test' 0000"
    "00000258 c0 000014 000028af 'ims.test'";

TEST_F(Cx, FirstRegistrationCarriesNoServerName) {
  EXPECT_EQ(to_hex(reply(kIcscf, wire(kUar))),
            to_hex(wire("01 0000a4 40 00012c 01000000 00000051 00000052"
                        "00000107 40 00001a 'icscf.ims.test;7;1' 0000"
                        "00000104 40 000020 0000010a 40 00000c 000028af"
                        "                   00000102 40 00000c 01000000"
                        "00000115 40 00000c 00000001"
                        "00000108 40 000015 'core.ims.test' 000000"
                        "00000128 40 000010 'ims.test'"
                        "00000129 40 000020 0000010a 40 00000c 000028af"
                        "                   0000012a 40 00000c 000007d1")));
}

TEST_F(Cx, SubsequentRegistrationCarriesTheServerName) {
  mar();
  EXPECT_EQ(to_hex(reply(kIcscf, wire(kUar))),
            to_hex(wire("01 0000c8 40 00012c 01000000 00000051 00000052"
                        "00000107 40 00001a 'icscf.ims.test;7;1' 0000"
                        "00000104 40 000020 0000010a 40 00000c 000028af"
                        "                   00000102 40 00000c 01000000"
                        "00000115 40 00000c 00000001"
                        "00000108 40 000015 'core.ims.test' 000000"
                        "00000128 40 000010 'ims.test'"
                        "00000129 40 000020 0000010a 40 00000c 000028af"
                        "                   0000012a 40 00000c 000007d2"
                        "0000025a c0 000023 000028af 'sip:scscf.ims.test:5062' 00")));
}

// The table of docs/ims.md 6.5 (TS 29.228 V17.1.0 6.1.1.1)
TEST_F(Cx, UserAuthorizationTypes) {
  Message answer = uar(1);
  EXPECT_EQ(experimental_result(answer), 5003U);
  EXPECT_EQ(answer.avps.find(avp::kServerName), nullptr);
  answer = uar(2);
  EXPECT_EQ(result_code(answer), 2001U);
  EXPECT_EQ(answer.avps.find(avp::kServerName), nullptr);

  mar();
  answer = uar(1);
  EXPECT_EQ(result_code(answer), 2001U);
  EXPECT_EQ(answer.avps.text(avp::kServerName), kScscfName);
  answer = uar(2);
  EXPECT_EQ(result_code(answer), 2001U);
  EXPECT_EQ(answer.avps.find(avp::kServerName), nullptr);
}

TEST_F(Cx, UnknownAndMismatchedIdentities) {
  EXPECT_EQ(experimental_result(uar(0, "001010000000009@ims.test")), 5001U);
  EXPECT_EQ(experimental_result(uar(0, kImpi, "sip:nobody@ims.test")), 5001U);
  EXPECT_EQ(experimental_result(uar(0, kImpi, "tel:+447700900124")), 5002U);
}

// RAND, XRES, CK, IK and AK are those of TS 35.208 V17.0.0 set 1. The first SQN is 0x20, so
// SQN xor AK is aa689c648350. MAC-A was computed with the Python package cryptography.
TEST_F(Cx, MultimediaAuthReturnsTheAkaVector) {
  EXPECT_EQ(to_hex(reply(kScscf, wire("01 000138 c0 00012f 01000000 00000061 00000062"
                                      "00000107 40 00001a 'scscf.ims.test;7;1' 0000"
                                      "00000108 40 000016 'scscf.ims.test' 0000"
                                      "00000128 40 000010 'ims.test'"
                                      "0000011b 40 000010 'ims.test'"
                                      "00000104 40 000020 0000010a 40 00000c 000028af"
                                      "                   00000102 40 00000c 01000000"
                                      "00000115 40 00000c 00000001"
                                      "00000259 c0 000026 000028af 'sip:+447700900123@ims.test'"
                                      "  0000"
                                      "00000001 40 000020 '001010000000001@ims.test'"
                                      "0000025f c0 000010 000028af 00000001"
                                      "00000264 c0 000028 000028af"
                                      "  00000260 c0 00001c 000028af 'Digest-AKAv1-MD5'"
                                      "0000025a c0 000023 000028af 'sip:scscf.ims.test:5062' 00"))),
            to_hex(wire("01 000198 40 00012f 01000000 00000061 00000062"
                        "00000107 40 00001a 'scscf.ims.test;7;1' 0000"
                        "00000104 40 000020 0000010a 40 00000c 000028af"
                        "                   00000102 40 00000c 01000000"
                        "00000115 40 00000c 00000001"
                        "00000108 40 000015 'core.ims.test' 000000"
                        "00000128 40 000010 'ims.test'"
                        "0000010c 40 00000c 000007d1"
                        "00000001 40 000020 '001010000000001@ims.test'"
                        "00000259 c0 000026 000028af 'sip:+447700900123@ims.test' 0000"
                        "0000025f c0 000010 000028af 00000001"
                        "00000264 c0 0000b0 000028af"
                        "  00000265 c0 000010 000028af 00000001"
                        "  00000260 c0 00001c 000028af 'Digest-AKAv1-MD5'"
                        "  00000261 c0 00002c 000028af 23553cbe9637a89d218ae64dae47bf35"
                        "                              aa689c648350 0000 2bb2bf2f1faba139"
                        "  00000262 c0 000014 000028af a54211d5e3ba50bf"
                        "  00000271 c0 00001c 000028af b40ba9a3c58b2a05bbf0d987b21bf8cb"
                        "  00000272 c0 00001c 000028af f769bcd751044604127672711c6d3441")));
}

// The UE has SQN ff9bb4d0b607 (milenage_test.cpp). The next vector gets SEQ + 1 with IND 0,
// ff9bb4d0b620, and MAC-A for it from the same Python code as above.
TEST_F(Cx, ResynchronisesTheSqn) {
  mar();
  const Bytes resync = wire("23553cbe9637a89d218ae64dae47bf35 ba853f3c123c cf44e93596e355c6");
  const auto item = mar(resync).avps.group(avp::kSipAuthDataItem);
  ASSERT_TRUE(item);
  EXPECT_EQ(to_hex(item->find(avp::kSipAuthenticate)->data),
            "23553cbe9637a89d218ae64dae47bf35"
            "55f328b43550"
            "0000"
            "213e602b69fe895a");
}

TEST_F(Cx, ForgedAutsDoesNotMoveTheSqn) {
  mar();
  Bytes resync = wire("23553cbe9637a89d218ae64dae47bf35 ba853f3c123c cf44e93596e355c7");
  EXPECT_EQ(result_code(mar(resync)), 2001U);
  EXPECT_EQ(node_.hss().subscribers()[0].sqn, 0x40U);
  resync.pop_back();
  EXPECT_EQ(result_code(mar(resync)), 5014U);
}

// TS 33.102 V17.0.0 6.3.5: SQN_HE is only reset if the UE would not accept the next vector. The
// UE has SQN 000000000001: Conc(SQN_MS) is f5* 451e8beca43b xor 1, MAC-S from the Python code
// above.
TEST_F(Cx, AutsOfAUeThatIsBehindDoesNotMoveTheSqnBack) {
  mar();
  mar();
  const Bytes resync = wire("23553cbe9637a89d218ae64dae47bf35 451e8beca43a 21de542dbdfb7453");
  EXPECT_EQ(sqn_from_auts(set_1_keys(), set_1_rand(), ByteView(resync).subspan(16)), 1U);
  EXPECT_EQ(result_code(mar(resync)), 2001U);
  EXPECT_EQ(node_.hss().subscribers()[0].sqn, 0x60U);
}

// TS 29.228 V17.1.0 6.3.1, step 4
TEST_F(Cx, OnlyTheAssignedServerReportsASynchronisationFailure) {
  const Bytes resync = wire("23553cbe9637a89d218ae64dae47bf35 ba853f3c123c cf44e93596e355c6");
  EXPECT_EQ(result_code(mar(resync)), 5012U);
  mar();
  EXPECT_EQ(result_code(mar(resync, "sip:other.ims.test:5062")), 5012U);
  EXPECT_EQ(node_.hss().subscribers()[0].sqn, 0x20U);
}

TEST(Hss, DrawsAnotherRandForEveryVector) {
  Hss hss(two_subscribers());
  CscfRequests scscf("scscf.ims.test", "ims.test", kCxApplication);
  std::vector<Bytes> rands;
  for (int i = 0; i < 3; ++i) {
    const Answer answer =
        hss.multimedia_auth(scscf.multimedia_auth(kImpi, kTemporaryImpu, kScscfName).avps);
    const auto item = answer.avps.group(avp::kSipAuthDataItem);
    ASSERT_TRUE(item);
    const Bytes& challenge = item->find(avp::kSipAuthenticate)->data;
    ASSERT_EQ(challenge.size(), 32U);
    rands.emplace_back(challenge.begin(), challenge.begin() + 16);
  }
  EXPECT_NE(rands[0], Bytes(16));
  EXPECT_NE(rands[0], rands[1]);
  EXPECT_NE(rands[1], rands[2]);
}

// SQN has 48 bits: TS 33.102 V17.0.0 6.3.2.
TEST(Hss, WrapsTheSqn) {
  std::vector<Subscriber> subscribers = two_subscribers();
  subscribers[0].sqn = 0xffffffffffe0U;
  Hss hss(std::move(subscribers), set_1_rand);
  CscfRequests scscf("scscf.ims.test", "ims.test", kCxApplication);
  hss.multimedia_auth(scscf.multimedia_auth(kImpi, kTemporaryImpu, kScscfName).avps);
  EXPECT_EQ(hss.subscribers()[0].sqn, 0U);
}

TEST_F(Cx, OnlyAkaIsSupported) {
  Message request = scscf_.multimedia_auth(kImpi, kTemporaryImpu, kScscfName);
  Message changed = request;
  changed.avps = {};
  for (const Avp& avp : request.avps) {
    if (avp.is(avp::kSipAuthDataItem)) {
      changed.avps.add(avp::kSipAuthDataItem,
                       AvpList().add(avp::kSipAuthenticationScheme, "SIP Digest"));
    } else {
      changed.avps.add(avp);
    }
  }
  EXPECT_EQ(experimental_result(reply(kScscf, changed)), 5006U);
  EXPECT_EQ(experimental_result(uar()), 2001U);  // no S-CSCF was assigned
}

TEST_F(Cx, ServerAssignmentReturnsTheProfile) {
  mar();
  EXPECT_EQ(to_hex(reply(kScscf, wire("01 000120 c0 00012d 01000000 00000071 00000072"
                                      "00000107 40 00001a 'scscf.ims.test;7;2' 0000"
                                      "00000108 40 000016 'scscf.ims.test' 0000"
                                      "00000128 40 000010 'ims.test'"
                                      "0000011b 40 000010 'ims.test'"
                                      "00000104 40 000020 0000010a 40 00000c 000028af"
                                      "                   00000102 40 00000c 01000000"
                                      "00000115 40 00000c 00000001"
                                      "00000259 c0 000026 000028af 'sip:+447700900123@ims.test'"
                                      "  0000"
                                      "0000025a c0 000023 000028af 'sip:scscf.ims.test:5062' 00"
                                      "00000001 40 000020 '001010000000001@ims.test'"
                                      "00000266 c0 000010 000028af 00000001"
                                      "00000270 c0 000010 000028af 00000000"))),
            to_hex(wire("01 000298 40 00012d 01000000 00000071 00000072"
                        "00000107 40 00001a 'scscf.ims.test;7;2' 0000"
                        "00000104 40 000020 0000010a 40 00000c 000028af"
                        "                   00000102 40 00000c 01000000"
                        "00000115 40 00000c 00000001"
                        "00000108 40 000015 'core.ims.test' 000000"
                        "00000128 40 000010 'ims.test'"
                        "0000010c 40 00000c 000007d1"
                        "0000025e c0 000206 000028af"
                        "'<?xml version=\"1.0\" encoding=\"UTF-8\"?><IMSSubscription>'"
                        "'<PrivateID>001010000000001@ims.test</PrivateID><ServiceProfile>'"
                        "'<PublicIdentity><BarringIndication>0</BarringIndication>'"
                        "'<Identity>sip:+447700900123@ims.test</Identity></PublicIdentity>'"
                        "'<PublicIdentity><BarringIndication>0</BarringIndication>'"
                        "'<Identity>tel:+447700900123</Identity></PublicIdentity>'"
                        "'<PublicIdentity><BarringIndication>1</BarringIndication>'"
                        "'<Identity>sip:001010000000001@ims.test</Identity></PublicIdentity>'"
                        "'</ServiceProfile></IMSSubscription>' 0000")));
}

TEST(UserProfile, EscapesXml) {
  Subscriber subscriber;
  subscriber.private_identity = "a&b<c>";
  EXPECT_NE(user_profile(subscriber).find("<PrivateID>a&amp;b&lt;c&gt;</PrivateID>"),
            std::string::npos);
}

TEST_F(Cx, RegistrationAnotherServerHolds) {
  mar();
  const Message answer = sar(1, "sip:other.ims.test:5062");
  EXPECT_EQ(experimental_result(answer), 5005U);
  EXPECT_EQ(answer.avps.text(avp::kServerName), kScscfName);
  EXPECT_EQ(answer.avps.find(avp::kUserData), nullptr);
}

// docs/ims.md 2.6: types 1 and 2 are accepted whatever the state is.
TEST_F(Cx, ReRegistrationWithoutRegistration) {
  EXPECT_EQ(result_code(sar(2)), 2001U);
  EXPECT_EQ(result_code(lir(kSipImpu)), 2001U);
}

TEST_F(Cx, DeregistrationForgetsTheServer) {
  for (const uint32_t type : {4U, 5U, 8U, 11U}) {
    register_subscriber();
    EXPECT_EQ(result_code(lir(kTelImpu)), 2001U);
    const Message answer = sar(type);
    EXPECT_EQ(result_code(answer), 2001U) << type;
    EXPECT_EQ(answer.avps.find(avp::kUserData), nullptr);
    EXPECT_EQ(experimental_result(lir(kTelImpu)), 5003U);
    EXPECT_EQ(experimental_result(uar()), 2001U);
  }
  for (const uint32_t type : {6U, 7U}) {
    register_subscriber();
    EXPECT_EQ(experimental_result(sar(type)), 2004U) << type;
    EXPECT_EQ(experimental_result(uar()), 2001U);
  }
}

TEST_F(Cx, FailedAuthenticationKeepsAnExistingRegistration) {
  for (const uint32_t type : {9U, 10U}) {
    mar();
    EXPECT_EQ(result_code(sar(type)), 2001U);
    EXPECT_EQ(experimental_result(uar()), 2001U);  // no S-CSCF assigned
    register_subscriber();
    EXPECT_EQ(result_code(sar(type)), 2001U);
    const Message answer = lir(kTelImpu);
    EXPECT_EQ(result_code(answer), 2001U);
    EXPECT_EQ(answer.avps.text(avp::kServerName), kScscfName);
    sar(5);
  }
}

// TS 29.228 V17.1.0 6.1.4.1, step 3: an S-CSCF serves a user who is not registered.
TEST_F(Cx, LocationOfAnUnregisteredUserWithAServer) {
  EXPECT_EQ(result_code(sar(3)), 2001U);
  const Message answer = lir(kTelImpu);
  EXPECT_EQ(result_code(answer), 2001U);
  EXPECT_EQ(answer.avps.text(avp::kServerName), kScscfName);
  EXPECT_FALSE(node_.deregister(kImpi, 0, ""));
  EXPECT_EQ(result_code(sar(10)), 2001U);
  EXPECT_EQ(result_code(lir(kTelImpu)), 2001U);
}

// TS 29.228 V17.1.0 Table 6.1.2.1 and 6.1.2.1, step 3
TEST_F(Cx, IdentitiesOfAServerAssignment) {
  const auto assign = [this](uint32_t type, bool user_name,
                             const std::vector<std::string_view>& identities) {
    Message request = scscf_.server_assignment(kImpi, kTemporaryImpu, kScscfName, type);
    AvpList avps;
    for (const Avp& avp : request.avps) {
      if (avp.is(avp::kPublicIdentity) || (avp.is(avp::kUserName) && !user_name)) continue;
      avps.add(avp);
    }
    for (const std::string_view identity : identities) avps.add(avp::kPublicIdentity, identity);
    request.avps = avps;
    return reply(kScscf, request);
  };
  const auto failed_avp = [](const Message& answer) {
    return answer.avps.group(avp::kFailedAvp).value_or(AvpList());
  };

  Message answer = assign(1, true, {kTemporaryImpu, kTelImpu, kSipImpu});
  EXPECT_EQ(result_code(answer), 5009U);
  EXPECT_EQ(answer.avps.find(avp::kUserData), nullptr);
  EXPECT_EQ(failed_avp(answer).text(avp::kPublicIdentity), kTelImpu);
  EXPECT_EQ(result_code(assign(3, true, {kTemporaryImpu, kTelImpu})), 5009U);
  answer = assign(1, true, {});
  EXPECT_EQ(result_code(answer), 5005U);
  EXPECT_NE(failed_avp(answer).find(avp::kPublicIdentity), nullptr);
  answer = assign(1, false, {kTemporaryImpu});
  EXPECT_EQ(result_code(answer), 5005U);
  EXPECT_NE(failed_avp(answer).find(avp::kUserName), nullptr);
  EXPECT_EQ(result_code(assign(3, false, {kTemporaryImpu})), 2001U);

  register_subscriber();
  EXPECT_EQ(experimental_result(assign(5, true, {kTelImpu, "tel:+447700900124"})), 5002U);
  EXPECT_EQ(experimental_result(assign(5, true, {kTelImpu, "tel:+447700900199"})), 5001U);
  EXPECT_EQ(result_code(lir(kTelImpu)), 2001U);
  EXPECT_EQ(result_code(assign(5, true, {kTelImpu, kSipImpu})), 2001U);
  EXPECT_EQ(experimental_result(lir(kTelImpu)), 5003U);
  register_subscriber();
  EXPECT_EQ(result_code(assign(5, true, {})), 2001U);
  EXPECT_EQ(experimental_result(lir(kTelImpu)), 5003U);
  register_subscriber();
  EXPECT_EQ(result_code(assign(5, false, {kTelImpu})), 2001U);
  EXPECT_EQ(experimental_result(lir(kTelImpu)), 5003U);
  EXPECT_EQ(result_code(assign(5, false, {})), 5005U);
  for (const uint32_t type : {4U, 5U, 8U, 11U}) {
    EXPECT_EQ(result_code(assign(type, true, {kTelImpu, kSipImpu})), 2001U) << type;
  }
  for (const uint32_t type : {6U, 7U}) {
    EXPECT_EQ(experimental_result(assign(type, true, {kTelImpu, kSipImpu})), 2004U) << type;
  }
}

TEST_F(Cx, OtherAssignmentTypes) {
  EXPECT_EQ(result_code(sar(0)), 5012U);   // no S-CSCF assigned
  EXPECT_EQ(result_code(sar(12)), 5004U);  // SWx only
  EXPECT_EQ(result_code(sar(3)), 2001U);
  const Message answer = sar(0);
  EXPECT_EQ(result_code(answer), 2001U);
  EXPECT_NE(answer.avps.find(avp::kUserData), nullptr);
}

TEST_F(Cx, LocationInfoReturnsTheServer) {
  register_subscriber();
  const Bytes request = wire(
      "01 0000b4 c0 00012e 01000000 00000081 00000082"
      "00000107 40 00001a 'icscf.ims.test;7;1' 0000"
      "00000108 40 000016 'icscf.ims.test' 0000"
      "00000128 40 000010 'ims.test'"
      "0000011b 40 000010 'ims.test'"
      "00000104 40 000020 0000010a 40 00000c 000028af 00000102 40 00000c 01000000"
      "00000115 40 00000c 00000001"
      "00000259 c0 00001d 000028af 'tel:+447700900123' 000000");
  EXPECT_EQ(to_hex(reply(kIcscf, request)),
            to_hex(wire("01 0000b4 40 00012e 01000000 00000081 00000082"
                        "00000107 40 00001a 'icscf.ims.test;7;1' 0000"
                        "00000104 40 000020 0000010a 40 00000c 000028af"
                        "                   00000102 40 00000c 01000000"
                        "00000115 40 00000c 00000001"
                        "00000108 40 000015 'core.ims.test' 000000"
                        "00000128 40 000010 'ims.test'"
                        "0000010c 40 00000c 000007d1"
                        "0000025a c0 000023 000028af 'sip:scscf.ims.test:5062' 00")));
}

TEST_F(Cx, LocationOfUsersWhoCannotBeReached) {
  EXPECT_EQ(experimental_result(lir("tel:+447700900199")), 5001U);
  EXPECT_EQ(experimental_result(lir(kTelImpu)), 5003U);
  mar();  // authentication is pending, not registered
  EXPECT_EQ(experimental_result(lir(kTelImpu)), 5003U);
  register_subscriber();
  EXPECT_EQ(result_code(lir("sip:+447700900123@ims.test;user=phone")), 2001U);
}

TEST_F(Cx, MissingAvpsAreNamed) {
  Message request = icscf_.user_authorization(kImpi, kTemporaryImpu);
  AvpList without;
  for (const Avp& avp : request.avps) {
    if (!avp.is(avp::kUserName)) without.add(avp);
  }
  request.avps = without;
  const Message answer = reply(kIcscf, request);
  EXPECT_EQ(result_code(answer), 5005U);
  const auto failed = answer.avps.group(avp::kFailedAvp);
  ASSERT_TRUE(failed);
  EXPECT_NE(failed->find(avp::kUserName), nullptr);
}

// TS 29.229 V17.3.0 6.1.9 and 6.3.16: every public identity, reason PERMANENT_TERMINATION.
TEST_F(Cx, RegistrationTermination) {
  register_subscriber();
  EXPECT_EQ(run_command(node_, "rtr 001010000000001@ims.test 0 session lost"), R"({"ok":true})");
  EXPECT_EQ(to_hex(last_sent(kScscf)),
            to_hex(wire("01 000170 c0 000130 01000000 00000001 00000001"
                        "00000107 40 000019 'core.ims.test;1;1' 000000"
                        "00000104 40 000020 0000010a 40 00000c 000028af"
                        "                   00000102 40 00000c 01000000"
                        "00000115 40 00000c 00000001"
                        "00000108 40 000015 'core.ims.test' 000000"
                        "00000128 40 000010 'ims.test'"
                        "0000011b 40 000010 'ims.test'"
                        "00000125 40 000016 'scscf.ims.test' 0000"
                        "00000001 40 000020 '001010000000001@ims.test'"
                        "00000259 c0 000026 000028af 'sip:+447700900123@ims.test' 0000"
                        "00000259 c0 00001d 000028af 'tel:+447700900123' 000000"
                        "00000259 c0 000028 000028af 'sip:001010000000001@ims.test'"
                        "00000267 c0 000034 000028af"
                        "  00000268 c0 000010 000028af 00000000"
                        "  00000269 c0 000018 000028af 'session lost'")));
  EXPECT_EQ(experimental_result(uar()), 2001U);

  // RTA of the S-CSCF
  events_.clear();
  const size_t sent = sent_[kScscf].size();
  node_.on_message(kScscf,
                   wire("01 000090 40 000130 01000000 00000001 00000001"
                        "00000107 40 000019 'core.ims.test;1;1' 000000"
                        "00000108 40 000016 'scscf.ims.test' 0000"
                        "00000128 40 000010 'ims.test'"
                        "00000104 40 000020 0000010a 40 00000c 000028af"
                        "                   00000102 40 00000c 01000000"
                        "00000115 40 00000c 00000001"
                        "0000010c 40 00000c 000007d1"),
                   now_);
  EXPECT_EQ(sent_[kScscf].size(), sent);
  ASSERT_EQ(events_.size(), 1U);
  EXPECT_NE(events_[0].find(R"("event":"received","peer":"scscf.ims.test","command":"RTA")"),
            std::string::npos);
}

// RFC 6733 8.8: a Session-Id is never used again, not even after a restart.
TEST_F(Cx, EveryTerminationHasItsOwnSession) {
  Node::Config config{.realm = "ims.test", .origin_host = "core.ims.test"};
  config.first_identifier = 77;
  Node restarted(config, Hss(two_subscribers(), set_1_rand), *this, log_);
  restarted.on_connect(kScscf, now_);
  restarted.on_message(kScscf, encode(scscf_.capabilities_exchange()), now_);
  for (const std::string_view session : {"core.ims.test;77;1", "core.ims.test;77;2"}) {
    const Message request = scscf_.server_assignment(kImpi, kTemporaryImpu, kScscfName, 1);
    restarted.on_message(kScscf, encode(request), now_);
    ASSERT_TRUE(restarted.deregister(kImpi, 0, ""));
    EXPECT_EQ(decode(last_sent(kScscf)).value().avps.text(avp::kSessionId), session);
  }
}

TEST_F(Cx, RegistrationTerminationNeedsARegistrationAndAConnection) {
  EXPECT_FALSE(node_.deregister(kImpi, 0, ""));
  register_subscriber();
  EXPECT_FALSE(node_.deregister("001010000000009@ims.test", 0, ""));
  node_.on_disconnect(kScscf, "test");
  EXPECT_FALSE(node_.deregister(kImpi, 0, ""));
  EXPECT_EQ(node_.hss().subscribers()[0].state, Subscriber::State::registered);
}

TEST_F(Cx, ForcedErrorsHaveNoSideEffects) {
  EXPECT_EQ(run_command(node_, "answer MAR experimental 5006"), R"({"ok":true})");
  EXPECT_EQ(experimental_result(mar()), 5006U);
  EXPECT_EQ(experimental_result(uar()), 2001U);
  EXPECT_EQ(run_command(node_, "answer MAR result 5012"), R"({"ok":true})");
  EXPECT_EQ(result_code(mar()), 5012U);
  EXPECT_EQ(run_command(node_, "answer MAR normal"), R"({"ok":true})");
  EXPECT_EQ(result_code(mar()), 2001U);
}

}  // namespace
}  // namespace gstack::fake_diameter
