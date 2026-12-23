#include "tests/ims/fake_diameter/grammar.h"

#include <functional>

#include "tests/ims/fake_diameter/node_fixture.h"

namespace gstack::fake_diameter {
namespace {

Message without(Message message, const AvpDef& def) {
  AvpList kept;
  for (const Avp& avp : message.avps) {
    if (!avp.is(def)) kept.add(avp);
  }
  message.avps = kept;
  return message;
}

// Replaces the AVP that has the code and vendor of avp.
Message with(Message message, const Avp& avp) {
  AvpList changed;
  for (const Avp& old : message.avps) {
    changed.add(old.code == avp.code && old.vendor == avp.vendor ? avp : old);
  }
  message.avps = changed;
  return message;
}

Message plus(Message message, const Avp& avp) {
  message.avps.add(avp);
  return message;
}

AvpList failed_avp(const Message& answer) {
  return answer.avps.group(avp::kFailedAvp).value_or(AvpList());
}

class Grammar : public NodeTest {
 protected:
  // A request that is answered with success, and its required AVPs by RFC 6733 5.3 to 5.5,
  // TS 29.229 V17.3.0 6.1 and TS 29.214 V17.6.0 5.6.
  struct Case {
    LinkId link;
    Message request;
    std::vector<const AvpDef*> required;
  };

  Grammar() { connect_all(); }

  std::vector<Case> cases() {
    CscfRequests::MediaComponent media;
    media.flow_descriptions = {"permit out 17 from 10.46.0.11 50000 to 10.46.0.10 49152"};
    media.codec_data = {"uplink\noffer\nm=audio 49152 RTP/AVP 96\r\n"};
    const std::vector<const AvpDef*> cx = {
        &avp::kSessionId,        &avp::kVendorSpecificApplicationId,
        &avp::kAuthSessionState, &avp::kOriginHost,
        &avp::kOriginRealm,      &avp::kDestinationRealm};
    const std::vector<const AvpDef*> rx = {&avp::kSessionId, &avp::kAuthApplicationId,
                                           &avp::kOriginHost, &avp::kOriginRealm,
                                           &avp::kDestinationRealm};
    const auto join = [](std::vector<const AvpDef*> common, std::vector<const AvpDef*> own) {
      common.insert(common.end(), own.begin(), own.end());
      return common;
    };
    return {
        {kIcscf, icscf_.user_authorization(kImpi, kTemporaryImpu),
         join(cx, {&avp::kUserName, &avp::kPublicIdentity, &avp::kVisitedNetworkIdentifier})},
        {kScscf, scscf_.multimedia_auth(kImpi, kTemporaryImpu, kScscfName),
         join(cx, {&avp::kUserName, &avp::kPublicIdentity, &avp::kSipAuthDataItem,
                   &avp::kSipNumberAuthItems, &avp::kServerName})},
        {kScscf, scscf_.server_assignment(kImpi, kTemporaryImpu, kScscfName, 1),
         join(cx, {&avp::kUserName, &avp::kPublicIdentity, &avp::kServerName,
                   &avp::kServerAssignmentType, &avp::kUserDataAlreadyAvailable})},
        {kIcscf, icscf_.location_info(kTelImpu), join(cx, {&avp::kPublicIdentity})},
        {kPcscf, pcscf_.aa("a", kSipImpu, "10.46.0.10", media), rx},
        {kPcscf, pcscf_.session_termination("a", 1), join(rx, {&avp::kTerminationCause})},
        {kPcscf, pcscf_.device_watchdog(), {&avp::kOriginHost, &avp::kOriginRealm}},
    };
  }

