// Time and core cycles of the CSI-RS of one slot: two symbols of TRS over the
// carrier. Argument: RBs.

#include <benchmark/benchmark.h>

#include <cstdint>
#include <optional>

#include "phy/downlink/csi_rs.h"
#include "tests/phy/ldpc_encoder/cycle_counter.h"

namespace gstack::phy {
namespace {

void trs_slot(benchmark::State& state) {
  const auto n_rb = static_cast<uint16_t>(state.range(0));
  ConfigRequest cell{};
  cell.carrier_n_rb = n_rb;
  for (const uint8_t l0 : {uint8_t{4}, uint8_t{8}}) {
    cell.periodic_csi_rs.push_back({.pdu = {.start_crb = 0,
                                            .n_rb = n_rb,
                                            .type = kCsiRsTracking,
                                            .row = 1,
                                            .freq_bitmap = 1,
                                            .l0 = l0,
                                            .l1 = 0,
                                            .cdm_type = kCdmNone,
                                            .density = kDensityThree,
                                            .scrambling_id = 500,
                                            .power_offset_db = 3},
                                    .period_slots = 40,
                                    .offset_slots = 5});
  }
  const std::optional<CsiRsGenerator> generator = CsiRsGenerator::create(cell);
  if (!generator) {
    state.SkipWithError("invalid cell");
    return;
  }
  ResourceGrid grid(1, n_rb);
  test::run_and_count(state, 1, [&] {
    generator->write_periodic({.hsfn = 0, .sfn = 0, .slot = 5}, grid);
    benchmark::ClobberMemory();
  });
}
BENCHMARK(trs_slot)->Arg(51)->Arg(106);

}  // namespace
}  // namespace gstack::phy
