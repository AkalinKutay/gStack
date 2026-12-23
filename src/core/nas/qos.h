#pragma once

#include "core/nas/wire.h"

// Contents of the QoS rules and QoS flow descriptions elements, TS 24.501 V17.18.1 9.11.4.13 and
// 9.11.4.12. The message decoder only checks their length: a mistake inside has its own procedure
// and cause (6.3.2.4, 6.4.1.3), which concerns one rule or one description.
namespace gstack::core::nas {

enum class QosRuleOperation : uint8_t {
  create = 1,
  remove = 2,
  add_filters = 3,
  replace_filters = 4,
  delete_filters = 5,
  modify_without_filters = 6
};
enum class FilterDirection : uint8_t { downlink = 1, uplink = 2, both = 3 };

struct Ipv4Range {
  Ipv4 address, mask{0xFFFFFFFF};
  friend constexpr bool operator==(const Ipv4Range&, const Ipv4Range&) = default;
};
struct Ipv6Range {
  std::array<uint8_t, 16> address{};
  uint8_t prefix_length = 128;
  friend constexpr bool operator==(const Ipv6Range&, const Ipv6Range&) = default;
};
struct PortRange {
  uint16_t low = 0, high = 0;  // equal: a single port
  friend constexpr bool operator==(const PortRange&, const PortRange&) = default;
};
struct TrafficClass {
  uint8_t value = 0, mask = 0;
  friend constexpr bool operator==(const TrafficClass&, const TrafficClass&) = default;
};
// Local is the UE, remote the external network entity.
struct PacketFilter {
  uint8_t id = 0;                                     // 0 to 15
  FilterDirection direction = FilterDirection::both;  // not coded for delete_filters
  bool match_all = false;
  bool ethernet = false;  // has Ethernet components; the decoder checks and drops them
  std::optional<Ipv4Range> remote_ipv4{}, local_ipv4{};
  std::optional<Ipv6Range> remote_ipv6{}, local_ipv6{};
  std::optional<uint8_t> protocol{};
  std::optional<PortRange> local_port{}, remote_port{};
  std::optional<uint32_t> security_parameter_index{};
  std::optional<TrafficClass> traffic_class{};
  std::optional<uint32_t> flow_label{};  // 20 bits
  friend constexpr bool operator==(const PacketFilter&, const PacketFilter&) = default;
};
struct QosRule {
  uint8_t id = 0;  // 1 to 255; 0: not assigned
  QosRuleOperation operation = QosRuleOperation::create;
  bool is_default = false;
  StaticVector<PacketFilter, 15> filters{};
  // Both are mandatory for create and absent for remove; a QFI needs a precedence.
  std::optional<uint8_t> precedence{};
  std::optional<Qfi> qfi{};  // 0: not assigned
  bool segregation = false;  // UE to network, else not coded; needs the QFI octet
};

enum class QosFlowOperation : uint8_t { create = 1, remove = 2, modify = 3 };
struct QosFlowDescription {
  Qfi qfi = 0;  // 0: not assigned
  QosFlowOperation operation = QosFlowOperation::create;
  bool replace_all = false;  // modify only: the parameters replace all previous ones
  std::optional<uint8_t> five_qi{};
  // bit/s; coding rounds up to 1 kbit/s, above 65 Mbit/s by less than 1/2^14.
  std::optional<uint64_t> gfbr_ul{}, gfbr_dl{}, mfbr_ul{}, mfbr_dl{};
  std::optional<uint16_t> averaging_window_ms{};
  std::optional<uint8_t> eps_bearer_id{};  // network to UE; 1 to 15
  friend constexpr bool operator==(const QosFlowDescription&, const QosFlowDescription&) = default;
};

enum class QosParse : uint8_t {
  end,
  ok,
  operation_error,  // #84 syntactical error in the QoS operation
  filter_error      // #45 syntactical errors in packet filter(s)
};

// After an error the fields that were read before it are set (id, operation, is_default) and the
// next call continues with the next rule, unless the lengths do not fit the element.
class QosRuleReader {
 public:
  // Only the UE may leave rule identifier and QFI unassigned, for what it asks to create (6.4.2.2).
  QosRuleReader(Octets contents, Direction from) noexcept : in_(contents), direction_(from) {}
  QosParse next(QosRule&) noexcept;

 private:
  Reader in_;
  Direction direction_;
};
class QosFlowReader {
 public:
  QosFlowReader(Octets contents, Direction from) noexcept : in_(contents), direction_(from) {}
  QosParse next(QosFlowDescription&) noexcept;

 private:
  Reader in_;
  Direction direction_;
};

// Write the value of the element and return its size. From the network an identifier or a QFI of 0
// and two packet filters with one identifier are errors (6.3.2.4 b 5, d 1); the UE sends them for
// what it asks to create.
Result<size_t> encode_qos_rules(std::span<const QosRule>, Direction from, std::span<uint8_t> out);
Result<size_t> encode_qos_flow_descriptions(std::span<const QosFlowDescription>, Direction from,
                                            std::span<uint8_t> out);

}  // namespace gstack::core::nas
