// Everything that reads bytes from the network. The first octet selects the reader, the second one
// a correct sample that the rest of the input edits; without a sample the rest is the text itself.
// Beyond the sanitizers it checks that a message that was read can be written and read again, that
// a stream gives the same messages however it is cut, and that the statistics stay plausible.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "tests/ims/client/digest.h"
#include "tests/ims/client/reg_event.h"
#include "tests/ims/client/rtp.h"
#include "tests/ims/client/sdp.h"
#include "tests/ims/client/sec_agree.h"
#include "tests/ims/client/sip_message.h"

namespace gstack::ims_client {
namespace {

using std::chrono::nanoseconds;

void check(bool condition, const char* what) {
  if (condition) return;
  static_cast<void>(std::fprintf(stderr, "broken: %s\n", what));
  std::abort();
}

constexpr std::array<std::string_view, 3> kMessages{
    "INVITE sip:u1@10.46.0.10:5070;x=\"a;b\" SIP/2.0\r\n"
    "Via: SIP/2.0/UDP 10.46.0.1:6100;branch=z9hG4bKi, SIP/2.0/TCP "
    "[::1]:5070;branch=z9hG4bKj;rport\r\n"
    "f: \"A, <b>\" <sip:+447700900456@ims.test>;tag=a\r\nTo: <sip:b@h>\r\ni: in1\r\nCSeq: 10 "
    "INVITE\r\n"
    "Record-Route: <sip:10.46.0.1:6100;lr>,\r\n <sip:x;lr>\r\nm: <sip:u2@10.46.0.11>;expires=7\r\n"
    "k: 100rel, precondition\r\nRequire: 100rel\r\nl: 4\r\n\r\nbody",
    "SIP/2.0 401 Unauthorized\r\nVia: SIP/2.0/UDP 10.46.0.10:5060;branch=z9hG4bK1;rport=5060\r\n"
    "From: <sip:a@h>;tag=1\r\nTo: <sip:a@h>;tag=2\r\nCall-ID: r\r\nCSeq: 1 REGISTER\r\n"
    "WWW-Authenticate: Digest realm=\"r\", nonce=\"ABEiM0RVZneImaq7zN3u/zy8MaQwBwAAOoUOheAU4SA=\","
    " algorithm=AKAv1-MD5, qop=\"auth,auth-int\", opaque=\"\\\"\"\r\n"
    "Security-Server: ipsec-3gpp;q=0.1;prot=esp;mod=trans;spi-c=1073741824;spi-s=1073741825;"
    "port-c=5100;port-s=6100;alg=hmac-sha-1-96;ealg=null, ipsec-3gpp;alg=hmac-md5-96;ealg=aes-cbc;"
    "spi-c=5000;spi-s=5001;port-c=1;port-s=2\r\nContent-Length: 0\r\n\r\n",
    "\r\n\r\nACK tel:+44;phone-context=h SIP/2.0\r\nv: SIP/2.0/UDP h\r\nContent-Length: 0\r\n\r\n"
    "BYE sip:h SIP/2.0\r\nl: 1\r\n\r\nx"};

constexpr std::array<std::string_view, 2> kSessions{
    "v=0\r\no=- 5 1 IN IP4 10.46.0.11\r\ns=-\r\nc=IN IP4 10.46.0.11\r\nt=0 0\r\na=sendonly\r\n"
    "m=audio 50000 RTP/AVP 104 105\r\nb=AS:41\r\nb=RS:600\r\nb=RR:2000\r\n"
    "a=rtpmap:104 AMR-WB/16000/1\r\na=fmtp:104 mode-change-capability=2;octet-align=0\r\n"
    "a=rtpmap:105 telephone-event/16000\r\na=fmtp:105 0-15\r\na=rtcp:50003\r\n"
    "a=curr:qos local none\r\na=curr:qos remote sendrecv\r\na=des:qos mandatory local sendrecv\r\n"
    "a=des:qos mandatory remote sendrecv\r\na=conf:qos remote sendrecv\r\na=recvonly\r\n",
    "v=0\nm=video 1 RTP/AVP 113\na=rtpmap:113 H264/90000\nm=audio 0 RTP/AVP 0 96\nc=IN IP4 "
    "1.2.3.4\n"
    "a=rtpmap:96 EVS/16000\nm=audio 2 RTP/SAVP 0\n"};

constexpr std::array<std::string_view, 2> kDocuments{
    "<?xml version=\"1.0\"?><!-- c --><r:reginfo xmlns:r=\"urn:x\" version=\"1\" state=\"full\">"
    "<r:registration aor=\"sip:a@h\" id='a7' state=\"active\"><r:contact id=\"76\" "
    "state=\"active\" "
    "event=\"registered\" q=\"0.8\"><r:uri>sip:me@h;x=1&amp;2</r:uri><display-name>a &lt; b"
    "</display-name></r:contact><contact id=\"77\" state=\"terminated\" "
    "event=\"deactivated\"><uri> "
    "sip:me@h </uri></contact></r:registration><registration aor=\"tel:1\" id=\"a8\" "
    "state=\"terminated\"/></r:reginfo>",
    // Registrations inside a contact and inside a registration.
    "<reginfo version=\"2\" state=\"partial\"><registration aor=\"sip:a@h\" id=\"a7\" "
    "state=\"active\"><contact id=\"76\" state=\"active\" event=\"registered\"><registration "
    "aor=\"tel:1\" id=\"a8\" state=\"active\"><uri>sip:me@h</uri><registration aor=\"tel:2\" "
    "id=\"a9\" state=\"active\"><contact id=\"78\" state=\"active\" event=\"created\"><uri>sip:me@h"
    "</uri></contact></registration></registration></contact></registration></reginfo>"};

// Replaces pieces of the sample: position, length, number of new octets, new octets.
std::string edited(std::string text, std::string_view edits) {
  const auto next = [&edits]() -> size_t {
    if (edits.empty()) return 0;
    const auto octet = static_cast<unsigned char>(edits.front());
    edits.remove_prefix(1);
    return octet;
  };
  while (!edits.empty() && text.size() < 10'000) {
    const size_t position = (next() << 8 | next()) % (text.size() + 1);
    const size_t removed = next() % 32;
    const size_t added = std::min(next() % 32, edits.size());
    text.replace(position, removed, edits.substr(0, added));
    edits.remove_prefix(added);
  }
  return text;
}

template <size_t N>
std::string text_of(const std::array<std::string_view, N>& samples, std::string_view input) {
  if (input.empty()) return {};
  const size_t choice = static_cast<unsigned char>(input.front()) % (N + 1);
  input.remove_prefix(1);
  return choice == N ? std::string(input) : edited(std::string(samples.at(choice)), input);
}

void read_headers(const SipMessage& message) {
  static_cast<void>(message.cseq());
  static_cast<void>(message.lists_token("Supported", "100rel"));
  for (const char* name : {"Via", "From", "To", "Contact", "Record-Route"}) {
    for (const std::string& value : message.list(name)) {
      if (const auto address = parse_name_addr(value)) {
        static_cast<void>(parse_uri(address.value().uri));
      }
      static_cast<void>(tag_of(value));
    }
  }
  for (const std::string& via : message.headers("Via")) static_cast<void>(parse_via(via));
  if (const auto challenge = select_challenge(message.headers("WWW-Authenticate"))) {
    static_cast<void>(answer_authorization({.username = "u",
                                            .realm = challenge.value().realm,
                                            .uri = "sip:h",
                                            .nonce = challenge.value().nonce,
                                            .algorithm = challenge.value().algorithm,
                                            .opaque = challenge.value().opaque,
                                            .password = "p",
                                            .cnonce = "c",
                                            .nonce_count = 1,
                                            .qop_auth = challenge.value().qop_auth}));
  }
  const std::vector<SecurityOffer> offers{{"hmac-sha-1-96", "null"}, {"hmac-md5-96", "aes-cbc"}};
  const SecurityParameters ue{.spi_c = 1000, .spi_s = 1001, .port_c = 20000, .port_s = 20001};
  if (const auto agreement = agree_security(message.headers("Security-Server"), offers, ue)) {
    const SecurityParameters& pcscf = agreement.value().sa.pcscf;
    check(pcscf.port_c != pcscf.port_s && pcscf.spi_c != pcscf.spi_s, "agreed parameters");
    check(pcscf.spi_c > 255 && pcscf.spi_s > 255, "reserved SPI");
  }
}

void read_message(const std::string& text) {
  const Result<SipMessage> message = SipMessage::parse(text);
  if (!message) return;
  read_headers(message.value());
  const std::string written = message.value().to_string();
  const Result<SipMessage> again = SipMessage::parse(written);
  check(again && again.value().to_string() == written, "SIP message written and read again");
}

std::string messages_of(std::string_view stream, size_t piece) {
  StreamParser parser;
  std::string out;
  while (!stream.empty()) {
    parser.append(stream.substr(0, piece));
    stream.remove_prefix(std::min(piece, stream.size()));
    while (const auto message = parser.next()) {
      if (!*message) return out + "error";
      out += message->value().to_string();
    }
  }
  return out;
}

void read_stream(const std::string& text) {
  // One octet at a time an error may be known earlier, but never a different message.
  const std::string whole = messages_of(text, text.size());
  const std::string pieces = messages_of(text, 1);
  check(whole == pieces, "stream cut differently");
}

void read_session(const std::string& text) {
  const Result<SessionDescription> sdp = parse_sdp(text);
  if (!sdp) return;
  const std::string written = to_string(sdp.value());
  const Result<SessionDescription> again = parse_sdp(written);
  check(again && to_string(again.value()) == written, "SDP written and read again");
  const std::array<const CodecProfile*, 2> codecs{find_codec("EVS", 24400),
                                                  find_codec("AMR-WB", 23850)};
  static_cast<void>(choose_codec(sdp.value().audio, codecs));
}

void read_documents(const std::string& text) {
  RegState state;
  std::string_view rest = text;
  while (!rest.empty()) {
    const size_t end = std::min(rest.find('\0'), rest.size());  // several documents in one input
    if (const Result<RegInfo> info = parse_reg_info(rest.substr(0, end))) {
      static_cast<void>(state.apply(info.value()));
      static_cast<void>(state.ended_for("sip:me@h"));
    }
    rest.remove_prefix(std::min(end + 1, rest.size()));
  }
}

void read_media(std::span<const uint8_t> input) {
  RtpStatistics statistics{nanoseconds(0)};
  nanoseconds now{0};
  int64_t packets = 0;
  while (input.size() > 2) {
    const size_t size = std::min<size_t>(input[0], input.size() - 2);
    now += nanoseconds(int64_t{input[1]} * 1'000'000);
    if (input[1] == 255) statistics.accept(96, 97);
    const std::span<const uint8_t> packet = input.subspan(2, size);
    static_cast<void>(parse_rtcp(packet));
    statistics.on_packet(packet, 16000, now);
    ++packets;
    if (input[1] % 16 == 0) {
      if (const auto report = statistics.take_report()) {
        // RR with one block: 8 + 24 octets; SDES with one letter: 4 + 8 octets.
        check(build_rtcp(1, {}, report, "c").size() == 44, "size of a report");
      }
    }
    input = input.subspan(2 + size);
  }
  MediaReport report;
  statistics.fill(report, now);
  check(report.lost >= 0 && report.max_gap_ms >= 0, "negative statistics");
  check(report.received + report.duplicates + report.wrong_type <= packets, "too many packets");
}

}  // namespace
}  // namespace gstack::ims_client

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  using namespace gstack::ims_client;
  if (size == 0) return 0;
  const std::string_view input(reinterpret_cast<const char*>(data) + 1, size - 1);
  switch (data[0] % 5) {
    case 0:
      read_message(text_of(kMessages, input));
      break;
    case 1:
      read_stream(text_of(kMessages, input));
      break;
    case 2:
      read_session(text_of(kSessions, input));
      break;
    case 3:
      read_documents(text_of(kDocuments, input));
      break;
    default:
      read_media({data + 1, size - 1});
      break;
  }
  return 0;
}
