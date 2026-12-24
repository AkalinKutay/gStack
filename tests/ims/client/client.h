#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "common/result.h"
#include "tests/ims/client/call.h"
#include "tests/ims/client/config.h"
#include "tests/ims/client/deviations.h"
#include "tests/ims/client/events.h"
#include "tests/ims/client/media.h"
#include "tests/ims/client/reg_event.h"
#include "tests/ims/client/registration.h"
#include "tests/ims/client/sip_message.h"
#include "tests/ims/client/timers.h"
#include "tests/ims/client/transactions.h"
#include "tests/ims/client/transport.h"
#include "tests/ims/client/user_agent.h"

namespace gstack::ims_client {

// The IMS side of a phone. Everything runs in one thread: messages, timers and commands.
class Client {
 public:
  Client(const ClientConfig& config, TimerQueue& timers, SipTransport& transport, SaDatabase& sas,
         OpenMedia open_media, EventLog::Sink events);

  // Opens the unprotected port.
  Result<void> start();

  void on_message(const SipMessage& message, const Flow& flow);
  void on_broken(const Flow& flow) { transactions_.on_broken(flow); }
  // Something that is not a SIP message arrived.
  void on_invalid(const std::string& reason, const Flow& flow) const;

  // One line of a scenario; kHelp in client.cpp lists the commands.
  Result<void> execute(std::string_view line);
  static std::string_view help() noexcept;

 private:
  void on_request(const SipMessage& request, const Flow& flow);
  void on_new_request(const SipMessage& request);
  Result<void> execute_register(const std::vector<std::string_view>& words);
  Result<void> execute_call(const std::vector<std::string_view>& words);
  Result<void> execute_on_call(const std::vector<std::string_view>& words);
  Result<std::shared_ptr<Call>> find_call(std::string_view number) const;
  void end_calls();
  Call::Context call_context();

  const ClientConfig config_;
  TimerQueue& timers_;
  SipTransport& transport_;
  OpenMedia open_media_;
  EventLog events_;
  Deviations deviations_;
  Transactions transactions_;
  Registration registration_;
  UserAgent agent_;
  RegSubscription subscription_;
  std::map<int64_t, std::shared_ptr<Call>> calls_;
  int64_t last_call_ = 0;
};

// Request-URI for a number as the user dials it, or a complete URI (ims.md 3.2, "Aranan numara";
// TS 24.229 V17.19.0, 5.1.2A.1.5).
std::string dial_uri(std::string_view target, std::string_view domain);

}  // namespace gstack::ims_client
