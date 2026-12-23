#pragma once

#include "core/types.h"

namespace gstack::core {

using UpSessionId = Id<struct UpSessionTag, uint32_t>;
struct Pdr {
  uint16_t id = 0;           // unique in the session
  uint8_t precedence = 255;  // the lowest value is tried first
  Direction direction = Direction::ul;
  Qfi qfi = 0;          // UL: expected, DL: marked
  SdfFilter filter;     // all 0: matches
  uint16_t qer_id = 0;  // every PDR has a QER; 0 is not an id but a missing assignment
};
struct Qer {
  uint16_t id = 0;                  // from 1
  bool session_ambr = false;        // non-GBR: the bucket of the session
  std::optional<BitRates> mbr;      // SDF, both directions
  std::optional<uint64_t> mfbr_dl;  // QERs of one QFI share the bucket
  bool ul_open = true, dl_open = true;
};
enum class DlAction : uint8_t { forward, buffer, drop };
// FAR
struct DlForwarding {
  DlAction action = DlAction::buffer;
  GtpTunnel gnb;  // only with forward
};
struct SessionRules {
  uint8_t dnn_index = 0;  // order of dnns[]: TUN and UE IP table
  Ipv4 ue_ip;
  BitRates session_ambr;
  std::vector<Pdr> pdrs;
  std::vector<Qer> qers;
  DlForwarding dl;
};
// Applied as one command.
struct RuleUpdate {
  std::optional<BitRates> session_ambr;
  std::vector<Pdr> put_pdrs;  // new, or replaces the one with the same id
  std::vector<Qer> put_qers;
  std::vector<uint16_t> remove_pdrs, remove_qers;
  std::optional<DlForwarding> dl;  // forward: the buffer is emptied in order
  bool new_ul_teid = false;        // the gNB released the session (core-network.md 7.4)
  bool drop_buffer = false;
};
struct UpSessionInfo {
  UpSessionId id;
  GtpTunnel cn;  // UL TEID, n3.address
};
struct UsageCounters {
  uint64_t ul_packets = 0, ul_bytes = 0, dl_packets = 0, dl_bytes = 0, dropped = 0;
};
// Called from the EventQueue
class UpReportSink {
 public:
  virtual ~UpReportSink() = default;
  virtual void on_downlink_data(UpSessionId, Qfi) = 0;  // first packet in the buffer
  virtual void on_error_indication(UpSessionId) = 0;    // the gNB does not know the TEID
};
// N4 session model; called by the SMF on core-ctrl
class UserPlane {
 public:
  virtual ~UserPlane() = default;
  // no_resource: no TEID or session left
  virtual Result<UpSessionInfo> establish(const SessionRules&) = 0;
  virtual Result<UpSessionInfo> modify(UpSessionId, const RuleUpdate&) = 0;
  virtual void release(UpSessionId) = 0;
  virtual UsageCounters usage(UpSessionId) const = 0;
  virtual void set_report_sink(UpReportSink*) = 0;
};

}  // namespace gstack::core
