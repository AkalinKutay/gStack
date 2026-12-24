#include <benchmark/benchmark.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "ran/mac/pdu/dl_pdu.h"
#include "ran/mac/pdu/ul_pdu.h"

namespace gstack::ran {
namespace {

// A TB with SDUs of one size, a C-RNTI CE and a Long BSR
std::vector<uint8_t> ul_pdu(size_t tb_bytes, size_t sdu_bytes) {
  std::vector<uint8_t> pdu;
  while (pdu.size() + sdu_with_subheader(sdu_bytes) + 8 <= tb_bytes) {
    if (sdu_bytes < 256) {
      pdu.insert(pdu.end(), {4, static_cast<uint8_t>(sdu_bytes)});
    } else {
      pdu.insert(pdu.end(),
                 {0x44, static_cast<uint8_t>(sdu_bytes >> 8), static_cast<uint8_t>(sdu_bytes)});
    }
    pdu.insert(pdu.end(), sdu_bytes, 0x5A);
  }
  pdu.insert(pdu.end(), {58, 0x46, 0x01, 62, 3, 0b11, 20, 30, 63});
  return pdu;
}

// What ran-slot does with every PDU: the CEs first, then the SDUs. 14081 octets is the largest TB;
// SDUs of 0 octets are the worst that a UE can send.
void read_ul_pdu(benchmark::State& state) {
  const std::vector<uint8_t> pdu = ul_pdu(14081, static_cast<size_t>(state.range(0)));
  for (auto _ : state) {
    const UlControl control = read_ul_control(pdu);
    benchmark::DoNotOptimize(&control);
    UlPduReader reader(pdu);
    uint32_t sum = 0;
    for (UlSubPdu sub{}; reader.next(sub);) {
      sum += sub.offset + sub.len;
    }
    benchmark::DoNotOptimize(sum);
  }
}
BENCHMARK(read_ul_pdu)->Arg(1400)->Arg(60)->Arg(0);

// The part of the writer: the SDUs are in place already. 13062 octets is the largest DL TB.
void write_dl_pdu(benchmark::State& state) {
  const auto sdu_bytes = static_cast<size_t>(state.range(0));
  std::vector<uint8_t> tb(13062);
  for (auto _ : state) {
    DlPduWriter writer(tb);
    benchmark::DoNotOptimize(writer.add_timing_advance(0, 31));
    while (writer.sdu_space().size() >= sdu_bytes) {
      writer.commit_sdu(4, sdu_bytes);
    }
    writer.finish();
    benchmark::ClobberMemory();
  }
}
BENCHMARK(write_dl_pdu)->Arg(1400)->Arg(60);

}  // namespace
}  // namespace gstack::ran
