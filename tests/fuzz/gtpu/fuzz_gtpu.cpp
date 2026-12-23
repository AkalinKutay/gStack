// The whole receive path of the codec. The sanitizers watch the memory; the checks below are what a
// caller relies on.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include "common/gtpu/gtpu.h"
#include "common/types.h"

namespace {

using gstack::Errc;
using namespace gstack::gtpu;

void check_indication(std::span<const uint8_t> elements) {
  const auto result = parse_error_indication(elements);
  if (!result) {
    GSTACK_ASSERT(result.error().code == Errc::parse_error);
    return;
  }
  const std::span<const uint8_t> peer = result.value().peer;
  GSTACK_ASSERT(peer.size() == 4 || peer.size() == 16);
  GSTACK_ASSERT(std::greater_equal<>{}(peer.data(), elements.data()) &&
                std::less_equal<>{}(peer.data() + peer.size(), elements.data() + elements.size()));
}

void check(std::span<const uint8_t> datagram) {
  const auto result = parse(datagram);
  if (!result) {
    GSTACK_ASSERT(result.error().code == Errc::parse_error ||
                  result.error().code == Errc::unsupported);
    return;
  }
  const Message& message = result.value();
  if (message.unsupported_extension != 0) {
    GSTACK_ASSERT((message.unsupported_extension & 0x80) != 0 &&
                  message.unsupported_extension != 0x85);
    GSTACK_ASSERT(message.type == MessageType::g_pdu || message.type == MessageType::echo_request);
    return;
  }
  GSTACK_ASSERT(message.header_bytes >= 8 && message.header_bytes % 4 == 0 &&
                message.header_bytes <= datagram.size());
  if (message.session) {
    GSTACK_ASSERT(message.session->qfi < 64 && message.header_bytes >= 16);
    GSTACK_ASSERT(message.session->type == PduType::dl ||
                  (!message.session->rqi && !message.session->ppi));
    GSTACK_ASSERT(!message.session->ppi || *message.session->ppi < 8);
  }
  check_indication(datagram.subspan(message.header_bytes));
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  const std::span<const uint8_t> input(data, size);
  check(input);
  check_indication(input);
  if (size >= 8) {
    // Most mutations break the length field; with the right one they reach the chain.
    std::vector<uint8_t> fitted(input.begin(), input.end());
    fitted[2] = static_cast<uint8_t>((size - 8) >> 8);
    fitted[3] = static_cast<uint8_t>(size - 8);
    check(fitted);
  }
  return 0;
}
