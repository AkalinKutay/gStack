#include <benchmark/benchmark.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <vector>

#include "ran/mac/harq/harq.h"
#include "ran/mac/sched/grid/cell_layout.h"
#include "ran/mac/sched/grid/dl_grid.h"
#include "ran/mac/sched/grid/ul_grid.h"
#include "ran/mac/sched/pdcch/pdcch_allocator.h"
#include "ran/mac/sched/pucch/pucch_allocator.h"
#include "tests/ran/grid/test_cell.h"

namespace gstack::ran {
namespace {

constexpr HarqTb kTb{.size_bytes = 1000,
                     .ldpc_base_graph = 1,
                     .n_cb = 1,
                     .mcs_table = McsTable::Qam256,
                     .mcs = 10,
                     .n_rb = 13,
                     .n_data_symbols = 11};

// The part of ran-slot that R8 has, at full load: every UE has data in both directions in every
// slot, and every UE is asked on all aggregation levels, also when there is no room any more. DL
// stops at 4 PDSCHs, because it would fill the CORESET and leave out the work for UL. A tenth of
// the results are errors. The results are made up outside of the measured time.
class FullLoad {
 public:
  FullLoad(uint16_t n_rb, uint16_t n_ue)
      : n_ue_(n_ue), cell_(test::make_test_cell({.n_rb = n_rb})) {
    for (uint16_t ue = 0; ue < n_ue_; ++ue) {
      configs_[ue] = test::make_test_ue(cell_, static_cast<uint8_t>(ue));
      sizes_[ue] = dci_sizes(cell_, configs_[ue]).value();
      const UeIndex index{ue};
      const auto rnti = static_cast<Rnti>(kFirstTcRnti + 37 * ue);
      harq_.ue(index).open(rnti, 16, 16, 4);
      pdcch_.set_ue(index, rnti, configs_[ue].pdcch);
      pucch_.set_ue(index, configs_[ue], nullptr);
    }
  }

  // Returns the time of the tick in ns.
  int64_t tick() {
    const int64_t now = next_++;  // slot on the air
    target_ = slot_point(now + 3);
    std::vector<phy::CrcEntry> crcs;
    std::vector<phy::UciEntry> ucis;
    while (!crcs_.empty() && crcs_.front().first <= now) {
      crcs.push_back(crcs_.front().second);
      crcs_.pop_front();
    }
    while (!ucis_.empty() && ucis_.front().first <= now) {
      ucis.push_back(ucis_.front().second);
      ucis_.pop_front();
    }
    dl_request_.dl_tti.pdcch.clear();
    dl_request_.dl_tti.pdsch.clear();
    dl_request_.ul_dci.pdcch.clear();

    const auto start = std::chrono::steady_clock::now();
    for (const phy::CrcEntry& crc : crcs) benchmark::DoNotOptimize(harq_.on_crc(crc));
    for (const phy::UciEntry& uci : ucis) benchmark::DoNotOptimize(harq_.on_uci(uci));
    dl_.advance(target_);
    pucch_.advance(target_);
    const uint32_t slot = target_.slot % 10;
    if (slot <= 7) {
      for (uint16_t i = 0; i < n_ue_; ++i) schedule_dl(static_cast<uint16_t>((first_ + i) % n_ue_));
      for (uint16_t i = 0; i < n_ue_; ++i) schedule_ul(static_cast<uint16_t>((first_ + i) % n_ue_));
      ++first_;
    }
    if (slot >= 7) pucch_.build(target_, ul_request_);
    benchmark::ClobberMemory();
    const auto end = std::chrono::steady_clock::now();

    if (slot >= 7) answer(now + 3);
    n_pdsch += dl_request_.dl_tti.pdsch.size();
    return std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
  }

  uint64_t n_pdsch = 0, n_pusch = 0, n_pucch = 0;