  static std::string name(const Case& c, const AvpDef& def) {
    return std::string(find_command(c.request.command)->request) + " " + std::string(def.name);
  }
};

TEST_F(Grammar, AcceptsWhatKamailioSends) {
  for (const Case& c : cases()) {
    const Message answer = reply(c.link, c.request);
    EXPECT_EQ(answer.flags & kFlagError, 0);
    if (answer.avps.find(avp::kExperimentalResult) == nullptr) {
      EXPECT_EQ(result_code(answer), 2001U) << find_command(c.request.command)->request;
    }
    EXPECT_EQ(answer.avps.find(avp::kFailedAvp), nullptr);
  }
}

TEST_F(Grammar, MissingAvps) {
  for (const Case& c : cases()) {
    for (const AvpDef* def : c.required) {
      const Message answer = reply(c.link, without(c.request, *def));
      EXPECT_EQ(result_code(answer), 5005U) << name(c, *def);
      EXPECT_EQ(answer.flags & kFlagError, 0);
      EXPECT_NE(failed_avp(answer).find(*def), nullptr) << name(c, *def);
    }
  }
}

// RFC 6733 7.1.5: the example has the vendor and a zeroed value of the smallest length.
TEST_F(Grammar, ExampleOfAMissingAvp) {
  const Message request = without(scscf_.server_assignment(kImpi, kTemporaryImpu, kScscfName, 1),
                                  avp::kUserDataAlreadyAvailable);
  const std::string answer = to_hex(encode(reply(kScscf, request)));
  EXPECT_EQ(answer.substr(answer.size() - 72),
            to_hex(wire("0000010c 40 00000c 0000138d"
                        "00000117 40 000018 00000270 c0 000010 000028af 00000000")));
  const Message address = without(pcscf_.capabilities_exchange(), avp::kHostIpAddress);
  constexpr LinkId kNew = 9;
  node_.on_connect(kNew, now_);
  EXPECT_EQ(failed_avp(reply(kNew, address)).find(avp::kHostIpAddress)->data, Bytes(6));
}

TEST_F(Grammar, RepeatedAvps) {
  for (const Case& c : cases()) {
    for (const AvpDef* def : c.required) {
      const Avp extra = *c.request.avps.find(*def);
      const Message answer = reply(c.link, plus(c.request, extra));
      EXPECT_EQ(result_code(answer), 5009U) << name(c, *def);
      EXPECT_EQ(failed_avp(answer), AvpList().add(extra)) << name(c, *def);
    }
  }
  const Message answer =
      reply(kPcscf, plus(cases()[4].request, *AvpList().add(avp::kFramedIpAddress, 1).begin()));
  EXPECT_EQ(result_code(answer), 5009U);
  EXPECT_EQ(failed_avp(answer).u32(avp::kFramedIpAddress), 1U);
}

TEST_F(Grammar, UnknownAvps) {
  for (const Case& c : cases()) {
    for (const uint32_t vendor : {0U, kVendor3gpp}) {
      const uint8_t vendor_flag = vendor != 0 ? kAvpFlagVendor : 0;
      Avp unknown{699, vendor_flag, vendor, {1, 2, 3, 4, 5}};
      EXPECT_EQ(reply(c.link, plus(c.request, unknown)).avps.find(avp::kFailedAvp), nullptr);
      unknown.flags = static_cast<uint8_t>(vendor_flag | kAvpFlagMandatory);
      const Message answer = reply(c.link, plus(c.request, unknown));
      EXPECT_EQ(result_code(answer), 5001U);
      EXPECT_EQ(failed_avp(answer), AvpList().add(unknown));
    }
  }
}

TEST_F(Grammar, CapabilitiesExchange) {
  LinkId link = 10;
  const auto offer = [&](const Message& request) {
    closed_.clear();
    node_.on_connect(++link, now_);
    Message answer = reply(link, request);
    EXPECT_EQ(closed_, std::vector<LinkId>{link});
    return answer;
  };
  const Message cer = pcscf_.capabilities_exchange();
  for (const AvpDef* def : {&avp::kOriginHost, &avp::kOriginRealm, &avp::kHostIpAddress,
                            &avp::kVendorId, &avp::kProductName}) {
    const Message answer = offer(without(cer, *def));
    EXPECT_EQ(result_code(answer), 5005U) << def->name;
    EXPECT_NE(failed_avp(answer).find(*def), nullptr) << def->name;
  }
  EXPECT_EQ(result_code(offer(plus(cer, *cer.avps.find(avp::kVendorId)))), 5009U);
  EXPECT_EQ(result_code(offer(plus(cer, Avp{699, kAvpFlagMandatory, 0, {1}}))), 5001U);
  const Avp address{257, kAvpFlagMandatory, 0, {0, 1, 127}};
  EXPECT_EQ(result_code(offer(with(cer, address))), 5014U);
  EXPECT_EQ(node_.open_peers().size(), 3U);  // the first connections are still there
}

TEST_F(Grammar, CapabilitiesExchangeOverIpv6) {
  constexpr LinkId kNew = 9;
  node_.on_connect(kNew, now_);
  Avp address{257, kAvpFlagMandatory, 0, Bytes(18)};
  address.data[1] = 2;  // address family: RFC 6733 4.3.1
  const Message cer = with(pcscf_.capabilities_exchange(), address);
  EXPECT_EQ(result_code(reply(kNew, cer)), 2001U);
}

TEST_F(Grammar, DisconnectPeerNeedsACause) {
  const Message answer = reply(kPcscf, without(pcscf_.disconnect_peer(), avp::kDisconnectCause));
  EXPECT_EQ(result_code(answer), 5005U);
  EXPECT_NE(failed_avp(answer).find(avp::kDisconnectCause), nullptr);
  EXPECT_TRUE(closed_.empty());
}

TEST_F(Grammar, InvalidValues) {
  const auto expect = [this](LinkId link, const Message& request, uint32_t code, const Avp& avp) {
    const Message answer = reply(link, request);
    EXPECT_EQ(result_code(answer), code);
    EXPECT_EQ(failed_avp(answer), AvpList().add(avp));
  };
  const Message uar = icscf_.user_authorization(kImpi, kTemporaryImpu, 1);
  const Avp type{623, 0xC0, kVendor3gpp, {0, 0, 0, 3}};
  expect(kIcscf, with(uar, type), 5004, type);
  const Avp short_type{623, 0xC0, kVendor3gpp, {0, 1}};
  expect(kIcscf, with(uar, short_type), 5014, short_type);

  const Message sar = scscf_.server_assignment(kImpi, kTemporaryImpu, kScscfName, 1);
  const Avp assignment{614, 0xC0, kVendor3gpp, {0, 0, 0, 12}};
  expect(kScscf, with(sar, assignment), 5004, assignment);
  const Avp available{624, 0xC0, kVendor3gpp, {0, 0, 0, 2}};
  expect(kScscf, with(sar, available), 5004, available);

  const Message str = pcscf_.session_termination("a", 1);
  const Avp cause{295, 0x40, 0, {0, 0, 0, 0}};
  expect(kPcscf, with(str, cause), 5004, cause);

  const Message aar = pcscf_.aa("a", kSipImpu, "10.46.0.10", {});
  const Avp address{8, 0x40, 0, {10, 46}};
  expect(kPcscf, with(aar, address), 5014, address);
  EXPECT_TRUE(node_.pcf().sessions().empty());
}

// RFC 6733 7.1.5 and 7.5: the header of a broken group, and the groups around a wrong member.
TEST_F(Grammar, InvalidGroups) {
  const Message aar =
      without(pcscf_.aa("a", kSipImpu, "10.46.0.10", {}), avp::kMediaComponentDescription);
  const auto failed = [&](const Bytes& description) {
    const Avp avp{517, 0xC0, kVendor3gpp, description};
    const Message answer = reply(kPcscf, plus(aar, avp));
    return std::to_string(result_code(answer)) + " " + to_hex(encode(failed_avp(answer)));
  };
  EXPECT_EQ(failed(wire("010203")), "5014 " + to_hex(wire("00000205 c0 00000c 000028af")));
  // no Media-Component-Number
  EXPECT_EQ(failed(wire("00000208 c0 000010 000028af 00000000")),
            "5005 " + to_hex(wire("00000205 c0 00001c 000028af"
                                  "00000206 c0 000010 000028af 00000000")));
  // Flow-Number of a Media-Sub-Component with three octets
  EXPECT_EQ(failed(wire("00000206 c0 000010 000028af 00000001"
                        "00000207 c0 00001c 000028af 000001fd c0 00000f 000028af 000001 00")),
            "5014 " + to_hex(wire("00000205 c0 000028 000028af"
                                  "00000207 c0 00001c 000028af"
                                  "000001fd c0 00000f 000028af 000001 00")));
  // a third Codec-Data
  EXPECT_EQ(failed(wire("00000206 c0 000010 000028af 00000001"
                        "0000020c c0 000010 000028af 'aaaa'"
                        "0000020c c0 000010 000028af 'bbbb'"
                        "0000020c c0 000010 000028af 'cccc'")),
            "5009 " + to_hex(wire("00000205 c0 00001c 000028af"
                                  "0000020c c0 000010 000028af 'cccc'")));
  EXPECT_TRUE(node_.pcf().sessions().empty());

  Message mar = scscf_.multimedia_auth(kImpi, kTemporaryImpu, kScscfName);
  mar = with(mar, Avp{612, 0xC0, kVendor3gpp, {}});
  const Message answer = reply(kScscf, mar);
  EXPECT_EQ(result_code(answer), 5005U);
  EXPECT_NE(failed_avp(answer).find(avp::kSipAuthDataItem), nullptr);
}

TEST_F(Grammar, HeaderBits) {
  Message lir = icscf_.location_info(kTelImpu);
  lir.flags = kFlagRequest | kFlagProxiable | kFlagError;
  Message answer = reply(kIcscf, lir);
  EXPECT_EQ(answer.flags, kFlagProxiable | kFlagError);
  EXPECT_EQ(result_code(answer), 3008U);
  lir.flags = kFlagRequest;  // Cx is defined with PXY
  answer = reply(kIcscf, lir);
  EXPECT_EQ(answer.flags, kFlagError);
  EXPECT_EQ(result_code(answer), 3008U);
}

TEST_F(Grammar, MandatoryBit) {
  const Message lir = icscf_.location_info(kTelImpu);
  // TS 29.229 V17.3.0 Table 6.3.0.1, NOTE 1a: the receiver ignores a wrong M bit. The log has it.
  register_subscriber();
  events_.clear();
  const std::string identity(kTelImpu);
  const Avp bare{601, kAvpFlagVendor, kVendor3gpp, {identity.begin(), identity.end()}};
  EXPECT_EQ(result_code(reply(kIcscf, with(lir, bare))), 2001U);
  EXPECT_NE(
      events_.at(0).find(R"({"name":"Public-Identity","flags":"V","value":"tel:+447700900123"})"),
      std::string::npos);

  // An M bit too many does not hurt: the AVP is understood.
  const Avp marked{458, kAvpFlagVendor | kAvpFlagMandatory, kVendorEtsi, {0, 0, 0, 0}};
  const Message aar = pcscf_.aa("a", kSipImpu, "10.46.0.10", {});
  EXPECT_EQ(result_code(reply(kPcscf, with(aar, marked))), 2001U);

  // RFC 6733 4.5 and 7.1.3: the base protocol has no such exception.
  const Avp session{263, 0, 0, {'x'}};
  const Message answer = reply(kIcscf, with(lir, session));
  EXPECT_EQ(answer.flags, kFlagProxiable | kFlagError);
  EXPECT_EQ(result_code(answer), 3009U);
  EXPECT_EQ(failed_avp(answer), AvpList().add(session));
}

}  // namespace
}  // namespace gstack::fake_diameter
