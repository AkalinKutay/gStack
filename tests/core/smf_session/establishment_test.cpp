// The answers of core-network.md 2.6 and what the other modules get for a new session.

#include <gtest/gtest.h>

#include <chrono>
#include <string>
#include <vector>

#include "tests/core/smf_session/support.h"

namespace gstack::core::smf::test {
namespace {

using std::chrono::seconds;
using enum nas::SmCause;

class EstablishmentTest : public SmfTest {
 protected:
  explicit EstablishmentTest(SmfConfig config = default_config()) : SmfTest(std::move(config)) {}

  // The REJECT; nothing may be left of the attempt.
  nas::EstablishmentReject rejected(const Request& request) {
    const CreateSmResponse response = create(request);
    EXPECT_FALSE(response.ref);
    EXPECT_FALSE(response.response.n2);
    EXPECT_FALSE(response.response.released);
    EXPECT_TRUE(smf_.sessions().empty());
    EXPECT_EQ(upf_.session_count(), 0U);
    EXPECT_FALSE(pcf_.established(request.key));
    const auto reject = expect_message<nas::EstablishmentReject>(response.response.n1);
    EXPECT_EQ(reject.header, (nas::SmHeader{request.key.pdu_session_id, kPti}));
    return reject;
  }
  // The ACCEPT of a session; it is released again.
  nas::EstablishmentAccept accepted(const Request& request) {
    accept_ = create(request);
    EXPECT_TRUE(accept_.ref);
    if (accept_.ref) {
      smf_.release_sm_context(*accept_.ref, SmReleaseCause::ue_deregistered);
    }
    return expect_message<nas::EstablishmentAccept>(accept_.response.n1);
  }
  static Request with_type(PduSessionType type) {
    Request request;
    request.message.session_type = type;
    return request;
  }
  // `contents` is the Extended PCO without its first octet, 0x80.
  std::string pco_answer(const PduSessionKey& key, const std::string& contents) {
    const Bytes pco = from_hex("80" + contents);
    Request request;
    request.key = key;
    request.message.pco = nas::Pco{BytesView(pco)};
    const nas::EstablishmentAccept accept = accepted(request);
    return accept.pco ? to_hex(accept.pco->contents) : "";
  }