 private:
  void schedule_dl(uint16_t ue) {
    const UeIndex index{ue};
    HarqEntity& entity = harq_.ue(index);
    const auto ack = pucch_.find_ack(index, target_);
    std::optional<uint8_t> harq_id = entity.oldest_dl_repeat();
    const bool repeat = harq_id.has_value();
    if (!repeat && entity.dl_free() != 0) {
      harq_id = static_cast<uint8_t>(std::countr_zero(entity.dl_free()));
    }
    const PdschTime time = pdsch_time(layout_, target_, &configs_[ue]);
    const RbRange run = longest_run(dl_.pdsch_free(target_, time.alloc));
    std::optional<PdcchPlace> place;
    for (const uint8_t level : {uint8_t{8}, uint8_t{4}, uint8_t{2}}) {
      const auto found = pdcch_.find_ue(target_, index, level);
      place = found ? found : place;
    }
    if (!ack || !harq_id || !place || run.n_rb == 0 || dl_request_.dl_tti.pdsch.size() == 4) return;
    const RbRange rb{run.start, std::min<uint16_t>(run.n_rb, 13)};
    const HarqTx tx =
        repeat ? entity.repeat_dl(*harq_id, target_) : entity.start_dl(*harq_id, target_, kTb);
    const MaybeDci dci = pack_1_1(sizes_[ue].dci_1_1, {.rb = rb,
                                                       .time_alloc = time.field_1_1,
                                                       .mcs = 10,
                                                       .ndi = tx.ndi,
                                                       .rv = tx.rv,
                                                       .harq_id = tx.harq_id,
                                                       .dai = ack->dai,
                                                       .tpc = 1,
                                                       .pucch_resource = ack->pucch_resource,
                                                       .harq_timing = ack->harq_timing,
                                                       .antenna_ports = 0,
                                                       .n_scid = 0});
    pucch_.add_ack(index, *ack, tx.harq_id);
    dl_.add_pdsch(target_, {rb, phy::kVrbDedicated, false}, time.alloc);
    pdcch_.add(target_, *place, entity.rnti(), *dci, dl_request_.dl_tti.pdcch);
    dl_request_.dl_tti.pdsch.push_back({});
  }

  void schedule_ul(uint16_t ue) {
    const UeIndex index{ue};
    HarqEntity& entity = harq_.ue(index);
    const auto chance = next_ul_slot(layout_, entity, target_, &configs_[ue]);
    if (!chance || chance->field_0_1 == kNoRow) return;
    std::optional<uint8_t> harq_id = entity.oldest_ul_repeat();
    const bool repeat = harq_id.has_value();
    if (!repeat && entity.ul_free() != 0) {
      harq_id = static_cast<uint8_t>(std::countr_zero(entity.ul_free()));
    }
    const RbRange run = longest_run(ul_.pusch_free(chance->ul_slot, entity, target_));
    std::optional<PdcchPlace> place;
    for (const uint8_t level : {uint8_t{8}, uint8_t{4}, uint8_t{2}}) {
      const auto found = pdcch_.find_ue(target_, index, level);
      place = found ? found : place;
    }
    if (!harq_id || !place || run.n_rb == 0 || ul_.cb_left(chance->ul_slot) == 0) return;
    const RbRange rb{run.start, std::min<uint16_t>(run.n_rb, 11)};
    const HarqTx tx = repeat ? entity.repeat_ul(*harq_id, target_, chance->ul_slot)
                             : entity.start_ul(*harq_id, target_, chance->ul_slot, kTb);
    const MaybeDci dci = pack_0_1(sizes_[ue].dci_0_1, {.rb = rb,
                                                       .time_alloc = chance->field_0_1,
                                                       .mcs = 10,
                                                       .ndi = tx.ndi,
                                                       .rv = tx.rv,
                                                       .harq_id = tx.harq_id,
                                                       .dai = pucch_.ul_dai(index, chance->ul_slot),
                                                       .tpc = 1,
                                                       .antenna_ports = 0,
                                                       .n_scid = 0});
    PuschGrant grant{};
    grant.rank = repeat ? PuschGrant::Rank::Repetition : PuschGrant::Rank::NewData;
    grant.entity = &entity;
    grant.granted_in = target_;
    grant.has_dai = true;
    grant.n_cb = 1;
    grant.pdu.rnti = entity.rnti();
    grant.pdu.harq_id = tx.harq_id;
    grant.pdu.freq = {phy::kFreqAllocRange, rb.start, rb.n_rb, {}};
    grant.pdu.n_symbols = 14;
    ul_.add_pusch(chance->ul_slot, grant);
    pdcch_.add(target_, *place, entity.rnti(), *dci, dl_request_.ul_dci.pdcch);
  }

