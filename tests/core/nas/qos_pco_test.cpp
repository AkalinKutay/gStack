// TS 24.501 V17.18.1 9.11.4.12 and 9.11.4.13, TS 24.008 V17.9.0 10.5.6.3, contents written by hand.
// The coding of correct rules is compared with pycrate in vectors_test.cpp.

#include <gtest/gtest.h>

#include "core/nas/qos.h"
#include "tests/core/nas/support.h"

namespace gstack::core::nas::test {
namespace {

using enum QosParse;

struct ParsedRule {
  QosParse result = end;
  QosRule rule;
};
std::vector<ParsedRule> rules(const std::string& hex, Direction from = Direction::dl) {
  const Bytes contents = from_hex(hex);
  QosRuleReader reader(contents, from);
  std::vector<ParsedRule> parsed;
  ParsedRule next;
  while ((next.result = reader.next(next.rule)) != end) {
    parsed.push_back(next);
  }
  return parsed;
}
QosParse rule_result(const std::string& hex, Direction from = Direction::dl) {
  const std::vector<ParsedRule> parsed = rules(hex, from);
  EXPECT_EQ(parsed.size(), 1U) << hex;
  return parsed.empty() ? end : parsed[0].result;
}
// A rule with one packet filter: create, precedence 10, QFI 1
QosParse filter_result(const std::string& components, const std::string& head = "21") {
  const Bytes contents = from_hex(components);
  Bytes rule = {1, 0, static_cast<uint8_t>(5 + contents.size()), 0x21};
  rule.push_back(from_hex(head)[0]);
  rule.push_back(static_cast<uint8_t>(contents.size()));
  rule.insert(rule.end(), contents.begin(), contents.end());
  rule.push_back(10);
  rule.push_back(1);
  return rule_result(to_hex(rule));
}

TEST(NasQosRules, Fields) {
  // Bidirectional filter 3: remote 10.46.0.0/255.255.255.0, local ports 5000 to 5001, SPI
  const auto parsed = rules("07 0018 31 33 13 10 0a2e0000 ffffff00 41 1388 1389 60 01020304 14 05");
  ASSERT_EQ(parsed.size(), 1U);
  ASSERT_EQ(parsed[0].result, ok);
  const QosRule& rule = parsed[0].rule;
  EXPECT_EQ(rule.id, 7);
  EXPECT_EQ(rule.operation, QosRuleOperation::create);
  EXPECT_TRUE(rule.is_default);
  EXPECT_EQ(rule.precedence, 20);
  EXPECT_EQ(rule.qfi, 5);
  ASSERT_EQ(rule.filters.size(), 1U);
  EXPECT_EQ(rule.filters[0], (PacketFilter{.id = 3,
                                           .direction = FilterDirection::both,
                                           .remote_ipv4 = Ipv4Range{{0x0A2E0000}, {0xFFFFFF00}},
                                           .local_port = PortRange{5000, 5001},
                                           .security_parameter_index = 0x01020304}));
}

TEST(NasQosRules, OperationErrors) {  // 6.4.1.3 b 3, 9.11.4.13
  EXPECT_EQ(rule_result("01 0006 31 31 01 01 ff 01"), ok);
  for (const char* rule : {
           "01",                         // no length
           "01 00",                      //
           "01 0000",                    // no operation
           "01 0007 31 31 01 01 ff 01",  // longer than the element
           "00 0006 31 31 01 01 ff 01",  // rule identifier 0
           "01 0006 31 31 01 01 ff 00",  // QFI 0
           "01 0005 31 31 01 01 ff",     // create without QFI
           "01 0004 31 31 01 01",        // create without precedence
           "01 0006 32 31 01 01 ff 01",  // more filters than the list has
           "01 0006 11 31 01 01 ff 01",  // reserved operations
           "01 0006 f1 31 01 01 ff 01",  //
           "01 0003 40 ff 01",           // delete with a precedence
           "01 0002 41 01",              // delete with a filter
           "01 0003 60 ff 01",           // add no filters
           "01 0001 a0",                 // delete no filters
           "01 0004 c1 01 ff 01",        // without modifying filters, but with one
           "01 0006 31 31 01 01 50 01",  // precedence 80 belongs to derived rules
       }) {
    EXPECT_EQ(rule_result(rule), operation_error) << rule;
  }
  EXPECT_EQ(rule_result("01 0001 40"), ok);
  EXPECT_EQ(rule_result("01 0003 a2 01 02"), ok);
  EXPECT_EQ(rule_result("01 0001 c0"), ok);
  EXPECT_EQ(rule_result("01 0003 20 ff 01"), ok);  // an empty list depends on the session type
}

TEST(NasQosRules, TheUeLeavesIdentifiersOpen) {  // 6.4.2.2
  EXPECT_EQ(rule_result("00 0009 22 30 01 01 30 01 01 14 40", Direction::ul), ok);
  EXPECT_EQ(rule_result("00 0001 40", Direction::ul), operation_error);
  EXPECT_EQ(rule_result("01 0003 c0 14 00", Direction::ul), operation_error);
  EXPECT_TRUE(rules("00 0006 21 30 01 01 14 40", Direction::ul)[0].rule.segregation);
  EXPECT_FALSE(rules("01 0006 21 31 01 01 14 41")[0].rule.segregation);  // spare from the network
}

TEST(NasQosRules, FilterErrors) {  // 6.4.1.3 d
  EXPECT_EQ(filter_result("30 11"), ok);
  EXPECT_EQ(filter_result("01"), ok);
  EXPECT_EQ(filter_result("01", "11"), filter_error);     // match-all, downlink only
  EXPECT_EQ(filter_result("30 11", "01"), filter_error);  // reserved direction
  const std::string remote_v4 = "10 0a000001 ffffffff ";
  const std::string remote_v6 = "21 20010db8000000000000000000000001 40 ";
  const std::string local_v4 = "11 0a000001 ffffffff ";
  const std::string local_v6 = "23 20010db8000000000000000000000001 40 ";
  for (const std::string& components : {
           std::string(),               // at least one component
           std::string("02"),           // reserved types
           std::string("ff 00"),        //
           std::string("30"),           // cut
           remote_v4.substr(0, 16),     //
           std::string("30 11 30 11"),  // twice
           std::string("40 0001 41 0001 0002"), std::string("50 0001 51 0001 0002"),
           remote_v4 + remote_v6,         // both IP versions
           local_v4 + local_v6,           //
           std::string("01 30 11"),       // match-all with another one
           std::string("30 11 01"),       //
           std::string("01 87 0800"),     //
           std::string("87 88f7 30 11"),  // IP component with another Ethertype
           std::string("85 01 85 01"),    //
       }) {
    EXPECT_EQ(filter_result(components), filter_error) << components;
  }
  EXPECT_EQ(filter_result(remote_v4 + local_v6), ok);
  EXPECT_EQ(filter_result("87 0800 30 11"), ok);
  EXPECT_EQ(filter_result("81 010203040506 82 010203040506 83 0fff 84 0001 85 0f 86 01 87 88f7"
                          "88 010203040506 0102030405ff 89 010203040506 0102030405ff"),
            ok);
  // Two filters with one identifier
  EXPECT_EQ(rule_result("01 0009 22 31 01 01 31 01 01 0a 01"), filter_error);
}

TEST(NasQosRules, AnErrorConcernsOneRule) {
  const auto parsed = rules(
      "01 0006 21 31 01 02 ff 01  02 0001 40  03 0001 00  04 0006 31 31 01 01 "
      "ff 02");
  ASSERT_EQ(parsed.size(), 4U);
  EXPECT_EQ(parsed[0].result, filter_error);
  EXPECT_EQ(parsed[0].rule.id, 1);
  EXPECT_FALSE(parsed[0].rule.is_default);
  EXPECT_EQ(parsed[1].result, ok);
  EXPECT_EQ(parsed[2].result, operation_error);
  EXPECT_EQ(parsed[2].rule.id, 3);
  EXPECT_EQ(parsed[3].result, ok);
  EXPECT_TRUE(parsed[3].rule.is_default);
  EXPECT_EQ(parsed[3].rule.qfi, 2);
}

TEST(NasQosRules, EncoderChecksTheRule) {
  Bytes out(256);
  const auto refused = [&](const QosRule& rule) {
    const Result<size_t> size = encode_qos_rules({&rule, 1}, Direction::dl, out);
    return !size && size.error().code == Errc::invalid_argument;
  };
  QosRule rule;
  rule.id = 1;
  rule.precedence = 10;
  rule.qfi = 1;
  EXPECT_FALSE(refused(rule));
  rule.qfi = 64;
  EXPECT_TRUE(refused(rule));
  rule.qfi.reset();
  EXPECT_TRUE(refused(rule));
  rule.qfi = 1;
  rule.precedence = 80;
  EXPECT_TRUE(refused(rule));
  rule.precedence = 10;
  PacketFilter filter;
  rule.filters.push_back(filter);  // no component
  EXPECT_TRUE(refused(rule));
  rule.filters[0].match_all = true;
  EXPECT_FALSE(refused(rule));
  rule.filters[0].direction = FilterDirection::downlink;
  EXPECT_TRUE(refused(rule));
  rule.filters[0].direction = FilterDirection::both;
  rule.filters[0].protocol = 17;
  EXPECT_TRUE(refused(rule));
  rule.filters[0].match_all = false;
  EXPECT_FALSE(refused(rule));
  rule.filters[0].ethernet = true;
  EXPECT_TRUE(refused(rule));
  rule.filters[0].ethernet = false;
  rule.filters[0].id = 16;
  EXPECT_TRUE(refused(rule));
  rule.filters[0].id = 0;
  rule.operation = QosRuleOperation::remove;
  EXPECT_TRUE(refused(rule));

  rule.operation = QosRuleOperation::create;
  Bytes small(4);
  const Result<size_t> size = encode_qos_rules({&rule, 1}, Direction::dl, small);
  ASSERT_FALSE(size);
  EXPECT_EQ(size.error().code, Errc::no_resource);
}

// The coding, empty if it is refused
std::string coded(const QosRule& rule, Direction from) {
  Bytes out(64);
  const Result<size_t> size = encode_qos_rules({&rule, 1}, from, out);
  EXPECT_TRUE(size || size.error().code == Errc::invalid_argument);
  return size ? to_hex(BytesView(out).first(size.value())) : std::string();
}

TEST(NasQosRules, OnlyTheUeLeavesIdentifiersOpen) {  // 9.11.4.13, 6.3.2.4 b 5, 6.4.2.2
  QosRule rule;
  rule.precedence = 20;
  rule.qfi = 1;
  EXPECT_EQ(coded(rule, Direction::ul), "000003201401");
  EXPECT_EQ(coded(rule, Direction::dl), "");
  rule.id = 1;
  EXPECT_EQ(coded(rule, Direction::dl), "010003201401");
  rule.qfi = 0;
  EXPECT_EQ(coded(rule, Direction::ul), "010003201400");
  EXPECT_EQ(coded(rule, Direction::dl), "");
  rule.operation = QosRuleOperation::modify_without_filters;
  EXPECT_EQ(coded(rule, Direction::dl), "");

  QosRule removed;
  removed.operation = QosRuleOperation::remove;
  EXPECT_EQ(coded(removed, Direction::dl), "");
  removed.id = 1;
  EXPECT_EQ(coded(removed, Direction::dl), "01000140");
}

TEST(NasQosRules, SegregationIsSpareFromTheNetwork) {  // 9.11.4.13
  QosRule rule;
  rule.id = 1;
  rule.precedence = 20;
  rule.qfi = 1;
  rule.segregation = true;
  EXPECT_EQ(coded(rule, Direction::ul), "010003201441");
  EXPECT_EQ(coded(rule, Direction::dl), "010003201401");
  const std::vector<ParsedRule> from_ue = rules("01 0003 20 14 41", Direction::ul);
  const std::vector<ParsedRule> from_network = rules("01 0003 20 14 41", Direction::dl);
  ASSERT_EQ(from_ue.size(), 1U);
  ASSERT_EQ(from_network.size(), 1U);
  EXPECT_EQ(from_ue[0].result, ok);
  EXPECT_TRUE(from_ue[0].rule.segregation);
  EXPECT_EQ(from_network[0].result, ok);
  EXPECT_FALSE(from_network[0].rule.segregation);
  EXPECT_EQ(from_network[0].rule.qfi, 1);
}

TEST(NasQosRules, TheNetworkDoesNotRepeatFilterIdentifiers) {  // 6.3.2.4 d 1
  QosRule rule;
  rule.id = 1;
  rule.precedence = 20;
  rule.qfi = 1;
  rule.filters.push_back({.id = 0, .protocol = 6});
  rule.filters.push_back({.id = 15, .protocol = 17});
  rule.filters.push_back({.id = 0, .protocol = 1});
  for (const auto operation : {QosRuleOperation::create, QosRuleOperation::add_filters,
                               QosRuleOperation::replace_filters}) {
    rule.operation = operation;
    rule.filters[2].id = 0;
    EXPECT_NE(coded(rule, Direction::ul), "");
    EXPECT_EQ(coded(rule, Direction::dl), "");
    rule.filters[2].id = 15;
    EXPECT_EQ(coded(rule, Direction::dl), "");
    rule.filters[2].id = 1;
    EXPECT_NE(coded(rule, Direction::dl), "");
  }
  // It does not cover the list of filters to delete.
  rule.operation = QosRuleOperation::delete_filters;
  rule.filters[2].id = 0;
  EXPECT_EQ(coded(rule, Direction::dl), "010006a3000f001401");
  rule.operation = QosRuleOperation::create;
  rule.filters[2].id = 1;
  // Another rule may use the same identifiers.
  const std::array<QosRule, 2> two = {rule, rule};
  Bytes out(128);
  EXPECT_TRUE(encode_qos_rules(two, Direction::dl, out));
}

std::vector<std::pair<QosParse, QosFlowDescription>> flows(const std::string& hex,
                                                           Direction from = Direction::dl) {
  const Bytes contents = from_hex(hex);
  QosFlowReader reader(contents, from);
  std::vector<std::pair<QosParse, QosFlowDescription>> parsed;
  QosFlowDescription flow;
  for (QosParse result = reader.next(flow); result != end; result = reader.next(flow)) {
    parsed.emplace_back(result, flow);
  }
  return parsed;
}

TEST(NasQosFlows, Fields) {
  const auto parsed = flows(
      "02 20 47 01 01 01 02 03 01 002a 03 03 01 002b 04 03 02 0010 05 03 06 0001"
      "06 02 07d0 07 01 60  03 40 00  04 60 01 01 01 05  04 60 41 01 01 06");
  ASSERT_EQ(parsed.size(), 4U);
  for (const auto& [result, flow] : parsed) {
    EXPECT_EQ(result, ok);
  }
  EXPECT_EQ(parsed[0].second, (QosFlowDescription{.qfi = 2,
                                                  .five_qi = 1,
                                                  .gfbr_ul = 42'000,
                                                  .gfbr_dl = 43'000,
                                                  .mfbr_ul = 64'000,
                                                  .mfbr_dl = 1'000'000,
                                                  .averaging_window_ms = 2000,
                                                  .eps_bearer_id = 6}));
  EXPECT_EQ(parsed[1].second.operation, QosFlowOperation::remove);
  EXPECT_FALSE(parsed[2].second.replace_all);
  EXPECT_TRUE(parsed[3].second.replace_all);
  // An unknown parameter is discarded.
  const auto unknown = flows("01 20 42 09 02 0000 01 01 09");
  ASSERT_EQ(unknown.size(), 1U);
  EXPECT_EQ(unknown[0].first, ok);
  EXPECT_EQ(unknown[0].second.five_qi, 9);
  // Also if it is the only one: the QFI then stands for the 5QI (6.4.1.3).
  const auto only_unknown = flows("01 20 41 1b 01 09");
  ASSERT_EQ(only_unknown.size(), 1U);
  EXPECT_EQ(only_unknown[0].first, ok);
  EXPECT_FALSE(only_unknown[0].second.five_qi);
}

TEST(NasQosFlows, Errors) {
  for (const char* contents : {
           "01",
           "01 20",
           "01 20 41",
           "01 20 41 01",
           "01 20 41 01 01",                        // cut
           "00 20 41 01 01 09",                     // QFI 0
           "01 00 41 01 01 09",                     // reserved operations
           "01 80 41 01 01 09",                     //
           "01 20 01 01 01 09",                     // create, E bit 0
           "01 20 40",                              // create without parameters
           "01 40 41 01 01 09",                     // delete with parameters
           "01 40 40",                              // delete, E bit 1
           "01 60 40",                              // modify without parameters
           "01 20 41 01 01 00",                     // 5QI 0 and 255 are reserved
           "01 20 41 01 01 ff",                     //
           "01 20 41 01 00",                        // empty parameter
           "01 20 41 02 02 01 00",                  // a rate of two octets
           "01 20 42 01 01 09 01 01 09",            // twice
           "01 20 42 04 03 01 0000 05 03 01 0000",  // no rate in both directions
       }) {
    const auto parsed = flows(contents);
    ASSERT_EQ(parsed.size(), 1U) << contents;
    EXPECT_EQ(parsed[0].first, operation_error) << contents;
  }
  EXPECT_EQ(flows("00 20 41 01 01 01", Direction::ul)[0].first, ok);
  EXPECT_EQ(flows("00 40 00", Direction::ul)[0].first, operation_error);
  EXPECT_EQ(flows("01 20 42 04 03 01 0001 05 03 01 0000")[0].first, ok);
  // The next description is found after an error.
  const auto parsed = flows("01 80 41 01 01 09 02 20 41 01 01 05");
  ASSERT_EQ(parsed.size(), 2U);
  EXPECT_EQ(parsed[0].first, operation_error);
  EXPECT_EQ(parsed[1].first, ok);
}

TEST(NasQosFlows, EncoderChecksTheDescription) {
  Bytes out(64);
  const auto refused = [&](const QosFlowDescription& flow) {
    const Result<size_t> size = encode_qos_flow_descriptions({&flow, 1}, Direction::dl, out);
    return !size && size.error().code == Errc::invalid_argument;
  };
  EXPECT_FALSE(refused({.qfi = 1, .five_qi = 9}));
  EXPECT_TRUE(refused({.qfi = 64, .five_qi = 9}));
  EXPECT_TRUE(refused({.qfi = 1}));
  EXPECT_TRUE(refused({.qfi = 1, .five_qi = 0}));
  EXPECT_TRUE(refused({.qfi = 1, .five_qi = 255}));
  EXPECT_TRUE(refused({.qfi = 1, .replace_all = true, .five_qi = 9}));
  EXPECT_TRUE(refused({.qfi = 1, .operation = QosFlowOperation::remove, .five_qi = 9}));
  EXPECT_TRUE(refused({.qfi = 1, .five_qi = 1, .mfbr_ul = 0, .mfbr_dl = 0}));
  EXPECT_TRUE(refused({.qfi = 1, .eps_bearer_id = 16}));
}

TEST(NasQosFlows, OnlyTheUeLeavesTheQfiOpen) {  // 9.11.4.12, 6.3.2.4 b 5, 6.4.2.2
  const auto coded = [](const QosFlowDescription& flow, Direction from) {
    Bytes out(64);
    const Result<size_t> size = encode_qos_flow_descriptions({&flow, 1}, from, out);
    EXPECT_TRUE(size || size.error().code == Errc::invalid_argument);
    return size ? to_hex(BytesView(out).first(size.value())) : std::string();
  };
  EXPECT_EQ(coded({.qfi = 0, .five_qi = 9}, Direction::ul), "002041010109");
  EXPECT_EQ(coded({.qfi = 0, .five_qi = 9}, Direction::dl), "");
  EXPECT_EQ(coded({.qfi = 1, .five_qi = 9}, Direction::dl), "012041010109");
  EXPECT_EQ(coded({.qfi = 0, .operation = QosFlowOperation::modify, .five_qi = 9}, Direction::dl),
            "");
  EXPECT_EQ(coded({.qfi = 0, .operation = QosFlowOperation::remove}, Direction::dl), "");
}

std::vector<PcoUnit> units(const Pco& pco, Direction direction) {
  std::vector<PcoUnit> out;
  PcoReader reader(pco, direction);
  for (PcoUnit unit; reader.next(unit);) {
    out.push_back(unit);
  }
  return out;
}

TEST(NasPco, LengthOfTwoOctetsDependsOnTheDirection) {  // figure 10.5.136, note
  // From the network 0023, 0024, 0030 to 0032 and 0041 have a long length, from the UE only 0041.
  constexpr std::array<uint16_t, 8> kIds = {0x0023, 0x0024, 0x0030, 0x0031,
                                            0x0032, 0x0041, 0x0022, 0x000D};
  for (const uint16_t id : kIds) {
    const Bytes contents(5, 0xAB);
    const std::array<PcoUnit, 1> unit = {{{static_cast<PcoId>(id), contents}}};
    for (const Direction direction : {Direction::ul, Direction::dl}) {
      const bool long_length =
          id == 0x0041 || (direction == Direction::dl && id != 0x0022 && id != 0x000D);
      Bytes out(32);
      const Result<size_t> size = encode_pco(unit, direction, out);
      ASSERT_TRUE(size);
      out.resize(size.value());
      EXPECT_EQ(to_hex(out), "80" + to_hex(Bytes{0, static_cast<uint8_t>(id)}) +
                                 (long_length ? "0005" : "05") + "ababababab");
      EXPECT_EQ(units({out}, direction), std::vector<PcoUnit>(unit.begin(), unit.end()));
    }
  }
  const Bytes long_contents(256);
  Bytes out(300);
  const std::array<PcoUnit, 1> too_long = {{{PcoId::dns_ipv4, long_contents}}};
  EXPECT_FALSE(encode_pco(too_long, Direction::dl, out));
  const std::array<PcoUnit, 1> fits = {{{PcoId{0x0023}, long_contents}}};
  EXPECT_TRUE(encode_pco(fits, Direction::dl, out));
  EXPECT_FALSE(encode_pco(fits, Direction::ul, out));
}

TEST(NasPco, BrokenUnitsMakeTheElementIncorrect) {
  const auto accepted = [](const std::string& contents) {
    Bytes pdu = from_hex("2e0101c1 ffff 7b 0000" + contents);
    pdu[8] = static_cast<uint8_t>(pdu.size() - 9);
    const Decoded<UplinkSm> decoded = decode_uplink_sm(pdu);
    EXPECT_TRUE(decoded);
    return std::get<EstablishmentRequest>(*decoded.message).pco.has_value();
  };
  EXPECT_TRUE(accepted("80"));
  EXPECT_TRUE(accepted("00 000d00"));  // the first octet has no information
  EXPECT_TRUE(accepted("80 000d00 000c00 8021 02 0102"));
  EXPECT_FALSE(accepted("80 000d"));
  EXPECT_FALSE(accepted("80 00"));
  EXPECT_FALSE(accepted("80 000d01"));
  EXPECT_FALSE(accepted("80 000d00 8021 05 01020304"));
  EXPECT_FALSE(accepted("80 0041 05 0102030405"));  // two octets of length
}

}  // namespace
}  // namespace gstack::core::nas::test
