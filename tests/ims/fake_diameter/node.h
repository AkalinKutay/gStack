#pragma once

#include <chrono>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>

#include "common/result.h"
#include "tests/ims/fake_diameter/codec.h"
#include "tests/ims/fake_diameter/event_log.h"
#include "tests/ims/fake_diameter/hss.h"
#include "tests/ims/fake_diameter/pcf.h"

namespace gstack::fake_diameter {

using LinkId = uint32_t;

// The connections, as Node needs them.
class Transport {
 public:
  Transport() = default;
  Transport(const Transport&) = delete;
  Transport& operator=(const Transport&) = delete;
  virtual ~Transport() = default;
  virtual void send(LinkId link, const Bytes& message) = 0;
  // Closes after everything that was sent has left. Node gets no on_disconnect for it.
  virtual void close(LinkId link) = 0;
};

// The Diameter node of the core as the three CSCFs see it: the base protocol (RFC 6733), Cx and
// Rx. It opens no sockets and reads no clock.
class Node {
 public:
  using Time = std::chrono::steady_clock::time_point;

  struct Config {
    std::string realm;
    // The peers are pcscf.<realm> on Rx, icscf.<realm> and scscf.<realm> on Cx.
    std::string origin_host;  // core.<realm>
    std::string address = "127.0.0.1";
    std::chrono::milliseconds idle_timeout{15000};
    // Hop-by-Hop and End-to-End Identifier of the first request; also part of the Session-Id.
    uint32_t first_identifier = 1;
  };

  Node(Config config, Hss hss, Transport& transport, EventLog& log);

  void on_connect(LinkId link, Time now);
  void on_message(LinkId link, const Bytes& bytes, Time now);
  // The peer closed the connection or its byte stream is broken.
  void on_disconnect(LinkId link, std::string_view reason);
  // Closes connections that have been silent for idle_timeout.
  void on_tick(Time now);

  // ASR on the connection of the P-CSCF; the Session-Id need not be known.
  Result<void> abort_session(std::string_view session, uint32_t abort_cause);
  // RTR with every public identity of the subscriber.
  Result<void> deregister(std::string_view private_identity, uint32_t reason_code,
                          std::string_view reason_info);
  // From now on every such request gets this result and has no other effect.
  void override_answer(Command command, ResultValue result);
  void clear_override(Command command);
  // DPR; the connection closes with the DPA.
  Result<void> disconnect(std::string_view peer, uint32_t cause);
  // Closes the connection without DPR.
  Result<void> drop(std::string_view peer);

  std::vector<std::string> open_peers() const;
  const Hss& hss() const { return hss_; }
  const Pcf& pcf() const { return pcf_; }

 private:
  struct Link {
    std::string peer;  // Origin-Host; empty until the capabilities exchange is done
    uint32_t application = 0;
    Time last_received;
    std::map<uint32_t, Command> pending;  // our requests, by Hop-by-Hop Identifier
  };

  void on_request(LinkId id, Link& link, const Message& request);
  void on_answer(LinkId id, Link& link, const Message& answer);
  void on_capabilities(LinkId id, Link& link, const Message& request);
  Answer run_application(const Message& request);

  AvpList origin() const;
  Message answer_to(const Message& request) const;
  void send_protocol_error(LinkId id, const Link& link, const Message& request, uint32_t code,
                           const AvpList& failed = {});
  Result<void> send_request(std::string_view peer, Command command, const AvpList& avps);
  void send(LinkId id, const Link& link, const Message& message);
  void close(LinkId id, std::string_view reason);
  LinkId find_link(std::string_view peer) const;         // 0: none
  uint32_t application_of(std::string_view peer) const;  // 0: unknown peer

  Config config_;
  Hss hss_;
  Pcf pcf_;
  Transport& transport_;
  EventLog& log_;
  std::map<LinkId, Link> links_;
  std::map<Command, ResultValue> overrides_;
  uint32_t next_identifier_;
  uint32_t next_session_ = 1;
};

}  // namespace gstack::fake_diameter
