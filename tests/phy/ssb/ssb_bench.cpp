// Time and core cycles of one SS/PBCH block with its coding. phy.md 5.4 allows 42 000 cycles, 20 us
// at 2.1 GHz.

#include <benchmark/benchmark.h>

#include <cstdint>
#include <optional>

#include "phy/downlink/ssb.h"
#include "tests/phy/ldpc_encoder/cycle_counter.h"

namespace gstack::phy {
namespace {

void ssb(benchmark::State& state) {
  // The 40 MHz cell of phy.md 1.3: center 632628, GSCN 7839.
  constexpr uint32_t kMib = 0x01C604;  // k_SSB = 12, CORESET 0 index 12
  ConfigRequest cell{};
  cell.phys_cell_id = 41;
  cell.dl_carrier_center_arfcn = 632628;
  cell.ssb_arfcn = 632640;
  cell.carrier_n_rb = 106;
  cell.dmrs_type_a_position = 2;
  cell.ssb = {.period_ms = 20,
              .position_bitmap = 0x80,
              .half_frame = 0,
              .offset_to_point_a = 86,
              .k_ssb = 12,
              .mib = kMib,
              .pss_offset_db = 0};
  const std::optional<SsbEncoder> encoder = SsbEncoder::create(cell);
  if (!encoder) {
    state.SkipWithError("invalid cell");
    return;
  }
  ResourceGrid grid(1, 106);
  uint16_t sfn = 0;
  test::run_and_count(state, 1, [&] {
    encoder->encode({.hsfn = 0, .sfn = sfn, .slot = 0}, kMib, grid);
    benchmark::ClobberMemory();
    sfn = static_cast<uint16_t>((sfn + 2) % 1024);
  });
}
BENCHMARK(ssb);

}  // namespace
}  // namespace gstack::phy
