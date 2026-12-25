// The heaviest UL slots, separately for the two threads. docs/phy.md 5.4 gives l1-rx 130 us for the
// OFDM symbols and 150 us for PRACH on an E core at 1.5 GHz, 195 and 225 thousand cycles; and l1-ul
// on a P core at 2.1 GHz 80 us for the PUSCHs and 10 us for every UCI, 60 us for the rate
// dematching of a first transmission, 27 us for the others and 30 us for the end of a TB. Half of
// it at 20 MHz, except for the UCI.
//
//   taskset -c 10 phy_processor_ul_bench --benchmark_filter=l1_rx
//   taskset -c 2 phy_processor_ul_bench --benchmark_filter=l1_ul

#include <benchmark/benchmark.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <utility>
#include <vector>

#include "common/buffer/buffer_ptr.h"
#include "common/exec/executor.h"
#include "phy/crc/crc.h"
#include "phy/processor/ul_decoding.h"
#include "phy/processor/ul_front_end.h"
#include "phy/processor/ul_intake.h"
#include "tests/phy/backend/messages_from_vectors.h"
#include "tests/phy/ldpc_encoder/cycle_counter.h"
#include "tests/phy/processor_ul/uplink_rig.h"
#include "tests/phy/pusch/pusch_chain.h"
#include "tests/phy/pusch/pusch_pdus.h"
#include "tests/phy/pusch/pusch_transmitter.h"

namespace gstack::phy {
namespace {

using test::run_and_count;
using test::UlSurroundings;

ConfigRequest make_cell(int64_t n_rb) {
  ConfigRequest cell =
      backend::make_cell({.n_rb = static_cast<uint16_t>(n_rb), .offset_to_carrier = 5});
  cell.max_ue = 32;
  return cell;
}

// --- l1-rx ---------------------------------------------------------------------------------------

// A slot of noise, its request and that of the next one. Arguments: RBs, PRACH.
void l1_rx_slot(benchmark::State& state) {
  UlSurroundings around(make_cell(state.range(0)));
  std::vector<ResourceGrid> grids(kUlGrids, ResourceGrid(1, static_cast<size_t>(state.range(0))));
  UlIntake intake(around.options(), around.ports(), around.rings, grids);
  GSTACK_ASSERT(around.rings.grid_free.try_push(0));
  std::mt19937 random(1);
  std::normal_distribution<float> noise(0, 300);
  for (cs16& sample : around.rx_samples) {
    sample = {static_cast<int16_t>(noise(random)), static_cast<int16_t>(noise(random))};
  }
  around.control(L1Control::Type::Config);
  around.control(L1Control::Type::Start);
  UlSlotJob job{};
  while (intake.serve()) {
  }
  while (around.rings.ul_job.try_pop(job)) {
  }
  UlTtiRequest request = UlSurroundings::request(8);
  if (state.range(1) != 0) {
    request.prach.push_back(
        {.format = kPrachFormatA2, .start_symbol = 9, .n_occasions_time = 1, .fd_occasion = 0});
  }
  int64_t period = 0;
  run_and_count(state, 14, [&] {
    period += 10;
    request.slot = slot_point(period + 9);
    request.pusch_due = request.slot + 5;
    around.set_time(period + 9, 400);
    around.write(request);
    around.tell_slot(period + 9);
    while (intake.serve()) {
    }
    GSTACK_ASSERT(around.rings.ul_job.try_pop(job) && job.type == UlSlotJob::Type::Slot);
    GSTACK_ASSERT(around.rings.grid_free.try_push(job.grid));
    for (PhyIndication x{}; around.ind_rx.try_pop(x);) {
    }
  });
}
BENCHMARK(l1_rx_slot)->ArgNames({"rb", "prach"})->ArgsProduct({{51, 106}, {0, 1}});

// --- l1-ul ---------------------------------------------------------------------------------------

// Takes the jobs and ends them all at once, right or wrong, without any decoding.
class IdleDecoder final : public UlLdpcBackEnd, public LdpcDecoder {
 public:
  LdpcDecoder& decoder() noexcept override { return *this; }
  void set_busy(const UlBusyWindows&) noexcept override {}
  void report() noexcept override {}
  bool submit(LdpcJob& job) noexcept override {
    jobs_.push_back(&job);
    return true;
  }
  bool fits(std::span<const UlPlanSlot>, bool) const noexcept override { return true; }
  void finish(CbStatus status) {
    for (LdpcJob* const job : jobs_) {
      for (LdpcCodeBlock& block : job->cbs) {
        block.status = status;
      }
      job->cbs_left.store(0);
      GSTACK_ASSERT(job->completion->execute(job->on_done, 0));
    }
    jobs_.clear();
  }