  CreateSmResponse accept_;  // the decoded messages are views of it
};

// ---- Messages by hand: TS 24.501 V17.18.1 tables 8.3.1.1.1 and 8.3.2.1.1 ----

TEST_F(EstablishmentTest, AcceptByteByByte) {
  // Integrity at the full rate, IPv4v6, SSC mode 1, 64 packet filters, always-on, and the
  // containers of a phone: DNS, MTU, P-CSCF, IMS signalling, P-CSCF re-selection, DNS IPv6.
  const Bytes request = from_hex(
      "2e 02 07 c1 ff ff  93  a1  55 08 00  b1"
      "7b 00 13 80 000d00 001000 000c00 000200 001200 000300");
  const CreateSmResponse created =
      smf_.create_sm_context({kIms, {}, "ims", RequestType::initial, request});
  ASSERT_TRUE(created.ref);
  EXPECT_EQ(to_hex(*created.response.n1),
            to_hex(from_hex("2e 02 07 c2  11"
                            // One rule: create, default, one filter: both directions, match-all;
                            // precedence 255, QFI 5
                            "00 09  01 00 06 31 31 01 01 ff 05"
                            "06  01 0f a0  01 0f a0"  // 4000 kbit/s
                            "59 32"                   // only IPv4 is allowed
                            "29 05 01 0a 2e 00 02"
                            "22 01 01"
                            "80"                           // always-on: not allowed
                            "79 00 06  05 20 41 01 01 05"  // QFI 5: create, 5QI 5
                            "7b 00 1b 80  000d 04 08080808  000d 04 08080404"
                            "000c 04 0a2e0001  0010 02 05dc"
                            "25 04 03 69 6d 73")));
  const Session& s = session(*created.ref);
  EXPECT_EQ(s.max_packet_filters, 64);
  EXPECT_TRUE(s.ims && s.ims_signalling && s.pcscf_requested && s.pcscf_reselection);
}

TEST_F(EstablishmentTest, AcceptOfAPlainRequest) {
  const Bytes request = from_hex("2e 01 fe c1 00 00");
  const CreateSmResponse created =
      smf_.create_sm_context({kInternet, {}, "", RequestType::initial, request});
  ASSERT_TRUE(created.ref);
  EXPECT_EQ(to_hex(*created.response.n1),
            to_hex(from_hex("2e 01 fe c2  11"
                            "00 09  01 00 06 31 31 01 01 ff 01"
                            "06  03 f4 24  03 f4 24"  // 1 Gbit/s = 62 500 x 16 kbit/s
                            "29 05 01 0a 2d 00 02"
                            "22 01 01"
                            "79 00 06  01 20 41 01 01 09"
                            "25 09 08 69 6e 74 65 72 6e 65 74")));
  const Session& s = session(*created.ref);
  EXPECT_EQ(s.max_packet_filters, 16);  // 6.4.1.3
  EXPECT_FALSE(s.ims || s.ims_signalling || s.pcscf_requested || s.pcscf_reselection);
}

// ---- The table of core-network.md 2.6 ----

TEST_F(EstablishmentTest, Ipv4IsAccepted) {
  EXPECT_FALSE(accepted(with_type(PduSessionType::ipv4)).cause);
}
TEST_F(EstablishmentTest, Ipv4v6GetsIpv4) {
  const nas::EstablishmentAccept accept = accepted(with_type(PduSessionType::ipv4v6));
  EXPECT_EQ(accept.cause, ipv4_only_allowed);
  EXPECT_EQ(accept.session_type, PduSessionType::ipv4);
}
TEST_F(EstablishmentTest, Ipv6IsRejected) {
  const nas::EstablishmentReject reject = rejected(with_type(PduSessionType::ipv6));
  EXPECT_EQ(reject.cause, ipv4_only_allowed);
  EXPECT_FALSE(reject.back_off_timer);
}
TEST_F(EstablishmentTest, OtherTypesAreRejected) {
  for (const PduSessionType type : {PduSessionType::ethernet, PduSessionType::unstructured}) {
    const nas::EstablishmentReject reject = rejected(with_type(type));
    EXPECT_EQ(reject.cause, unknown_pdu_session_type);
    EXPECT_FALSE(reject.back_off_timer);
  }
}
TEST_F(EstablishmentTest, OnlySscMode1IsAllowed) {
  for (const nas::SscMode mode : {nas::SscMode::mode2, nas::SscMode::mode3}) {
    Request request;
    request.message.ssc_mode = mode;
    const nas::EstablishmentReject reject = rejected(request);
    EXPECT_EQ(reject.cause, ssc_mode_not_supported);
    EXPECT_EQ(reject.allowed_ssc_modes, (nas::AllowedSscModes{true, false, false}));
    EXPECT_FALSE(reject.back_off_timer);
  }
}
TEST_F(EstablishmentTest, AnUnknownDnnIsRejected) {
  Request request;
  request.dnn = "corporate";
  const nas::EstablishmentReject reject = rejected(request);
  EXPECT_EQ(reject.cause, missing_or_unknown_dnn);
  EXPECT_EQ(reject.back_off_timer->duration(), seconds(30));
  EXPECT_EQ(udm_.sm_data_calls.back().dnn, "corporate");
}
TEST_F(EstablishmentTest, ADnnOfAnotherSliceIsRejected) {
  Request request;
  request.dnn = "internet";
  request.snssai = {1, 0x10};
  const nas::EstablishmentReject reject = rejected(request);
  EXPECT_EQ(reject.cause, missing_or_unknown_dnn_in_slice);
  EXPECT_EQ(reject.back_off_timer->duration(), seconds(30));
}
TEST_F(EstablishmentTest, AlwaysOnIsAnsweredOnlyIfRequested) {
  Request request;
  EXPECT_FALSE(accepted(request).always_on);
  request.message.always_on = nas::AlwaysOnRequest::not_requested;
  EXPECT_FALSE(accepted(request).always_on);
  request.message.always_on = nas::AlwaysOnRequest::requested;
  EXPECT_EQ(accepted(request).always_on, nas::AlwaysOnIndication::not_allowed);
}

class SmallPoolTest : public EstablishmentTest {
 protected:
  static SmfConfig config() {
    SmfConfig config = default_config();
    config.dnns[0].pool.prefix_length = 30;  // one address besides that of the TUN device
    return config;
  }
  SmallPoolTest() : EstablishmentTest(config()) {}
};
TEST_F(SmallPoolTest, AnEmptyPoolRejects) {
  const SmContextRef ref = open();
  const PduSessionKey other{kSupi, 3};
  Request request;
  request.key = other;
  const CreateSmResponse response = create(request);
  EXPECT_FALSE(response.ref);
  const auto reject = expect_message<nas::EstablishmentReject>(response.response.n1);
  EXPECT_EQ(reject.cause, insufficient_resources);
  EXPECT_EQ(reject.back_off_timer->duration(), seconds(60));
  // The address is free as soon as the release starts (TS 23.502 V17.15.0 4.3.4.2 step 2).
  uplink(ref, release_request());
  EXPECT_TRUE(create(request).ref);
}

TEST_F(SmallPoolTest, AFailedAttemptGivesTheAddressBack) {
  upf_.establish_faults.fail(Errc::no_resource);
  EXPECT_EQ(rejected({}).cause, insufficient_resources);
  accepted({});
}

TEST_F(EstablishmentTest, TheDefaultDnnIsThatOfTheSubscriber) {
  EXPECT_EQ(accepted({}).dnn->name.view(), "internet");
  EXPECT_EQ(udm_.sm_data_calls.back().dnn, "");
}

// ---- Extended PCO: TS 24.008 V17.9.0 table 10.5.154 ----

TEST_F(EstablishmentTest, EveryContainerOnItsOwn) {
  EXPECT_EQ(pco_answer(kInternet, "000d00"), "80000d0408080808000d0408080404");
  EXPECT_EQ(pco_answer(kInternet, "001000"), "8000100205dc");
  EXPECT_EQ(pco_answer(kIms, "000c00"), "80000c040a2e0001");
  EXPECT_EQ(pco_answer(kIms, "000100"), "80000c040a2e0001");  // IPv6 is asked, 6.4.1.3
  EXPECT_EQ(pco_answer(kIms, "000c00000100"), "80000c040a2e0001");
  EXPECT_EQ(pco_answer(kInternet, "000c00000100"), "");  // no IMS DNN
  EXPECT_EQ(pco_answer(kIms, "000200"), "");
  EXPECT_EQ(pco_answer(kIms, "001200"), "");
  EXPECT_EQ(pco_answer(kIms, "000300"), "");
  EXPECT_EQ(pco_answer(kInternet, "802110010000108106000000008306000000000ab100"), "");  // IPCP
  EXPECT_EQ(pco_answer(kInternet, ""), "");
}

// ---- Other refusals ----

TEST_F(EstablishmentTest, AnExistingSessionCannotBeMoved) {
  Request request;
  request.type = RequestType::existing;
  const nas::EstablishmentReject reject = rejected(request);  // 6.4.1.7 d, 8.3.3.2
  EXPECT_EQ(reject.cause, pdu_session_does_not_exist);
  EXPECT_FALSE(reject.back_off_timer);
}
TEST_F(EstablishmentTest, AFailedDatabaseIsNoUnknownDnn) {
  udm_.sm_data_faults.fail(Errc::io_error);
  const nas::EstablishmentReject reject = rejected({});
  EXPECT_EQ(reject.cause, network_failure);
  EXPECT_EQ(reject.back_off_timer->duration(), seconds(30));
}
TEST_F(EstablishmentTest, TheUserPlaneRefuses) {
  // 6.4.1.4.1: resource unavailability in the UPF
  upf_.establish_faults.fail(Errc::no_resource);
  EXPECT_EQ(rejected({}).cause, insufficient_resources);
  upf_.establish_faults.fail(Errc::internal);
  EXPECT_EQ(rejected({}).cause, network_failure);
  // The two addresses are back in the pool, at its end.
  EXPECT_EQ(accepted({}).pdu_address->ipv4.addr, kInternetNet.addr + 4);
}
TEST_F(EstablishmentTest, RequiredIntegrityNeedsAUeThatHasIt) {
  udm_.find(kSupi)->sessions[0].data.integrity = UpSecurityPolicy::required;
  Request request;
  request.message.integrity_rates = {nas::UpIntegrityRate::full, nas::UpIntegrityRate::none};
  const nas::EstablishmentReject reject = rejected(request);
  EXPECT_EQ(reject.cause, up_integrity_rate_too_low);
  EXPECT_EQ(reject.back_off_timer->duration(), seconds(30));
  request.message.integrity_rates = {nas::UpIntegrityRate::none, nas::UpIntegrityRate::full};
  EXPECT_EQ(rejected(request).cause, up_integrity_rate_too_low);
  request.message.integrity_rates = {nas::UpIntegrityRate::kbps_64, nas::UpIntegrityRate::full};
  accepted(request);
}

class NoImsTest : public EstablishmentTest {
 protected:
  static SmfConfig config() {
    SmfConfig config = default_config();
    config.ims_enabled = false;
    return config;
  }
  NoImsTest() : EstablishmentTest(config()) {}
};
TEST_F(NoImsTest, WithoutImsItsDnnIsUnknown) {
  Request request;
  request.key = kIms;
  EXPECT_EQ(rejected(request).cause, missing_or_unknown_dnn);
  accepted({});
}
TEST_F(EstablishmentTest, ASubscribedDnnMustBeConfigured) {
  auto& row = udm_.find(kSupi)->sessions[0];
  row.data.dnn = "corporate";
  EXPECT_EQ(rejected({}).cause, missing_or_unknown_dnn);
  row.data.dnn = "InterNet";  // TS 23.003 V17.11.0 9.1: the case does not matter
  EXPECT_EQ(accepted({}).dnn->name.view(), "internet");
  row.snssai = {2, 5};
  Request request;
  request.snssai = {2, 5};
  EXPECT_EQ(rejected(request).cause, missing_or_unknown_dnn_in_slice);
}

// ---- Clause 7: no correct request ----

TEST_F(EstablishmentTest, MalformedRequests) {
  const auto answer = [&](const char* hex) {
    const Bytes n1 = from_hex(hex);
    const CreateSmResponse out =
        smf_.create_sm_context({kInternet, {}, "", RequestType::initial, n1});
    EXPECT_FALSE(out.ref || out.response.n2 || out.response.released);
    return out.response.n1 ? to_hex(*out.response.n1) : "";
  };
  EXPECT_EQ(answer(""), "");
  EXPECT_EQ(answer("2e0107"), "");
  EXPECT_EQ(answer("7e0041"), "");                  // 5GMM
  EXPECT_EQ(answer("2e0107c1ff"), "2e0107c360");    // #96, 7.5.3 a
  EXPECT_EQ(answer("2e0100c1ffff"), "2e0100d651");  // PTI 0: STATUS #81, 7.3.1 c
  EXPECT_EQ(answer("2e01ffc1ffff"), "");            // PTI 255
  EXPECT_EQ(answer("2e0207c1ffff"), "");            // the identity of another session, 7.3.2 d
  EXPECT_EQ(answer("2e0007c1ffff"), "");
  EXPECT_EQ(answer("2e0107d1"), "2e0107d22b");  // no session to release: #43, 6.4.3.6 a
  EXPECT_EQ(answer("2e0107c9"), "2e0107ca2b");  // 6.4.2.6 b
  EXPECT_EQ(answer("2e0007d1"), "2e0007d22b");  // identity 0 and 16: 7.3.2 a and b
  EXPECT_EQ(answer("2e1007c9"), "2e1007ca2b");
  EXPECT_EQ(answer("2e0107d4"), "");
  EXPECT_EQ(answer("2e0107d62b"), "");
  EXPECT_EQ(answer("2e0107c2"), "2e0107d661");  // a downlink message: #97, 7.4
  EXPECT_TRUE(udm_.sm_data_calls.empty());
}

TEST_F(EstablishmentTest, AMalformedRequestDoesNotEndTheSession) {
  const SmContextRef ref = open();
  const Bytes n1 = from_hex("2e0107c1ff");
  smf_.create_sm_context({kInternet, {}, "", RequestType::initial, n1});
  EXPECT_EQ(state(ref), SmState::active);
}

// ---- N2 and user plane ----

TEST_F(EstablishmentTest, SetupRequestAndRules) {
  auto& data = udm_.find(kSupi)->sessions[1].data;
  data.session_ambr = {5'000'000, 3'000'000};
  Request request;
  request.key = kIms;
  request.message.integrity_rates = {nas::UpIntegrityRate::kbps_64, nas::UpIntegrityRate::full};
  const CreateSmResponse created = create(request);
  ASSERT_TRUE(created.ref);
  const SessionRules& up = rules(*created.ref);

  ASSERT_TRUE(created.response.n2);
  const auto& setup = std::get<N2SetupRequest>(*created.response.n2);
  EXPECT_EQ(setup.ul.teid, upf_.cn_tunnel(session(*created.ref).up_id).teid);
  EXPECT_EQ(setup.ul.address, upf_.cn_tunnel(session(*created.ref).up_id).address);
  EXPECT_EQ(setup.snssai, SNssai{});
  EXPECT_EQ(setup.type, PduSessionType::ipv4);
  EXPECT_EQ(setup.session_ambr.dl, 5'000'000U);
  EXPECT_EQ(setup.session_ambr.ul, 3'000'000U);
  EXPECT_EQ(setup.security.integrity, UpSecurityPolicy::not_needed);
  EXPECT_EQ(setup.security.ciphering, UpSecurityPolicy::required);
  EXPECT_EQ(setup.max_integrity.ul, MaxIntegrityRate::kbps_64);
  EXPECT_EQ(setup.max_integrity.dl, MaxIntegrityRate::max_ue_rate);
  ASSERT_EQ(setup.flows.size(), 1U);
  EXPECT_EQ(setup.flows[0].qfi, 5);
  EXPECT_EQ(setup.flows[0].five_qi, 5);
  EXPECT_EQ(setup.flows[0].arp.priority, 1);
  EXPECT_TRUE(setup.flows[0].arp.can_preempt);
  EXPECT_FALSE(setup.flows[0].gbr);

  // core-network.md 1.3: uplink open, downlink buffered until the gNB answers
  EXPECT_EQ(up.dnn_index, 1);
  EXPECT_EQ(up.ue_ip.addr, kImsNet.addr + 2);
  EXPECT_EQ(up.session_ambr.dl, 5'000'000U);
  EXPECT_EQ(up.dl.action, DlAction::buffer);
  const UpSessionId id = session(*created.ref).up_id;
  using Verdict = fakes::FakeUserPlane::Verdict;
  EXPECT_EQ(upf_.uplink(id, 5, {kPcscf}), Verdict::passed);
  EXPECT_EQ(upf_.downlink(id, {kPcscf}), Verdict::buffered);
  // core-network.md 6.4: only the P-CSCF in the IMS DNN
  EXPECT_EQ(upf_.uplink(id, 5, {{0x0A2E0003}}), Verdict::dropped);
  EXPECT_EQ(upf_.downlink(id, {{0x0A2E0003}}), Verdict::dropped);
  for (const Qer& qer : up.qers) {
    EXPECT_TRUE(qer.session_ambr);
    EXPECT_FALSE(qer.mbr);
  }
  // Every session is known to the PCF by its address.
  ASSERT_EQ(pcf_.established_calls.size(), 1U);
  EXPECT_EQ(pcf_.established_calls[0].key, kIms);
  EXPECT_EQ(pcf_.established_calls[0].context.dnn, "ims");
  EXPECT_EQ(pcf_.established_calls[0].context.ue_ip, up.ue_ip);
}

TEST_F(EstablishmentTest, TheInternetSessionTalksToEverybody) {
  const SmContextRef ref = establishing();
  EXPECT_EQ(rules(ref).dnn_index, 0);
  using Verdict = fakes::FakeUserPlane::Verdict;
  EXPECT_EQ(upf_.uplink(session(ref).up_id, 1, {{0x01010101}, 6, 443}), Verdict::passed);
  EXPECT_EQ(upf_.downlink(session(ref).up_id, {{0x01010101}, 6, 443}), Verdict::buffered);
}

TEST_F(EstablishmentTest, ThePolicyOfTheSubscriberComesFirst) {
  // TS 23.501 V17.15.0 5.10.3
  auto& data = udm_.find(kSupi)->sessions[0].data;
  data.integrity = UpSecurityPolicy::preferred;
  data.five_qi = 8;
  const CreateSmResponse created = create();
  const auto& setup = std::get<N2SetupRequest>(created.response.n2.value());
  EXPECT_EQ(setup.security.integrity, UpSecurityPolicy::preferred);
  EXPECT_EQ(setup.security.ciphering, UpSecurityPolicy::required);
  EXPECT_EQ(setup.flows[0].qfi, 1);
  EXPECT_EQ(setup.flows[0].five_qi, 8);
  data.ciphering = UpSecurityPolicy::not_needed;
  Request request;
  request.key.pdu_session_id = 3;
  EXPECT_EQ(std::get<N2SetupRequest>(create(request).response.n2.value()).security.ciphering,
            UpSecurityPolicy::not_needed);
}

TEST_F(EstablishmentTest, AStaticAddress) {
  auto& data = udm_.find(kSupi)->sessions[0].data;
  data.static_ipv4 = Ipv4{kInternetNet.addr + 0x100};
  const SmContextRef ref = open();
  EXPECT_EQ(rules(ref).ue_ip, *data.static_ipv4);
  Request second;
  second.key.pdu_session_id = 3;
  const CreateSmResponse refused = create(second);
  EXPECT_EQ(expect_message<nas::EstablishmentReject>(refused.response.n1).cause,
            insufficient_resources);
  smf_.release_sm_context(ref, SmReleaseCause::ue_deregistered);
  EXPECT_EQ(accepted({}).pdu_address->ipv4, *data.static_ipv4);
  data.static_ipv4 = kImsNet;  // not in the pool: the subscription is wrong
  EXPECT_EQ(rejected({}).cause, network_failure);
}

TEST_F(EstablishmentTest, AStaticAddressThatIsNewerThanThePool) {
  // It may be in use. From the first request on it waits for its subscriber.
  const SmContextRef other = open();
  const Ipv4 address = session(other).ue_ip;
  auto& data = udm_.find(kSupi)->sessions[0].data;
  data.static_ipv4 = address;
  Request request;
  request.key.pdu_session_id = 3;
  const CreateSmResponse refused = create(request);
  EXPECT_EQ(expect_message<nas::EstablishmentReject>(refused.response.n1).cause,
            insufficient_resources);
  smf_.release_sm_context(other, SmReleaseCause::ue_deregistered);
  EXPECT_EQ(accepted(request).pdu_address->ipv4, address);
}

class StaticAddressTest : public EstablishmentTest {
 protected:
  static SmfConfig config() {
    SmfConfig config = default_config();
    config.dnns[0].static_addresses = {{kInternetNet.addr + 2}};
    return config;
  }
  StaticAddressTest() : EstablishmentTest(config()) {}
};
TEST_F(StaticAddressTest, NobodyElseGetsIt) {
  EXPECT_EQ(accepted({}).pdu_address->ipv4.addr, kInternetNet.addr + 3);
  Request ims;
  ims.key = kIms;
  EXPECT_EQ(accepted(ims).pdu_address->ipv4.addr, kImsNet.addr + 2);  // a pool of its own
  udm_.find(kSupi)->sessions[0].data.static_ipv4 = Ipv4{kInternetNet.addr + 2};
  EXPECT_EQ(accepted({}).pdu_address->ipv4.addr, kInternetNet.addr + 2);
}

TEST_F(EstablishmentTest, TheSetupResponseOpensTheTunnel) {
  const SmContextRef ref = establishing();
  const UpSessionId id = session(ref).up_id;
  upf_.downlink(id, {{0x01010101}});
  accept_setup(ref, {1});
  EXPECT_EQ(state(ref), SmState::active);
  EXPECT_EQ(tunnel(ref), TunnelState::open);
  ASSERT_EQ(upf_.delivered.size(), 1U);
  EXPECT_EQ(upf_.delivered[0].gnb.teid, kGnb.teid);
  EXPECT_EQ(upf_.delivered[0].gnb.address, kGnb.address);
  run_events();
  EXPECT_EQ(observer_.user_plane, (std::vector{UpChange::opened}));
  EXPECT_TRUE(amf_.transfer_calls.empty());  // nobody is called for the packet
}

TEST_F(EstablishmentTest, TheGnbRefusesTheSession) {
  // core-network.md 7.4, TS 24.501 V17.18.1 6.4.1.7 e
  const SmContextRef ref = establishing();
  const SmResponse response = report(ref, N2SetupFailure{{0, 22}});
  EXPECT_TRUE(response.released);
  EXPECT_FALSE(response.n2);
  const auto reject = expect_message<nas::EstablishmentReject>(response.n1);
  EXPECT_EQ(reject.header, (nas::SmHeader{1, kPti}));
  EXPECT_EQ(reject.cause, insufficient_resources);
  EXPECT_EQ(reject.back_off_timer->duration(), seconds(60));
  run_events();
  expect_gone(ref);
  EXPECT_TRUE(amf_.released_calls.empty());  // the AMF knows it from the answer
}

TEST_F(EstablishmentTest, AnUnusableSetupClosesTheTunnel) {
  // Without the default flow or a tunnel there is no way to the UE; it has got the ACCEPT.
  const auto close = [&](const N2SetupResponse& response) {
    const SmContextRef ref = establishing();
    const SmResponse answer = report(ref, response);
    EXPECT_EQ(release_cause(answer.n2), std::pair(3, 4));  // protocol: semantic-error
    EXPECT_FALSE(answer.n1 || answer.released);
    EXPECT_EQ(state(ref), SmState::active);
    EXPECT_EQ(tunnel(ref), TunnelState::refused);
    EXPECT_FALSE(report(ref, N2ReleaseResponse{}).n2);
    EXPECT_EQ(tunnel(ref), TunnelState::refused);
    smf_.release_sm_context(ref, SmReleaseCause::replaced);
  };
  N2SetupResponse response;
  response.dl = kGnb;
  close(response);
  response.accepted.push_back(1);
  response.dl.teid = 0;
  close(response);
  response.dl = {{0}, 5};
  close(response);
}

// ---- The same identity again ----

TEST_F(EstablishmentTest, TheSameIdentityAfterTheAmfReleasedIt) {
  const SmContextRef old = open();
  smf_.release_sm_context(old, SmReleaseCause::replaced);
  const SmContextRef ref = open();
  EXPECT_NE(ref, old);
  EXPECT_EQ(upf_.session_count(), 1U);
  EXPECT_EQ(rules(ref).ue_ip.addr, kInternetNet.addr + 3);  // not the old address
  EXPECT_TRUE(activate(old).released);
  EXPECT_EQ(tunnel(ref), TunnelState::open);
}

TEST_F(EstablishmentTest, TheSameIdentityEndsAnOlderSession) {
  // TS 24.501 V17.18.1 6.4.1.7 c: also if the AMF has not done it, and in every state
  const SmContextRef first = open();
  uplink(first, release_request());
  const SmContextRef second = establishing();
  const SmContextRef third = establishing();
  run_events();
  EXPECT_EQ(smf_.sessions(), std::vector{third});
  EXPECT_EQ(upf_.session_count(), 1U);
  EXPECT_NE(second, third);
  EXPECT_TRUE(amf_.released_calls.empty());
  ASSERT_EQ(observer_.released.size(), 2U);
  EXPECT_FALSE(observer_.released[0].cause);
  EXPECT_EQ(observer_.released[1].cause, SmReleaseCause::replaced);
  pass_seconds(100);
  EXPECT_EQ(state(third), SmState::establishing);  // T3592 of the first one is gone
}

TEST_F(EstablishmentTest, TwoSessionsAreIndependent) {
  const SmContextRef internet = open(kInternet);
  const SmContextRef ims = open(kIms);
  EXPECT_NE(session(internet).cn.teid, session(ims).cn.teid);
  uplink(internet, release_request());
  EXPECT_EQ(state(internet), SmState::inactive_pending);
  EXPECT_EQ(state(ims), SmState::active);
  EXPECT_EQ(tunnel(ims), TunnelState::open);
}

}  // namespace
}  // namespace gstack::core::smf::test
