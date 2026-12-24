#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "common/result.h"
#include "tests/ims/client/aka.h"
#include "tests/ims/client/config.h"
#include "tests/ims/client/deviations.h"
#include "tests/ims/client/digest.h"
#include "tests/ims/client/events.h"
#include "tests/ims/client/sec_agree.h"
#include "tests/ims/client/sip_message.h"
#include "tests/ims/client/timers.h"
#include "tests/ims/client/transactions.h"
#include "tests/ims/client/transport.h"

namespace gstack::ims_client {

// What everything but REGISTER needs of a registration.
struct Outbound {
  Flow flow;                       // the protocol is chosen per message
  uint16_t sent_by = 0;            // port in Via and Contact
  std::string contact;             // SIP URI
  std::string public_id;           // the default public identity
  std::vector<std::string> route;  // P-CSCF and Service-Route, for requests outside a dialog
  std::string security_verify;     // empty without IPsec
};

// Deviations that a scenario asks for, each for one registration.
enum class Fault : uint8_t {
  none,
  ignore_challenge,  // 401 stays unanswered
  mac_failure,       // the first challenge is treated as one with a wrong MAC
  wrong_response,
  wrong_ik,  // the P-CSCF's integrity check must fail
};

// Registration with IMS AKA and its security associations (TS 24.229 V17.19.0, 5.1.1; TS 33.203
// V17.1.0, 7). A message that the standard does not allow on its port is refused, whether the
// kernel let it through or not; the scenario may tolerate the deviations that have a name.
class Registration {
 public:
  struct Order {
    bool remove = false;                  // deregister
    bool unprotected = false;             // a new initial registration although SAs exist
    std::optional<bool> reuse_nonce{};    // default: only when renewing over the SAs
    std::optional<uint32_t> expires_s{};  // default: configuration
    std::optional<NonceCount> nonce_count{};
    Fault fault = Fault::none;
  };
  struct Hooks {
    std::function<void()> on_initial;  // an initial registration succeeded
    std::function<void()> on_lost;     // the registration and its SAs are gone
  };

  Registration(const ClientConfig& config, TimerQueue& timers, SipTransport& transport,
               SaDatabase& sas, Transactions& transactions, const EventLog& events,
               const Deviations& deviations, Hooks hooks);
  ~Registration();
  Registration(const Registration&) = delete;
  Registration& operator=(const Registration&) = delete;

  Result<void> start(const Order& order);
  // The network ended the registration (reg event package, 5.1.1.7).
  void end_by_network(bool register_again);

  bool registered() const noexcept { return registered_; }
  Outbound outbound() const;
  Usim& sim() noexcept { return sim_; }

  // Why a received message must be discarded, nullptr if it is allowed.
  const char* refusal(const SipMessage& message, const Flow& flow) const;
  void on_accepted_message(const Flow& flow);
  // The way of the response to a request with this Via and of a request to its first hop. Nothing:
  // the standard leads it to where no SA goes.
  std::optional<Flow> response_flow(const Flow& received, const Via& via) const;
  std::optional<Flow> request_flow(const SipMessage& request) const;

  Protocol protocol_for(const SipMessage& message) const;
  std::string contact_uri(uint16_t port) const;

 private:
  struct Security {
    SaSet sa;
    std::string verify;
  };
  struct Attempt {
    Order order;
    bool initial = false;
    bool over_sas = false;  // its first REGISTER is protected
    std::string call_id;
    std::string from_tag;
    uint32_t cseq = 0;
    uint32_t expires_s = 0;
    SecurityParameters ue;  // of the last Security-Client
    Flow flow;
    uint16_t sent_by = 0;
    std::string authorization;
    std::optional<Credentials> credentials;  // of the answer to a challenge
    std::string verify;
    unsigned challenges = 0;
    unsigned invalid_challenges = 0;
    bool restarted = false;  // after a 401 without usable Security-Server
    bool shortened = false;  // after a 423
  };

  void begin(Attempt& attempt);
  void renew_security_client(Attempt& attempt);
  void send_register();
  void on_response(const SipMessage* response);
  void on_challenge(const SipMessage& response);
  void answer(const Challenge& challenge, const Usim::Success& keys, const SipMessage& response);
  Result<void> secure(const SecurityAgreement& agreement, const Usim::Success& keys);
  void on_success(const SipMessage& response);
  void fail(int status, const std::string& reason);
  // Nothing if the response does not list our contact with a time.
  std::optional<uint32_t> granted_expiry(const SipMessage& response, const Attempt& attempt) const;
  void schedule(uint32_t expires_s);

  uint16_t unused_port() const;
  Result<void> open_protected(uint16_t port);
  const Security* find(const Flow& flow) const;
  bool is_pending(const Security* security) const { return pending_ && security == &*pending_; }
  const char* refusal_of_register_answer(int status, const Flow& flow, const Flow& sent) const;
  bool names_pcscf(std::string_view host) const;
  void release(std::optional<Security>& security);
  void retire_active();
  void drop_retired();
  void clear();

  const ClientConfig& config_;
  SipTransport& transport_;
  SaDatabase& sas_;
  Transactions& transactions_;
  const EventLog& events_;
  const Deviations& deviations_;
  Hooks hooks_;
  Usim sim_;
  std::string contact_user_;

  bool registered_ = false;
  std::vector<std::string> public_ids_;
  std::vector<std::string> service_route_;
  std::optional<Credentials> credentials_;  // of the last accepted answer
  std::optional<Attempt> attempt_;

  uint16_t server_port_ = 0;            // port_us; fixed while SAs exist, 0: not open
  std::set<uint16_t> old_pcscf_ports_;  // earlier port_ps, still in the routes of dialogs
  std::optional<Security> active_;      // of the last successful authentication
  std::optional<Security> pending_;     // set up by a 401, until the final response
  std::optional<Security> retired_;     // replaced, until its transactions end
  bool active_used_ = false;            // a message came over the active SAs after the 200
  TimerQueue::Clock::time_point active_until_;

  Timer renewal_;
  Timer lifetime_;      // of the active SAs and the registration
  Timer retired_end_;   // latest end of the retired SAs
  Timer retired_poll_;  // waits for their transactions
};

}  // namespace gstack::ims_client
