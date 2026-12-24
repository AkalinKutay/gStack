#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "common/result.h"
#include "tests/ims/client/events.h"
#include "tests/ims/client/sip_message.h"
#include "tests/ims/client/timers.h"
#include "tests/ims/client/user_agent.h"

namespace gstack::ims_client {

// Registration information document (RFC 3680, 5).
struct RegInfo {
  struct Contact {
    std::string id;
    std::string uri;
    std::string state;  // active, terminated
    std::string event;  // registered, refreshed, unregistered, rejected, deactivated ...
  };
  struct Record {
    std::string id;
    std::string aor;
    std::string state;  // init, active, terminated
    std::vector<Contact> contacts;
  };
  uint32_t version = 0;
  bool full = false;  // otherwise only what changed
  std::vector<Record> records;
};
// Fails if an attribute is missing that the RFC demands.
Result<RegInfo> parse_reg_info(std::string_view xml);

// What a subscriber knows after several documents (RFC 3680, 5.2).
class RegState {
 public:
  enum class Outcome : uint8_t {
    applied,
    stale,       // not newer than the last one, ignored
    incomplete,  // applied, but something before it is missing: a full document is needed
  };
  Outcome apply(const RegInfo& info);
  void clear() { *this = {}; }

  // The network removed this contact from every registration that it reported (TS 24.229, 5.1.1.7).
  struct End {
    bool ended = false;
    bool register_again = false;  // event "deactivated"
  };
  End ended_for(std::string_view contact_uri) const;

 private:
  std::optional<uint32_t> version_;
  bool complete_ = false;  // a full document came
  std::vector<RegInfo::Record> records_;
};

// Subscription to the reg event package (TS 24.229 V17.19.0, 5.1.1.3).
class RegSubscription {
 public:
  using OnEnd = std::function<void(bool register_again)>;  // all our contacts were removed

  RegSubscription(const UserAgent& agent, TimerQueue& timers, const EventLog& events, OnEnd on_end)
      : agent_(agent),
        events_(events),
        on_end_(std::move(on_end)),
        refresh_(timers),
        notify_wait_(timers),
        end_(timers) {}

  void start();
  void stop();  // without a message; the registration it belongs to is gone

  // True if the request belongs to this subscription and is answered here.
  bool on_notify(const SipMessage& request);

 private:
  void send();
  void on_response(const SipMessage* response);
  void on_no_notify();
  void schedule(uint32_t expires_s);
  void take_over(const RegInfo& info, bool terminated);

  const UserAgent& agent_;
  const EventLog& events_;
  OnEnd on_end_;
  std::optional<Dialog> dialog_;
  bool confirmed_ = false;  // by a NOTIFY (RFC 6665, 4.1.2.4)
  RegState state_;
  Timer refresh_;
  Timer notify_wait_;  // timer N
  Timer end_;
};

}  // namespace gstack::ims_client