 private:
  std::vector<LdpcJob*> jobs_;
};

enum Load : int64_t {
  kFull,   // one PUSCH, 256QAM with 948/1024
  kHeavy,  // eight of them in 12 symbols, and 32 PUCCHs of format 2 in the last two
};

struct Slot {
  Slot(const ConfigRequest& cell, Load load) : grid(1, cell.carrier_n_rb) {
    const PuschCell& pusch_cell = cell.carrier_n_rb == 51 ? test::kCell : test::kCell40;
    std::mt19937_64 random(1);
    request = UlSurroundings::request(8);
    const uint16_t n_pusch = load == kFull ? 1 : 8;
    const auto width = static_cast<uint16_t>(cell.carrier_n_rb / n_pusch);
    ResourceGrid sent(1, cell.carrier_n_rb);
    for (uint16_t i = 0; i < n_pusch; ++i) {
      PuschPdu pdu = test::make_pdu(
          {.start_vrb = static_cast<uint16_t>(i * width),
           .n_rb = width,
           .qam_order = 8,
           .code_rate_x10240 = 9'480,
           .n_symbols = static_cast<uint8_t>(load == kFull ? 14 : 12),
           .dmrs_symbol_mask = load == kFull ? test::mask({2, 11}) : test::mask({2, 9}),
           .carrier_n_rb = cell.carrier_n_rb});
      pdu.harq_id = static_cast<uint8_t>(i);
      const std::vector<uint8_t> tb = test::random_tb(random, pdu);
      add(sent, test::transmit(pusch_cell, 8, pdu, tb, {}).grid);
      request.pusch.push_back(pdu);
      tbs.push_back(tb);
    }
    for (uint16_t i = 0; load == kHeavy && i < kMaxPucch; ++i) {
      PucchPdu pdu{};
      pdu.format = 2;
      pdu.rnti = static_cast<uint16_t>(0x5000 + i);
      pdu.bwp_start_crb = 5;
      pdu.bwp_size = cell.carrier_n_rb;
      // On 20 MHz two UEs share their blocks, which the time does not depend on.
      pdu.start_prb = static_cast<uint16_t>(2 * i % (cell.carrier_n_rb - 2));
      pdu.n_rb = 2;
      pdu.start_symbol = 12;
      pdu.n_symbols = 2;
      pdu.harq_bits = 4;
      pdu.csi1_bits = 5;
      request.pucch.push_back(pdu);
    }
    std::normal_distribution<float> noise(0, 0.01F);
    for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
      for (size_t k = 0; k < grid.n_subcarriers(); ++k) {
        grid.symbol(0, l)[k] = sent.symbol(0, l)[k] + cf32{noise(random), noise(random)};
      }
    }
  }
  static void add(ResourceGrid& to, const ResourceGrid& from) {
    for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
      for (size_t k = 0; k < to.n_subcarriers(); ++k) {
        to.symbol(0, l)[k] += from.symbol(0, l)[k];
      }
    }
  }

  UlTtiRequest request;
  std::vector<std::vector<uint8_t>> tbs;
  ResourceGrid grid;
};

struct Decoding {
  explicit Decoding(const ConfigRequest& cell)
      : around(cell, {.tb_ul_blocks = 256}),
        context(cell),
        limits{.max_ue = 32, .max_ul_harq = 16, .max_carrier_n_rb = cell.carrier_n_rb},
        soft(HarqBuffer::required_bytes(limits)),
        ports(around.ports()),
        harq(limits, soft, ports.tb_ul),
        indications(ports.ind_ul),
        front_end(around.options(), harq, indications),
        decoding(decoder, completions, harq, indications, around.clock) {
    ports.tb_ul.bind_owner();
    front_end.configure(context);
    decoding.configure(context);
  }
  ~Decoding() { harq.release_all(); }
  void drain() {
    for (PhyIndication x{}; around.ind_ul.try_pop(x);) {
      if (x.type == PhyIndication::Type::RxData) {
        BufferPtr::adopt(x.rx_data.tb).reset();
      }
    }
  }

  UlSurroundings around;
  CellContext context;
  HarqBuffer::Limits limits;
  AlignedVector<std::byte> soft;
  L1Ports ports;
  HarqBuffer harq;
  UlIndications indications;
  Notifier wake{0};
  SerialExecutor completions{1, wake};
  IdleDecoder decoder;
  UlFrontEnd front_end;
  UlDecoding decoding;
};

