#pragma once

#include <map>
#include <optional>
#include <vector>

#include "core/upf/api.h"
#include "tests/core/fakes/fake_core.h"

namespace gstack::core::fakes {

// User plane without sockets: keeps the rules of every session and applies them to single packets.
// AMBR and MBR are not enforced.
class FakeUserPlane final : public UserPlane {
 public:
  // As seen by the UE.
  struct Packet {
    Ipv4 remote_ip;
    uint8_t protocol = 17;
    uint16_t remote_port = 0, local_port = 0;
    uint32_t size = 100;
  };
  enum class Verdict { passed, buffered, dropped };
  struct ModifyCall {
    UpSessionId id;
    RuleUpdate update;
  };
  struct Delivered {
    UpSessionId id;
    Qfi qfi = 0;
    GtpTunnel gnb;
    Packet packet;
  };

  explicit FakeUserPlane(FakeCore& core) : core_(core) {}
  const SessionRules& rules(UpSessionId id) const;
  GtpTunnel cn_tunnel(UpSessionId id) const;
  size_t session_count() const noexcept { return sessions_.size(); }
  size_t buffered(UpSessionId id) const;

  // The first packet that has to wait is reported from the event queue.
  Verdict downlink(UpSessionId id, const Packet& packet);
  Verdict uplink(UpSessionId id, Qfi qfi, const Packet& packet);
  // The gNB answered with a GTP-U Error Indication; reported from the event queue.
  void receive_error_indication(UpSessionId id);

  Result<UpSessionInfo> establish(const SessionRules& rules) override;
  Result<UpSessionInfo> modify(UpSessionId id, const RuleUpdate& update) override;
  void release(UpSessionId id) override;
  UsageCounters usage(UpSessionId id) const override;
  void set_report_sink(UpReportSink* sink) override { sink_ = sink; }

  size_t max_sessions = 1024;
  std::vector<SessionRules> establish_calls;
  std::vector<ModifyCall> modify_calls;
  std::vector<UpSessionId> release_calls;
  std::vector<Delivered> delivered;  // DL packets sent to the gNB, in order
  Faults establish_faults, modify_faults;

 private:
  struct Waiting {
    Qfi qfi = 0;
    Packet packet;
  };
  struct Session {
    SessionRules rules;
    GtpTunnel cn;
    std::vector<Waiting> buffer;
    UsageCounters usage;
  };
  Session& session(UpSessionId id);
  const Session& session(UpSessionId id) const;
  void check_rules(const SessionRules& rules, std::optional<UpSessionId> own) const;
  void deliver(UpSessionId id, Session& session, const Waiting& waiting);

  FakeCore& core_;
  UpReportSink* sink_ = nullptr;
  std::map<uint32_t, Session> sessions_;
  uint32_t next_id_ = 1;
  uint32_t next_teid_ = 0x1001;
};

// SMF for tests of the user plane.
class FakeUpReportSink final : public UpReportSink {
 public:
  struct DownlinkData {
    UpSessionId id;
    Qfi qfi = 0;
  };

  explicit FakeUpReportSink(FakeCore& core) : core_(core) {}
  void on_downlink_data(UpSessionId id, Qfi qfi) override;
  void on_error_indication(UpSessionId id) override;

  std::vector<DownlinkData> downlink_data;
  std::vector<UpSessionId> error_indications;

 private:
  FakeCore& core_;
};

}  // namespace gstack::core::fakes
