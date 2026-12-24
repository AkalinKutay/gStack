#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "tests/ims/client/config.h"
#include "tests/ims/client/registration.h"
#include "tests/ims/client/sip_message.h"
#include "tests/ims/client/transactions.h"

namespace gstack::ims_client {

inline constexpr std::string_view kAllowedMethods =
    "INVITE, ACK, CANCEL, BYE, PRACK, UPDATE, NOTIFY, MESSAGE, OPTIONS";
// urn:urn-7:3gpp-service.ims.icsi.mmtel as a feature tag (TS 24.229 V17.19.0, 7.9.2).
inline constexpr std::string_view kSpeechFeatures =
    R"(+g.3gpp.icsi-ref="urn%3Aurn-7%3A3gpp-service.ims.icsi.mmtel";audio)";

// One end of a dialog (RFC 3261, 12).
struct Dialog {
  std::string call_id;
  std::string local_uri;
  std::string local_tag;
  std::string remote_uri;
  std::string remote_tag;
  std::string target;              // Contact of the other end
  std::vector<std::string> route;  // Route header values
  uint32_t local_cseq = 0;
  uint32_t remote_cseq = 0;

  static Dialog outgoing(std::string_view local_uri, std::string_view remote_uri,
                         std::vector<std::string> route, std::string_view call_id_host);
  static Dialog incoming(const SipMessage& request);
  void establish(const SipMessage& response);      // of the called end: tag, target, route
  void refresh_target(const SipMessage& message);  // by re-INVITE, UPDATE and their 2xx (12.2)
  bool matches(const SipMessage& request) const;
};

// Sends requests over the path of the current registration, with the headers that a registered UE
// adds to each of them.
class UserAgent {
 public:
  UserAgent(const ClientConfig& config, const Registration& registration,
            Transactions& transactions)
      : config_(config), registration_(registration), transactions_(transactions) {}

  SipMessage request(std::string_view method, Dialog& dialog) const;  // takes the next CSeq
  SipMessage ack(const Dialog& dialog, uint32_t invite_cseq) const;
  std::string send(SipMessage request, Transactions::OnResponse on_response) const;
  void send_ack(SipMessage ack) const;

  SipMessage response(const SipMessage& request, int status, std::string_view reason) const;
  void respond(const SipMessage& request, int status, std::string_view reason) const;

  Transactions& transactions() const noexcept { return transactions_; }
  const Registration& registration() const noexcept { return registration_; }
  const ClientConfig& config() const noexcept { return config_; }

 private:
  void add_common(SipMessage& message, const Dialog& dialog, uint32_t cseq) const;

  const ClientConfig& config_;
  const Registration& registration_;
  Transactions& transactions_;
};

}  // namespace gstack::ims_client