// PUCCH and PUSCH up to the UCI. Arguments: RBs, Load.
void l1_ul_front_end(benchmark::State& state) {
  const ConfigRequest cell = make_cell(state.range(0));
  const auto ul = std::make_unique<Decoding>(cell);
  const Slot slot(cell, static_cast<Load>(state.range(1)));
  size_t n_found = 0;
  run_and_count(state, 1, [&] {
    n_found = ul->front_end.receive(slot.request, slot.grid).size();
    ul->drain();
  });
  if (n_found != slot.request.pusch.size()) {
    state.SkipWithError("a PUSCH was not found");
  }
}
BENCHMARK(l1_ul_front_end)->ArgNames({"rb", "heavy"})->ArgsProduct({{51, 106}, {kFull, kHeavy}});

// Plan together with a next slot of the same load, rate dematching of all TBs and submission. The
// processes take turns, and all soft buffers together are larger than the last level cache.
// Arguments: RBs, Load, new_data.
void l1_ul_decode(benchmark::State& state) {
  const ConfigRequest cell = make_cell(state.range(0));
  const auto ul = std::make_unique<Decoding>(cell);
  Slot slot(cell, static_cast<Load>(state.range(1)));
  FoundPuschs found = ul->front_end.receive(slot.request, slot.grid);
  ul->drain();
  UlTtiRequest next = slot.request;
  next.slot = slot_point(9);
  next.pusch_due = slot_point(14);
  const bool new_data = state.range(2) != 0;
  size_t n = 0;
  const auto run = [&] {
    ++n;
    for (size_t i = 0; i < found.size(); ++i) {
      PuschPdu& pdu = slot.request.pusch[i];
      pdu.rnti = static_cast<uint16_t>(0x4601 + n % 32);
      pdu.harq_id = static_cast<uint8_t>(i + 8 * (n / 32 % 2));
      pdu.new_data = new_data;
    }
    const ComingSlot coming{.request = &next, .puschs = ul->front_end.examine(next)};
    ul->decoding.decode(slot.request, found, &coming, 0);
    ul->decoder.finish(CbStatus::CrcFail);
    ul->decoding.collect();
    ul->drain();
  };
  for (int i = 0; i < 64; ++i) {
    run();  // every process has a record
  }
  run_and_count(state, 1, run);
}
BENCHMARK(l1_ul_decode)
    ->ArgNames({"rb", "heavy", "new"})
    ->ArgsProduct({{51, 106}, {kFull, kHeavy}, {0, 1}});

// From the ends of the jobs to the last RxData, all TBs right. Arguments: RBs, Load.
void l1_ul_report(benchmark::State& state) {
  const ConfigRequest cell = make_cell(state.range(0));
  const auto ul = std::make_unique<Decoding>(cell);
  const Slot slot(cell, static_cast<Load>(state.range(1)));
  const FoundPuschs found = ul->front_end.receive(slot.request, slot.grid);
  ul->drain();
  std::vector<double> times;
  for (auto _ : state) {
    state.PauseTiming();
    ul->decoding.decode(slot.request, found, nullptr, 0);
    for (size_t i = 0; i < slot.tbs.size(); ++i) {
      std::vector<uint8_t> tb = slot.tbs[i];
      const uint32_t parity = crc(CrcType::Crc24A, tb.data(), 8 * tb.size());
      for (const int shift : {16, 8, 0}) {
        tb.push_back(static_cast<uint8_t>(parity >> shift));
      }
      const PuschPdu& pdu = slot.request.pusch[i];
      std::ranges::copy(tb, ul->harq.find(pdu.rnti, pdu.harq_id)->tb.bytes().begin());
    }
    ul->decoder.finish(CbStatus::Ok);
    state.ResumeTiming();
    const auto begin = std::chrono::steady_clock::now();
    ul->decoding.collect();
    const std::chrono::duration<double, std::nano> time = std::chrono::steady_clock::now() - begin;
    times.push_back(time.count());
    state.PauseTiming();
    ul->drain();
    state.ResumeTiming();
  }
  const auto median = times.begin() + static_cast<ptrdiff_t>(times.size() / 2);
  std::nth_element(times.begin(), median, times.end());
  state.counters["cycles"] = *median / test::ns_per_cycle();
}
BENCHMARK(l1_ul_report)->ArgNames({"rb", "heavy"})->ArgsProduct({{51, 106}, {kFull, kHeavy}});

}  // namespace
}  // namespace gstack::phy
