// The two calls of ran-up per batch, over the loopback device in a network of its own. An iteration
// is one packet; the time of the other end is not counted. Run it pinned: taskset -c <cpu>.

#include <benchmark/benchmark.h>
#include <sys/socket.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <vector>

#include "ran/gtpu/n3_port.h"
#include "tests/ran/gtpu/support.h"

namespace gstack::ran {
namespace {

using namespace test;
using Clock = std::chrono::steady_clock;

constexpr size_t kBatch = 32;
constexpr UeKey kUe{UeIndex{3}, 7};
constexpr uint32_t kDlTeid = 0x00100305;

class NoSink final : public IN3Sink {
 public:
  void on_error_indication(UeKey, PduSessionId) noexcept override { std::abort(); }
  void on_path_failure(const IpAddress&) noexcept override { std::abort(); }
};

struct Link {
  Link() {
    static const bool ready = [] {
      enter_network();
      set_up_network();
      return true;
    }();
    benchmark::DoNotOptimize(ready);
    upf = std::make_unique<Peer>();
    port = std::move(make_n3_port({.local_address = ip(kGnb)}, *packets, *large, sink)).value();
    if (!port->add_tunnel(kUe, 5, {.peer = ip(kUpf), .teid = 1}, kDlTeid)) {
      std::abort();
    }
  }

  Pool packets{2304, 256}, large{9344, 1};
  NoSink sink;
  std::unique_ptr<Peer> upf;
  std::unique_ptr<IN3Port> port;
};

double seconds_since(Clock::time_point start) {
  return std::chrono::duration<double>(Clock::now() - start).count();
}

void receive(benchmark::State& state) {
  Link link;
  const Bytes packet = dl_g_pdu(kDlTeid, 9, pattern(static_cast<size_t>(state.range(0))));
  std::array<GtpRxItem, kBatch> items{};
  while (state.KeepRunningBatch(kBatch)) {
    for (size_t i = 0; i < kBatch; ++i) {
      link.upf->send(packet);
    }
    const auto start = Clock::now();
    const size_t n = link.port->receive(items);
    state.SetIterationTime(seconds_since(start));
    if (n != kBatch) {
      state.SkipWithError("packets are missing");
      break;
    }
    for (GtpRxItem& item : items) {
      item.sdu.reset();
    }
  }
}
BENCHMARK(receive)->Arg(100)->Arg(1400)->UseManualTime();

// With everything that the kernel does until the packet is in the socket of the other end
void send(benchmark::State& state) {
  Link link;
  const BufferPtr sdu = link.packets.buffer(pattern(static_cast<size_t>(state.range(0))), 128);
  const std::vector<GtpTxItem> items(
      kBatch, {kUe, 5, 9, BufferView(sdu, 0, static_cast<uint32_t>(state.range(0)))});
  while (state.KeepRunningBatch(kBatch)) {
    const auto start = Clock::now();
    link.port->send(items);
    state.SetIterationTime(seconds_since(start));
    if (link.upf->discard() != kBatch) {
      state.SkipWithError("packets are missing");
      break;
    }
  }
}
BENCHMARK(send)->Arg(100)->Arg(1400)->UseManualTime();

}  // namespace
}  // namespace gstack::ran
