#pragma once

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

#include "common/result.h"
#include "tests/ims/client/deviations.h"
#include "tests/ims/client/digest.h"
#include "tests/ims/client/sdp.h"
#include "tests/ims/client/sec_agree.h"
#include "tests/ims/client/transactions.h"

namespace gstack::ims_client {

// What the first REGISTER announces (ims.md 2.4). announced: the sec-agree tag without a
// Security-Client header, for which a P-CSCF that wants IPsec answers 494 instead of 421.
enum class SecurityMode : uint8_t { ipsec, none, announced };

// Over UDP or TCP. automatic: TCP for requests above 1300 bytes (RFC 3261, 18.1.1).
enum class TransportChoice : uint8_t { automatic, udp, tcp };

// A phone may raise nc when it reuses a nonce for a renewal or send the last answer again; the
// network treats the two differently (ims.md 2.5).
enum class NonceCount : uint8_t { increment, repeat };

struct ClientConfig {
  // ue
  std::string interface;  // SIP and RTP use only this interface, e.g. the TUN of a UE
  std::string address;    // empty: the IPv4 address of the interface
  std::string pcscf;
  uint16_t pcscf_port = 5060;
  uint16_t port = 5060;  // unprotected

  // identity
  std::string domain;
  std::string impi;
  std::string impu;
  std::string imei = "00440123456789";

  // sim
  Block k{};
  Block opc{};
  uint64_t sqn = 0;

  // security
  SecurityMode security = SecurityMode::ipsec;
  std::vector<SecurityOffer> offers;
  bool announce_protocol = true;

  // registration
  uint32_t expires_s = 600000;
  bool renew = true;
  bool subscribe = true;
  NonceCount nonce_count = NonceCount::increment;
  AutsForm auts_form = AutsForm::empty_response;

  // sip
  SipTimers timers;
  TransportChoice transport = TransportChoice::automatic;
  std::string access_network = "3GPP-NR-TDD";  // P-Access-Network-Info
  std::vector<Deviation> tolerate;             // none: a phone that knows only the standard

  // call
  bool preconditions = true;
  bool reserve = true;  // false: the scenario reports the resources with "reserve"
  std::chrono::milliseconds reserve_delay{0};
  bool answer = true;  // false: the scenario answers
  std::chrono::milliseconds answer_delay{1000};
  uint16_t rtp_port = 49152;  // first port tried, RTCP uses the next one
  std::vector<const CodecProfile*> codecs;
};

// The file format is described in ims_client.yaml next to this file.
Result<ClientConfig> load_config(const std::string& path);

}  // namespace gstack::ims_client
