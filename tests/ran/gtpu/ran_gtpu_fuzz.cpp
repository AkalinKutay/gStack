// The N3 port behind a real socket, with blocks so small that datagrams lie in two parts. The codec
// has a target of its own (tests/fuzz/gtpu); here it is about the memory and the state around it.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "common/types.h"
#include "ran/gtpu/n3_port.h"
#include "tests/ran/gtpu/support.h"

namespace {

using namespace gstack;
using namespace gstack::ran;
using namespace gstack::ran::test;

constexpr UeKey kUe{UeIndex{3}, 7};
constexpr uint32_t kDlTeid = 0x00100305, kUlTeid = 0x01020304;
constexpr uint32_t kSmallBlock = 192;  // takes in 76 octets of a datagram

class Sink final : public IN3Sink {
 public:
  void on_error_indication(UeKey ue, PduSessionId session) noexcept override {
    GSTACK_ASSERT(ue == kUe && session == 5);
    ++errors;
  }
  void on_path_failure(const IpAddress&) noexcept override { GSTACK_ASSERT(false); }
  int errors = 0;
};

struct World {
  World() {
    set_up_network();
    port = std::move(make_n3_port({.local_address = ip(kGnb)}, *packets, *large, sink)).value();
  }

  Pool packets{kSmallBlock, 40}, large{9344, 4};
  Sink sink;
  Peer upf;
  std::unique_ptr<IN3Port> port;
};

World& world() {
  static World instance;
  return instance;
}

// What must reach ran-up, read from the datagram without the codec: nullptr if nothing.
void check(std::span<const uint8_t> datagram, std::span<const GtpRxItem> items) {
  GSTACK_ASSERT(items.size() <= 1);
  if (items.empty()) {
    return;
  }
  const GtpRxItem& item = items[0];
  const std::span<const uint8_t> sdu = item.sdu.bytes();
  GSTACK_ASSERT(item.ue == kUe && item.session == 5 && item.qfi < 64 && !sdu.empty());
  GSTACK_ASSERT(datagram.size() >= 16 + sdu.size() && datagram[1] == 0xFF);
  const std::span<const uint8_t> teid = datagram.subspan(4, 4);
  const Bytes expected = be32(kDlTeid);
  GSTACK_ASSERT(std::equal(teid.begin(), teid.end(), expected.begin()));
  // The SDU is the end of the datagram.
  GSTACK_ASSERT(std::equal(sdu.begin(), sdu.end(), datagram.end() - static_cast<long>(sdu.size())));
}

void run(std::span<const uint8_t> datagram) {
  World& w = world();
  GSTACK_ASSERT(w.port->add_tunnel(kUe, 5, {.peer = ip(kUpf), .teid = kUlTeid}, kDlTeid));
  w.sink.errors = 0;
  w.upf.send(datagram);
  std::array<GtpRxItem, 2> items{};
  const size_t n = w.port->receive(items);
  check(datagram, std::span(items).first(n));
  GSTACK_ASSERT(w.sink.errors <= 1);
  GSTACK_ASSERT(w.upf.discard() <= 1);  // at most one answer
  w.port->remove_tunnel(kUe, 5);
}

}  // namespace

extern "C" int LLVMFuzzerInitialize(int*, char***) {
  enter_network();  // before libFuzzer has a second thread
  world();
  return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  const std::span<const uint8_t> input(data, size);
  run(input);
  if (size >= 8) {
    // Most mutations break these: the right length, and a TEID that has a tunnel.
    Bytes fitted(input.begin(), input.end());
    const Bytes length = be16(size - 8), teid = be32(kDlTeid);
    std::copy(length.begin(), length.end(), fitted.begin() + 2);
    run(fitted);
    std::copy(teid.begin(), teid.end(), fitted.begin() + 4);
    run(fitted);
  }
  return 0;
}
