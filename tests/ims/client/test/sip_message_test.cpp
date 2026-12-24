#include "tests/ims/client/sip_message.h"

#include <gtest/gtest.h>

#include <string>
#include <string_view>
#include <vector>

namespace gstack::ims_client {
namespace {

using Values = std::vector<std::string>;

// Compact names, folding and unusual spacing as in RFC 4475, 3.1.1.1.
constexpr std::string_view kTortured =
    "INVITE sip:vivekg@chair-dnrc.example.com;unknownparam SIP/2.0\r\n"
    "TO :\r\n sip:vivekg@chair-dnrc.example.com ;   tag    = 1918181833n\r\n"
    "from   : \"J Rosenberg \\\\\\\"\"       <sip:jdrosen@example.com>\r\n  ;\r\n  tag = "
    "98asjd8\r\n"
    "Max-Forwards: 70\r\n"
    "Call-ID: 98asdh@192.0.2.1\r\n"
    "l: 4\r\n"
    "cseq: 0009\r\n  INVITE\r\n"
    "v:  SIP / 2.0  / TCP     spindle.example.com   ;\r\n"
    "Route:\r\n <sip:services.example.com;lr;unknownwith=value;unknown-no-value>\r\n"
    "Via  : SIP/2.0/TCP 192.0.2.2;branch=390skdjuw, SIP/2.0/UDP 192.0.2.3:5070;rport\r\n"
    "m:\"Quoted string \\\"\\\"\" <sip:jdrosen@example.com> ; newparam = newvalue ; q = 0.33\r\n"
    "\r\nbody that is longer";

TEST(SipMessage, ParsesEveryAllowedSpelling) {
  const Result<SipMessage> parsed = SipMessage::parse(kTortured);
  ASSERT_TRUE(parsed) << parsed.error().message;
  const SipMessage& message = parsed.value();
  EXPECT_TRUE(message.is_request());
  EXPECT_EQ(message.method(), "INVITE");
  EXPECT_EQ(message.uri(), "sip:vivekg@chair-dnrc.example.com;unknownparam");
  EXPECT_EQ(tag_of(message.header_or("To", "")), "1918181833n");
  EXPECT_EQ(tag_of(message.header_or("From", "")), "98asjd8");
  ASSERT_TRUE(message.cseq());
  EXPECT_EQ(message.cseq()->number, 9U);
  EXPECT_EQ(message.cseq()->method, "INVITE");
  EXPECT_EQ(message.list("Via").size(), 3U);
  EXPECT_EQ(message.body(), "body");
  const Result<NameAddr> contact = parse_name_addr(message.header_or("Contact", ""));
  ASSERT_TRUE(contact);
  EXPECT_EQ(contact.value().uri, "sip:jdrosen@example.com");
  EXPECT_EQ(*find_param(contact.value().params, "q"), "0.33");
}

// RFC 3261, 7.3.1: folding is white space, and white space around a value is no part of it.
TEST(SipMessage, FoldingAddsNoSpaceAtTheEnds) {
  const Result<SipMessage> message = SipMessage::parse(
      "BYE sip:a SIP/2.0\r\nRAck:\r\n 1 2 INVITE\r\nCall-ID: r\r\n\t\r\nSubject: a\r\n  b\r\n\r\n");
  ASSERT_TRUE(message);
  EXPECT_EQ(message.value().header_or("RAck", ""), "1 2 INVITE");
  EXPECT_EQ(message.value().header_or("Call-ID", ""), "r");
  EXPECT_EQ(message.value().header_or("Subject", ""), "a b");
}

TEST(SipMessage, WritesWhatItReads) {
  SipMessage message = SipMessage::request("PRACK", "sip:b@10.46.0.11:5070");
  message.add("Via", "SIP/2.0/UDP 10.46.0.10:5070;branch=z9hG4bK1");
  message.add("CSeq", "2 PRACK");
  message.set_body("application/sdp", "v=0\r\n");
  const std::string text = message.to_string();
  EXPECT_EQ(text,
            "PRACK sip:b@10.46.0.11:5070 SIP/2.0\r\n"
            "Via: SIP/2.0/UDP 10.46.0.10:5070;branch=z9hG4bK1\r\n"
            "CSeq: 2 PRACK\r\n"
            "Content-Type: application/sdp\r\n"
            "Content-Length: 5\r\n\r\nv=0\r\n");
  const Result<SipMessage> again = SipMessage::parse(text);
  ASSERT_TRUE(again);
  EXPECT_EQ(again.value().to_string(), text);
}

TEST(SipMessage, ReadsAStatusLineWithAnyPhrase) {
  const Result<SipMessage> message =
      SipMessage::parse("SIP/2.0 401 Unauthorized - Challenging the UE\r\nCall-ID: r1\r\n\r\n");
  ASSERT_TRUE(message);
  EXPECT_FALSE(message.value().is_request());
  EXPECT_EQ(message.value().status(), 401);
  EXPECT_EQ(message.value().reason(), "Unauthorized - Challenging the UE");
}

// RFC 3261, 8.2.6.2.
TEST(SipMessage, ResponseRepeatsAllViaHeaders) {
  const Result<SipMessage> request = SipMessage::parse(
      "BYE sip:a SIP/2.0\r\nVia: v1\r\nVia: v2\r\nFrom: f\r\nTo: t\r\nCall-ID: c\r\n"
      "CSeq: 3 BYE\r\nMax-Forwards: 70\r\n\r\n");
  ASSERT_TRUE(request);
  EXPECT_EQ(SipMessage::response_to(request.value(), 200, "OK").to_string(),
            "SIP/2.0 200 OK\r\nVia: v1\r\nVia: v2\r\nFrom: f\r\nTo: t\r\nCall-ID: c\r\n"
            "CSeq: 3 BYE\r\nContent-Length: 0\r\n\r\n");
}

TEST(SipMessage, ListsTokensOverSeveralHeaders) {
  const Result<SipMessage> message = SipMessage::parse(
      "SIP/2.0 183 Session Progress\r\nRequire: 100rel, precondition\r\nRequire: sec-agree\r\n"
      "Record-Route: <sip:a;lr>, <sip:b;lr>\r\nRecord-Route: <sip:c;lr>\r\n\r\n");
  ASSERT_TRUE(message);
  EXPECT_TRUE(message.value().lists_token("require", "Precondition"));
  EXPECT_TRUE(message.value().lists_token("Require", "sec-agree"));
  EXPECT_FALSE(message.value().lists_token("Require", "timer"));
  EXPECT_EQ(message.value().list("Record-Route"),
            (Values{"<sip:a;lr>", "<sip:b;lr>", "<sip:c;lr>"}));
}

TEST(SipMessage, RefusesBrokenMessages) {
  for (const std::string_view bad :
       {"", "INVITE sip:a SIP/2.0\r\n", "INVITE sip:a\r\n\r\n", "INVITE sip:a SIP/3.0\r\n\r\n",
        "SIP/2.0 99 Low\r\n\r\n", "SIP/2.0 abc OK\r\n\r\n", "BYE sip:a SIP/2.0\r\nno colon\r\n\r\n",
        "BYE sip:a SIP/2.0\r\n folded first\r\n\r\n",
        "BYE sip:a SIP/2.0\r\nContent-Length: 5\r\n\r\nabcd",
        "BYE sip:a SIP/2.0\r\nContent-Length: x\r\n\r\n"}) {
    EXPECT_FALSE(SipMessage::parse(bad)) << bad;
  }
}

TEST(Uri, KeepsTheUserPartWhole) {
  const Result<Uri> uri = parse_uri("sip:07700;phone-context=ims.test@ims.test:5060;user=phone");
  ASSERT_TRUE(uri);
  EXPECT_EQ(uri.value().user, "07700;phone-context=ims.test");
  EXPECT_EQ(uri.value().host, "ims.test");
  EXPECT_EQ(uri.value().port, 5060);
  EXPECT_EQ(*find_param(uri.value().params, "user"), "phone");

  const Result<Uri> tel = parse_uri("tel:+447700900123;x=1");
  ASSERT_TRUE(tel);
  EXPECT_EQ(tel.value().user, "+447700900123");

  const Result<Uri> v6 = parse_uri("sip:[2001:db8::1]:6100;lr");
  ASSERT_TRUE(v6);
  EXPECT_EQ(v6.value().host, "[2001:db8::1]");
  EXPECT_EQ(v6.value().port, 6100);

  for (const std::string_view bad : {"", "sip", "sip:", "sip:a@", "sip:a@b:x", "sip:h:70000"}) {
    EXPECT_FALSE(parse_uri(bad)) << bad;
  }
}

TEST(NameAddr, ParametersWithoutBracketsBelongToTheHeader) {
  const Result<NameAddr> plain = parse_name_addr("sip:a@b;tag=1");
  ASSERT_TRUE(plain);
  EXPECT_EQ(plain.value().uri, "sip:a@b");
  EXPECT_EQ(*find_param(plain.value().params, "tag"), "1");
  const Result<NameAddr> bracketed = parse_name_addr("\"<x>\" <sip:a@b;lr>;tag=2");
  ASSERT_TRUE(bracketed);
  EXPECT_EQ(bracketed.value().uri, "sip:a@b;lr");
  EXPECT_EQ(find_param(bracketed.value().params, "lr"), nullptr);
}

TEST(Via, ReadsPortAndFlags) {
  const Result<Via> via = parse_via("SIP/2.0/UDP 10.46.0.1:5100;branch=z9hG4bKx.0;rport");
  ASSERT_TRUE(via);
  EXPECT_EQ(via.value().protocol, "UDP");
  EXPECT_EQ(via.value().host, "10.46.0.1");
  EXPECT_EQ(via.value().port, 5100);
  EXPECT_NE(find_param(via.value().params, "rport"), nullptr);
  EXPECT_FALSE(parse_via("SIP/2.0/UDP"));
  EXPECT_FALSE(parse_via("HTTP/1.1/TCP a"));
}

TEST(StreamParser, CutsMessagesAtAnyByte) {
  const std::string first = "SIP/2.0 200 OK\r\nCall-ID: 1\r\nContent-Length: 4\r\n\r\nabcd";
  const std::string second = "BYE sip:a SIP/2.0\r\nCall-ID: 2\r\nl: 0\r\n\r\n";
  const std::string stream = first + "\r\n\r\n" + second;
  for (size_t cut = 0; cut <= stream.size(); ++cut) {
    StreamParser parser;
    Values ids;
    for (const std::string_view part :
         {std::string_view(stream).substr(0, cut), std::string_view(stream).substr(cut)}) {
      parser.append(part);
      while (const auto message = parser.next()) {
        ASSERT_TRUE(*message);
        ids.push_back(message->value().header_or("Call-ID", "") + message->value().body());
      }
    }
    EXPECT_EQ(ids, (Values{"1abcd", "2"})) << cut;
  }
}

TEST(StreamParser, RefusesAnEndlessMessage) {
  StreamParser parser;
  parser.append("BYE sip:a SIP/2.0\r\nContent-Length: 99999999\r\n\r\n");
  const auto message = parser.next();
  ASSERT_TRUE(message);
  EXPECT_FALSE(*message);

  StreamParser headers;
  headers.append(std::string(70000, 'a'));
  const auto unfinished = headers.next();
  ASSERT_TRUE(unfinished);
  EXPECT_FALSE(*unfinished);
}

}  // namespace
}  // namespace gstack::ims_client
