// One packet per iteration, warm caches. Run it pinned: taskset -c <cpu>.

#include <benchmark/benchmark.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "common/gtpu/gtpu.h"

namespace gstack::gtpu {
namespace {

void write_header(benchmark::State& state) {
  std::array<uint8_t, kGPduHeaderBytes> header{};
  uint32_t teid = 0;
  for (auto _ : state) {
    write_g_pdu_header(header, teid++, PduType::dl, 9, 1400);
    benchmark::DoNotOptimize(header.data());
    benchmark::ClobberMemory();
  }
}
BENCHMARK(write_header);

void parse_g_pdu(benchmark::State& state) {
  std::vector<uint8_t> packet(kGPduHeaderBytes + 1400);
  write_g_pdu_header(std::span(packet).first<kGPduHeaderBytes>(), 1, PduType::ul, 9, 1400);
  for (auto _ : state) {
    benchmark::DoNotOptimize(packet.data());
    benchmark::ClobberMemory();
    benchmark::DoNotOptimize(parse(packet));
  }
}
BENCHMARK(parse_g_pdu);

// What a hostile sender can cost: a datagram that is one chain of the shortest headers. 1400 is a
// packet on Ethernet, 9216 a large buffer (ran-protocols.md 9.1), 65500 the longest datagram.
void parse_longest_chain(benchmark::State& state) {
  const auto size = static_cast<size_t>(state.range(0));
  const size_t body = size - 8;
  // Grows after its header is written: g++ takes a vector of run-time size for possibly empty and
  // warns about a null pointer.
  std::vector<uint8_t> packet(12);
  packet[0] = 0x34;
  packet[1] = 0xFF;
  packet[2] = static_cast<uint8_t>(body >> 8);
  packet[3] = static_cast<uint8_t>(body);
  packet[11] = 0x40;
  packet.resize(size);
  for (size_t at = 12; at < packet.size(); at += 4) {
    packet[at] = 1;
    packet[at + 3] = 0x40;
  }
  packet.back() = 0;
  if (!parse(packet)) {
    state.SkipWithError("the chain is not valid");
  }
  for (auto _ : state) {
    benchmark::DoNotOptimize(packet.data());
    benchmark::ClobberMemory();
    benchmark::DoNotOptimize(parse(packet));
  }
}
BENCHMARK(parse_longest_chain)->Arg(1400)->Arg(9216)->Arg(65500);

}  // namespace
}  // namespace gstack::gtpu