  // UCI in tick u + 3, PUSCH in tick u + 5: the last ones that 2.3 allows
  void answer(int64_t ul_slot) {
    const auto draw = [this] {
      seed_ = seed_ * 1103515245 + 12345;
      return (seed_ >> 16) % 10 != 0;
    };
    const auto add_uci = [&](uint32_t handle, uint16_t harq_bits, uint16_t sr_bits, uint16_t csi) {
      phy::UciEntry uci{};
      uci.handle = handle;
      const phy::Detection heard{draw() ? phy::DetState::Present : phy::DetState::Dtx, 0};
      uci.harq = {0, harq_bits, phy::CrcStatus::NotPresent, heard};
      uci.sr = {harq_bits, sr_bits, phy::CrcStatus::NotPresent, heard};
      uci.csi1 = {static_cast<uint16_t>(harq_bits + sr_bits), csi, phy::CrcStatus::NotPresent,
                  heard};
      uci.payload.fill(draw() ? 0xFF : 0x55);
      ucis_.emplace_back(ul_slot + 3, uci);
    };
    for (const phy::PucchPdu& pdu : ul_request_.pucch) {
      add_uci(pdu.handle, pdu.harq_bits, pdu.sr_bits, pdu.csi1_bits);
    }
    for (const phy::PuschPdu& pdu : ul_request_.pusch) {
      if (pdu.uci.harq_bits + pdu.uci.csi1_bits > 0) {
        add_uci(pdu.handle, pdu.uci.harq_bits, 0, pdu.uci.csi1_bits);
      }
      phy::CrcEntry crc{};
      crc.handle = pdu.handle;
      crc.pusch.state = phy::DetState::Present;  // without RxData: a CRC error every time
      crcs_.emplace_back(ul_slot + 5, crc);
    }
    n_pusch += ul_request_.pusch.size();
    n_pucch += ul_request_.pucch.size();
  }

  uint16_t n_ue_;
  CellConfig cell_;
  CellLayout layout_ = make_cell_layout(cell_).value();
  Harq harq_;
  DlGrid dl_{layout_};
  UlGrid ul_{layout_, 14};
  PdcchAllocator pdcch_{layout_, dl_};
  PucchAllocator pucch_{layout_, ul_, harq_};
  std::array<UeL2Config, kMaxUe> configs_{};
  std::array<DciSizes, kMaxUe> sizes_{};
  phy::DlSlotRequest dl_request_{};
  phy::UlTtiRequest ul_request_{};
  std::deque<std::pair<int64_t, phy::CrcEntry>> crcs_;
  std::deque<std::pair<int64_t, phy::UciEntry>> ucis_;
  SlotPoint target_{};
  int64_t next_ = 1000;
  uint16_t first_ = 0;
  uint32_t seed_ = 1;
};

// Time of one tick; the counters are in us. An interrupt during a tick shows in max.
void tick(benchmark::State& state) {
  const auto load = std::make_unique<FullLoad>(static_cast<uint16_t>(state.range(0)),
                                               static_cast<uint16_t>(state.range(1)));
  for (int i = 0; i < 200; ++i) load->tick();
  std::vector<int64_t> times;
  times.reserve(size_t{1} << 22);
  for (auto _ : state) {
    const int64_t ns = load->tick();
    state.SetIterationTime(static_cast<double>(ns) * 1e-9);
    if (times.size() < times.capacity()) times.push_back(ns);
  }
  std::sort(times.begin(), times.end());
  const auto at = [&](double part) {
    return static_cast<double>(
               times[static_cast<size_t>(part * static_cast<double>(times.size() - 1))]) *
           1e-3;
  };
  state.counters["p50"] = at(0.5);
  state.counters["p99"] = at(0.99);
  state.counters["p99.9"] = at(0.999);
  state.counters["max"] = at(1);
  const auto per_tick = [&](uint64_t n) {
    return benchmark::Counter(static_cast<double>(n) / static_cast<double>(state.iterations()));
  };
  state.counters["pdsch"] = per_tick(load->n_pdsch);
  state.counters["pusch"] = per_tick(load->n_pusch);
  state.counters["pucch"] = per_tick(load->n_pucch);
}
BENCHMARK(tick)->Args({106, 32})->Args({51, 32})->Args({106, 1})->UseManualTime()->Unit(
    benchmark::kMicrosecond);

}  // namespace
}  // namespace gstack::ran
