// Input: an octet that selects the decoder, then the PDU. Beyond the sanitizers it checks that
// every decoded message has a coding that decodes to the same coding again, and runs the readers of
// the element contents that the message decoder leaves to the procedures.

#include <cstdio>
#include <cstdlib>

#include "core/nas/codec.h"
#include "core/nas/qos.h"

namespace gstack::core::nas {
namespace {

[[noreturn]] void fail(const char* what, const char* message) {
  std::fprintf(stderr, "%s: %s\n", message, what);
  std::abort();
}

void read_rules(Octets contents, Direction from) {
  QosRuleReader reader(contents, from);
  static QosRule rule;
  static Bytes out(1 << 17);
  for (QosParse result = reader.next(rule); result != QosParse::end; result = reader.next(rule)) {
    bool ethernet = false;
    for (const PacketFilter& filter : rule.filters) {
      ethernet = ethernet || filter.ethernet;
    }
    if (result != QosParse::ok || ethernet) {
      continue;
    }
    const Result<size_t> size = encode_qos_rules({&rule, 1}, from, out);
    if (!size) {
      fail("the rule has no coding", "QoS rules");
    }
    QosRuleReader again(BytesView(out).first(size.value()), from);
    if (again.next(rule) != QosParse::ok || again.next(rule) != QosParse::end) {
      fail("the coding is not a rule", "QoS rules");
    }
  }
}
void read_flows(Octets contents, Direction from) {
  QosFlowReader reader(contents, from);
  QosFlowDescription flow;
  std::array<uint8_t, 64> out{};
  for (QosParse result = reader.next(flow); result != QosParse::end; result = reader.next(flow)) {
    // Without the parameters that the decoder discards nothing may be left to encode.
    const bool empty = !flow.five_qi && !flow.gfbr_ul && !flow.gfbr_dl && !flow.mfbr_ul &&
                       !flow.mfbr_dl && !flow.averaging_window_ms && !flow.eps_bearer_id;
    if (result != QosParse::ok || (empty && flow.operation != QosFlowOperation::remove)) {
      continue;
    }
    const Result<size_t> size = encode_qos_flow_descriptions({&flow, 1}, from, out);
    QosFlowDescription second;
    if (!size ||
        QosFlowReader(BytesView(out).first(size.value()), from).next(second) != QosParse::ok) {
      fail("no stable coding", "QoS flow descriptions");
    }
  }
}

void read_contents(const auto& message, Direction direction) {
  if constexpr (requires { message.pco; }) {
    if (message.pco) {
      PcoReader reader(*message.pco, direction);
      PcoUnit unit;
      while (reader.next(unit)) {
      }
      if (!reader.ok()) {
        fail("incomplete PCO unit", "PCO");
      }
    }
  }
  if constexpr (requires { *message.requested_qos_rules; }) {
    read_rules(message.requested_qos_rules.value_or(Octets{}), direction);
    read_flows(message.requested_qos_flow_descriptions.value_or(Octets{}), direction);
  }
  if constexpr (requires { *message.authorized_qos_flow_descriptions; }) {
    read_flows(message.authorized_qos_flow_descriptions.value_or(Octets{}), direction);
    if constexpr (requires {
                    *message.cause;
                    message.authorized_qos_rules.value_or(Octets{});
                  }) {
      read_rules(message.authorized_qos_rules.value_or(Octets{}), direction);
    } else {
      read_rules(message.authorized_qos_rules, direction);
    }
  }
}

template <class Message>
void check(Decoded<Message> (*decode)(BytesView) noexcept, BytesView pdu, Direction direction) {
  static Bytes first(1 << 18);
  static Bytes second(1 << 18);
  const Decoded<Message> decoded = decode(pdu);
  static_cast<void>(network_reaction(decoded.error));
  if (!decoded) {
    return;
  }
  std::visit(
      [&](const auto& message) {
        using Type = std::remove_cvref_t<decltype(message)>;
        read_contents(message, direction);
        const Result<size_t> size = encode(message, first);
        if (!size) {
          fail(size.error().message.c_str(), Type::kInfo.name);
        }
        const BytesView coded = BytesView(first).first(size.value());
        const Decoded<Message> again = decode(coded);
        const Type* const repeated = again ? std::get_if<Type>(&*again.message) : nullptr;
        if (repeated == nullptr || !again.ignored.empty()) {
          fail("its coding does not decode", Type::kInfo.name);
        }
        const Result<size_t> repeated_size = encode(*repeated, second);
        if (!repeated_size ||
            !std::equal(coded.begin(), coded.end(), second.begin(),
                        second.begin() + static_cast<ptrdiff_t>(repeated_size.value()))) {
          fail("the coding is not stable", Type::kInfo.name);
        }
      },
      *decoded.message);
}

}  // namespace
}  // namespace gstack::core::nas

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  using namespace gstack::core;
  using namespace gstack::core::nas;
  if (size == 0) {
    return 0;
  }
  const BytesView pdu(data + 1, size - 1);
  switch (data[0] % 4) {
    case 0:
      check(decode_uplink_mm, pdu, Direction::ul);
      break;
    case 1:
      check(decode_downlink_mm, pdu, Direction::dl);
      break;
    case 2:
      check(decode_uplink_sm, pdu, Direction::ul);
      break;
    default:
      check(decode_downlink_sm, pdu, Direction::dl);
      break;
  }
  return 0;
}
