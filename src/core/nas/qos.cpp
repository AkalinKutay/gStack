#include "core/nas/qos.h"

#include "core/nas/bit_rate.h"

namespace gstack::core::nas {
namespace {

// Packet filter component types, table 9.11.4.13.1
enum Component : uint8_t {
  match_all = 0x01,
  remote_ipv4 = 0x10,
  local_ipv4 = 0x11,
  remote_ipv6 = 0x21,
  local_ipv6 = 0x23,
  protocol = 0x30,
  single_local_port = 0x40,
  local_port_range = 0x41,
  single_remote_port = 0x50,
  remote_port_range = 0x51,
  security_parameter_index = 0x60,
  traffic_class = 0x70,
  flow_label = 0x80,
  destination_mac = 0x81,
  source_mac = 0x82,
  c_tag_vid = 0x83,
  s_tag_vid = 0x84,
  c_tag_pcp_dei = 0x85,
  s_tag_pcp_dei = 0x86,
  ethertype = 0x87,
  destination_mac_range = 0x88,
  source_mac_range = 0x89
};

// False if the field was set before: a component may occur only once, and only one of a single port
// and a port range.
template <class T>
bool set_once(std::optional<T>& field, const T& value) noexcept {
  if (field) {
    return false;
  }
  field = value;
  return true;
}

Ipv4Range read_ipv4(Reader& in) noexcept {
  const Ipv4 address{in.u32()};
  return {address, Ipv4{in.u32()}};
}
Ipv6Range read_ipv6(Reader& in) noexcept {
  const auto address = in.array<16>();
  return {address, in.u8()};
}
PortRange read_single_port(Reader& in) noexcept {
  const uint16_t port = in.u16();
  return {port, port};
}
PortRange read_port_range(Reader& in) noexcept {
  const uint16_t low = in.u16();
  return {low, in.u16()};
}
TrafficClass read_traffic_class(Reader& in) noexcept {
  const uint8_t value = in.u8();
  return {value, in.u8()};
}

bool has_ip_component(const PacketFilter& f) noexcept {
  return f.remote_ipv4 || f.local_ipv4 || f.remote_ipv6 || f.local_ipv6 || f.protocol ||
         f.local_port || f.remote_port || f.security_parameter_index || f.traffic_class ||
         f.flow_label;
}

bool read_components(Reader in, PacketFilter& filter) noexcept {
  uint32_t ethernet_seen = 0;  // bit i: type destination_mac + i
  bool non_ip = false;
  if (in.left() == 0) {
    return false;
  }
  while (in.left() > 0) {
    const uint8_t type = in.u8();
    bool valid = true;
    switch (type) {
      case match_all:
        valid = !filter.match_all && filter.direction != FilterDirection::downlink;
        filter.match_all = true;
        break;
      case remote_ipv4:
        valid = set_once(filter.remote_ipv4, read_ipv4(in));
        break;
      case local_ipv4:
        valid = set_once(filter.local_ipv4, read_ipv4(in));
        break;
      case remote_ipv6:
        valid = set_once(filter.remote_ipv6, read_ipv6(in));
        break;
      case local_ipv6:
        valid = set_once(filter.local_ipv6, read_ipv6(in));
        break;
      case protocol:
        valid = set_once(filter.protocol, in.u8());
        break;
      case single_local_port:
        valid = set_once(filter.local_port, read_single_port(in));
        break;
      case local_port_range:
        valid = set_once(filter.local_port, read_port_range(in));
        break;
      case single_remote_port:
        valid = set_once(filter.remote_port, read_single_port(in));
        break;
      case remote_port_range:
        valid = set_once(filter.remote_port, read_port_range(in));
        break;
      case security_parameter_index:
        valid = set_once(filter.security_parameter_index, in.u32());
        break;
      case traffic_class:
        valid = set_once(filter.traffic_class, read_traffic_class(in));
        break;
      case flow_label:
        valid = set_once(filter.flow_label, in.u24() & 0xFFFFF);
        break;
      case destination_mac:
      case source_mac:
      case c_tag_vid:
      case s_tag_vid:
      case c_tag_pcp_dei:
      case s_tag_pcp_dei:
      case ethertype:
      case destination_mac_range:
      case source_mac_range: {
        constexpr std::array<uint8_t, 9> kSize = {6, 6, 2, 2, 1, 1, 2, 12, 12};
        const unsigned index = type - static_cast<unsigned>(destination_mac);
        Reader value(in.octets(kSize[index]));
        if (type == ethertype) {
          const uint16_t ether_type = value.u16();
          non_ip = ether_type != 0x0800 && ether_type != 0x86DD;
        }
        valid = (ethernet_seen >> index & 1U) == 0;
        ethernet_seen |= 1U << index;
        filter.ethernet = true;
        break;
      }
      default:  // reserved; its length is not known
        return false;
    }
    if (!valid || !in.ok()) {
      return false;
    }
  }
  const bool ip = has_ip_component(filter);
  return !(filter.match_all && (ip || filter.ethernet)) && !(non_ip && ip) &&
         !(filter.remote_ipv4 && filter.remote_ipv6) && !(filter.local_ipv4 && filter.local_ipv6);
}

bool can_encode(const PacketFilter& f, bool only_id) noexcept {
  if (f.id > 15) {
    return false;
  }
  if (only_id) {
    return true;
  }
  const auto direction = static_cast<uint8_t>(f.direction);
  return direction >= 1 && direction <= 3 && !f.ethernet && f.match_all != has_ip_component(f) &&
         !(f.match_all && f.direction == FilterDirection::downlink) &&
         !(f.remote_ipv4 && f.remote_ipv6) && !(f.local_ipv4 && f.local_ipv6) &&
         f.flow_label.value_or(0) <= 0xFFFFF;
}

void write_ipv4(Writer& out, Component type, const std::optional<Ipv4Range>& range) noexcept {
  if (range) {
    out.u8(type);
    out.u32(range->address.addr);
    out.u32(range->mask.addr);
  }
}
void write_ipv6(Writer& out, Component type, const std::optional<Ipv6Range>& range) noexcept {
  if (range) {
    out.u8(type);
    out.octets(range->address);
    out.u8(range->prefix_length);
  }
}
void write_ports(Writer& out, Component single, Component range,
                 const std::optional<PortRange>& ports) noexcept {
  if (!ports) {
    return;
  }
  if (ports->low == ports->high) {
    out.u8(single);
    out.u16(ports->low);
  } else {
    out.u8(range);
    out.u16(ports->low);
    out.u16(ports->high);
  }
}

void write_components(Writer& out, const PacketFilter& filter) noexcept {
  if (filter.match_all) {
    out.u8(match_all);
  }
  write_ipv4(out, remote_ipv4, filter.remote_ipv4);
  write_ipv4(out, local_ipv4, filter.local_ipv4);
  write_ipv6(out, remote_ipv6, filter.remote_ipv6);
  write_ipv6(out, local_ipv6, filter.local_ipv6);
  if (filter.protocol) {
    out.u8(protocol);
    out.u8(*filter.protocol);
  }
  write_ports(out, single_local_port, local_port_range, filter.local_port);
  write_ports(out, single_remote_port, remote_port_range, filter.remote_port);
  if (filter.security_parameter_index) {
    out.u8(security_parameter_index);
    out.u32(*filter.security_parameter_index);
  }
  if (filter.traffic_class) {
    out.u8(traffic_class);
    out.u8(filter.traffic_class->value);
    out.u8(filter.traffic_class->mask);
  }
  if (filter.flow_label) {
    out.u8(flow_label);
    out.u24(*filter.flow_label);
  }
}

constexpr bool adds_filters(QosRuleOperation operation) noexcept {
  return operation == QosRuleOperation::create || operation == QosRuleOperation::add_filters ||
         operation == QosRuleOperation::replace_filters;
}
// Number of packet filters that the operation allows
constexpr bool count_fits(QosRuleOperation operation, size_t count) noexcept {
  switch (operation) {
    case QosRuleOperation::create:
    case QosRuleOperation::replace_filters:
      return true;
    case QosRuleOperation::add_filters:
    case QosRuleOperation::delete_filters:
      return count > 0;
    case QosRuleOperation::remove:
    case QosRuleOperation::modify_without_filters:
      return count == 0;
  }
  return false;
}
// Which of precedence and QFI the operation allows
bool tail_fits(const QosRule& rule) noexcept {
  switch (rule.operation) {
    case QosRuleOperation::create:
      return rule.precedence && rule.qfi;
    case QosRuleOperation::remove:
      return !rule.precedence && !rule.qfi;
    default:
      return rule.precedence || !rule.qfi;
  }
}

constexpr uint8_t kDerivedRulePrecedence = 80;  // reserved for them (6.2.5.1.1.3)

}  // namespace

QosParse QosRuleReader::next(QosRule& rule) noexcept {
  if (in_.left() == 0) {
    return QosParse::end;
  }
  rule = {};
  rule.id = in_.u8();
  Reader in(in_.octets(in_.u16()));
  const uint8_t head = in.u8();
  if (!in_.ok() || !in.ok()) {
    return QosParse::operation_error;
  }
  const uint8_t operation = head >> 5;
  rule.is_default = (head & 0x10) != 0;
  const size_t count = head & 0x0F;
  if (operation < 1 || operation > 6) {
    return QosParse::operation_error;
  }
  rule.operation = static_cast<QosRuleOperation>(operation);
  const bool may_be_unassigned =
      direction_ == Direction::ul && rule.operation == QosRuleOperation::create;
  if ((rule.id == 0 && !may_be_unassigned) || !count_fits(rule.operation, count)) {
    return QosParse::operation_error;
  }

  uint32_t ids = 0;
  bool filters_valid = true;
  for (size_t i = 0; i < count; ++i) {
    PacketFilter filter;
    const uint8_t octet = in.u8();
    filter.id = octet & 0x0F;
    if (adds_filters(rule.operation)) {
      const uint8_t direction = octet >> 4 & 3;
      filter.direction = static_cast<FilterDirection>(direction);
      const Reader components(in.octets(in.u8()));
      // The UE sends 0 for the filters it asks to add.
      const bool repeated = direction_ == Direction::dl && (ids >> filter.id & 1U) != 0;
      filters_valid =
          filters_valid && direction != 0 && !repeated && read_components(components, filter);
      ids |= 1U << filter.id;
    }
    if (!in.ok()) {
      return QosParse::operation_error;
    }
    rule.filters.push_back(filter);
  }
  if (in.left() > 0) {
    rule.precedence = in.u8();
  }
  if (in.left() > 0) {
    const uint8_t octet = in.u8();
    rule.segregation = direction_ == Direction::ul && (octet & 0x40) != 0;
    rule.qfi = octet & 0x3F;
  }
  if (!tail_fits(rule) || rule.precedence == kDerivedRulePrecedence ||
      (rule.qfi == 0 && !may_be_unassigned)) {
    return QosParse::operation_error;
  }
  return filters_valid ? QosParse::ok : QosParse::filter_error;
}

Result<size_t> encode_qos_rules(std::span<const QosRule> rules, Direction from,
                                std::span<uint8_t> out) {
  const bool network = from == Direction::dl;
  Writer writer(out);
  for (const QosRule& rule : rules) {
    const auto operation = static_cast<uint8_t>(rule.operation);
    if (operation < 1 || operation > 6 || !count_fits(rule.operation, rule.filters.size()) ||
        !tail_fits(rule) || (rule.segregation && !rule.qfi) || rule.qfi.value_or(0) > 63 ||
        rule.precedence == kDerivedRulePrecedence ||
        (network && (rule.id == 0 || rule.qfi == Qfi{0}))) {
      return Error{Errc::invalid_argument, "QoS rule"};
    }
    writer.u8(rule.id);
    const size_t length_at = writer.size();
    writer.u16(0);
    writer.u8(static_cast<uint32_t>(operation) << 5 | (rule.is_default ? 0x10U : 0U) |
              static_cast<uint32_t>(rule.filters.size()));
    uint32_t ids = 0;
    for (const PacketFilter& filter : rule.filters) {
      const bool only_id = !adds_filters(rule.operation);
      if (!can_encode(filter, only_id) || (network && !only_id && (ids >> filter.id & 1U) != 0)) {
        return Error{Errc::invalid_argument, "packet filter"};
      }
      ids |= 1U << filter.id;
      if (only_id) {
        writer.u8(filter.id);
        continue;
      }
      writer.u8(static_cast<uint32_t>(filter.direction) << 4 | filter.id);
      const size_t filter_length_at = writer.size();
      writer.u8(0);
      write_components(writer, filter);
      // At most 79 octets: IPv6 addresses, protocol, port ranges, SPI, traffic class, flow label
      writer.set_u8(filter_length_at, static_cast<uint32_t>(writer.size() - filter_length_at - 1));
    }
    if (rule.precedence) {
      writer.u8(*rule.precedence);
    }
    if (rule.qfi) {
      writer.u8((rule.segregation && !network ? 0x40U : 0U) | *rule.qfi);
    }
    writer.set_u16(length_at, static_cast<uint32_t>(writer.size() - length_at - 2));
  }
  if (!writer.fits()) {
    return Error{Errc::no_resource, "buffer too small for the QoS rules"};
  }
  return writer.size();
}

namespace {

// Parameter identifiers, table 9.11.4.12.1
enum FlowParameter : uint8_t {
  five_qi = 1,
  gfbr_ul = 2,
  gfbr_dl = 3,
  mfbr_ul = 4,
  mfbr_dl = 5,
  averaging_window = 6,
  eps_bearer_id = 7
};

bool read_parameter(uint8_t id, Reader in, QosFlowDescription& flow) noexcept {
  bool valid = true;
  switch (id) {
    case five_qi: {
      const uint8_t value = in.u8();
      valid = value != 0 && value != 255 && set_once(flow.five_qi, value);
      break;
    }
    case gfbr_ul:
      valid = set_once(flow.gfbr_ul, decode_bit_rate(in));
      break;
    case gfbr_dl:
      valid = set_once(flow.gfbr_dl, decode_bit_rate(in));
      break;
    case mfbr_ul:
      valid = set_once(flow.mfbr_ul, decode_bit_rate(in));
      break;
    case mfbr_dl:
      valid = set_once(flow.mfbr_dl, decode_bit_rate(in));
      break;
    case averaging_window:
      valid = set_once(flow.averaging_window_ms, in.u16());
      break;
    case eps_bearer_id: {
      const auto value = static_cast<uint8_t>(in.u8() >> 4);
      valid = set_once(flow.eps_bearer_id, value);
      break;
    }
    default:  // not supported: discarded
      break;
  }
  return valid && in.ok();
}

// "Any entity receiving a request for 0 kbps in both ... shall consider that as a syntactical
// error"
bool rates_are_zero(const QosFlowDescription& flow) noexcept {
  return flow.mfbr_ul == 0U && flow.mfbr_dl == 0U;
}

void write_rate(Writer& out, FlowParameter id, const std::optional<uint64_t>& rate,
                uint32_t& count) noexcept {
  if (rate) {
    out.u8(id);
    out.u8(3);
    encode_bit_rate(out, *rate);
    ++count;
  }
}

}  // namespace

QosParse QosFlowReader::next(QosFlowDescription& flow) noexcept {
  if (in_.left() == 0) {
    return QosParse::end;
  }
  flow = {};
  flow.qfi = in_.u8() & 0x3F;
  const uint8_t operation = in_.u8() >> 5;
  const uint8_t head = in_.u8();
  const bool e = (head & 0x40) != 0;
  const unsigned count = head & 0x3F;
  bool valid = operation >= 1 && operation <= 3;
  if (valid) {
    flow.operation = static_cast<QosFlowOperation>(operation);
    flow.replace_all = e && flow.operation == QosFlowOperation::modify;
    const bool removes = flow.operation == QosFlowOperation::remove;
    valid = removes ? !e && count == 0
                    : count != 0 && (e || flow.operation == QosFlowOperation::modify);
    valid = valid && (flow.qfi != 0 ||
                      (direction_ == Direction::ul && flow.operation == QosFlowOperation::create));
  }
  for (unsigned i = 0; i < count; ++i) {
    const uint8_t id = in_.u8();
    const Reader contents(in_.octets(in_.u8()));
    valid = in_.ok() && read_parameter(id, contents, flow) && valid;
  }
  if (!in_.ok() || !valid || rates_are_zero(flow)) {
    return QosParse::operation_error;
  }
  return QosParse::ok;
}

Result<size_t> encode_qos_flow_descriptions(std::span<const QosFlowDescription> flows,
                                            Direction from, std::span<uint8_t> out) {
  Writer writer(out);
  for (const QosFlowDescription& flow : flows) {
    const auto operation = static_cast<uint8_t>(flow.operation);
    writer.u8(flow.qfi);
    writer.u8(static_cast<uint32_t>(operation) << 5);
    const size_t count_at = writer.size();
    writer.u8(0);
    uint32_t count = 0;
    if (flow.five_qi) {
      writer.u8(five_qi);
      writer.u8(1);
      writer.u8(*flow.five_qi);
      ++count;
    }
    write_rate(writer, gfbr_ul, flow.gfbr_ul, count);
    write_rate(writer, gfbr_dl, flow.gfbr_dl, count);
    write_rate(writer, mfbr_ul, flow.mfbr_ul, count);
    write_rate(writer, mfbr_dl, flow.mfbr_dl, count);
    if (flow.averaging_window_ms) {
      writer.u8(averaging_window);
      writer.u8(2);
      writer.u16(*flow.averaging_window_ms);
      ++count;
    }
    if (flow.eps_bearer_id) {
      writer.u8(eps_bearer_id);
      writer.u8(1);
      writer.u8(static_cast<uint32_t>(*flow.eps_bearer_id) << 4);
      ++count;
    }
    const bool e = flow.operation == QosFlowOperation::create || flow.replace_all;
    if (operation < 1 || operation > 3 || flow.qfi > 63 ||
        (flow.qfi == 0 && from == Direction::dl) || rates_are_zero(flow) ||
        (count == 0) != (flow.operation == QosFlowOperation::remove) ||
        (flow.replace_all && flow.operation != QosFlowOperation::modify) ||
        flow.five_qi == uint8_t{0} || flow.five_qi == uint8_t{255} ||
        flow.eps_bearer_id.value_or(0) > 15) {
      return Error{Errc::invalid_argument, "QoS flow description"};
    }
    writer.set_u8(count_at, (e ? 0x40U : 0U) | count);
  }
  if (!writer.fits()) {
    return Error{Errc::no_resource, "buffer too small for the QoS flow descriptions"};
  }
  return writer.size();
}

}  // namespace gstack::core::nas
