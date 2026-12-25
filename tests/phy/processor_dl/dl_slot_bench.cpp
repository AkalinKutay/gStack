// The heaviest DL slot: 256QAM on all resource blocks, 8 DCIs, 3 symbols with CSI-RS, and in the
// first slot of a half frame an SSB inside of the PDSCH. docs/phy.md 6.4 gives L1 220 us at 40 MHz
// and 120 us at 20 MHz from the message to tx_slot, 20 us of them for the wake-up of l1-dl.

#include <benchmark/benchmark.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "common/arch/arch.h"
#include "common/buffer/buffer_ptr.h"
#include "common/rt/guard.h"
#include "common/rt/thread.h"
#include "common/time/monotonic.h"
#include "phy/api/l1.h"
#include "phy/processor/control_cell.h"
#include "phy/processor/dl_indications.h"
#include "phy/processor/dl_message.h"
#include "phy/processor/dl_slot_encoder.h"
#include "tests/phy/backend/bench.h"
#include "tests/phy/backend/messages_from_vectors.h"
#include "tests/phy/ldpc_encoder/cycle_counter.h"
#include "tests/phy/processor_dl/rig.h"

namespace gstack::phy {
namespace {

using test::Rig;

constexpr int64_t kLead = 3;  // dl_lead_slots + 1

ConfigRequest make_cell(uint16_t n_rb) {
  ConfigRequest cell = backend::make_cell({.n_rb = n_rb});
  // Block 1, symbols 8 to 11: DM-RS in symbol 2 alone leave its resource blocks to the PDSCH.
  cell.ssb.position_bitmap = 0x40;
  cell.ssb.period_ms = 5;
  return cell;
}

// Slots of a 7D1S2U period.
bool is_heavy(int64_t slot) { return slot % 10 < 6; }
bool has_ssb(int64_t slot) { return slot % 10 == 0; }
bool is_empty(int64_t slot) { return slot % 10 == 6; }  // to see the wake-up alone

// The heaviest message for a slot with 14 DL symbols, all but the TB.
DlSlotRequest heavy_message(const ConfigRequest& cell, int64_t slot) {
  DlSlotRequest message{};
  message.dl_tti.slot = message.ul_dci.slot = message.tx_data.slot = slot_point(slot);
  if (has_ssb(slot)) {
    message.dl_tti.ssb.push_back({.block_index = 1, .mib = cell.ssb.mib});
  }
  const uint8_t level = cell.carrier_n_rb > 51 ? 4 : 2;
  message.dl_tti.pdcch.push_back(test::make_coreset(cell, 2));
  message.ul_dci.pdcch.push_back(test::make_coreset(cell, 2));
  for (uint8_t i = 0; i < 4; ++i) {
    message.dl_tti.pdcch[0].dci.push_back(
        test::make_dci(cell, static_cast<uint8_t>(i * level), level));
    message.ul_dci.pdcch[0].dci.push_back(
        test::make_dci(cell, static_cast<uint8_t>((4 + i) * level), level));
  }
  PdschPdu pdsch = test::make_pdsch(cell,
                                    {.start_rb = 0,
                                     .n_rb = cell.carrier_n_rb,
                                     .start_symbol = 2,
                                     .n_symbols = 12,
                                     .dmrs_symbol_mask = 1U << 2,
                                     .qam_order = 8,
                                     .code_rate_x10240 = 9'480},
                                    0);
  CsiRsPdu trs{};
  trs.n_rb = cell.carrier_n_rb;
  trs.type = kCsiRsTracking;
  trs.row = 1;
  trs.freq_bitmap = 1;
  trs.density = kDensityThree;
  trs.scrambling_id = cell.phys_cell_id;
  for (const uint8_t symbol : {uint8_t{4}, uint8_t{6}}) {
    trs.l0 = symbol;
    message.dl_tti.csi_rs.push_back(trs);
    pdsch.reserved.push_back({.start_crb = 0,
                              .n_rb = cell.carrier_n_rb,
                              .symbol_mask = static_cast<uint16_t>(1U << symbol),
                              .re_mask = 0b0001'0001'0001});
  }
  CsiRsPdu cqi = trs;
  cqi.type = kCsiRsNonZeroPower;
  cqi.row = 2;
  cqi.density = kDensityOne;
  cqi.l0 = 13;
  message.dl_tti.csi_rs.push_back(cqi);
  pdsch.reserved.push_back(
      {.start_crb = 0, .n_rb = cell.carrier_n_rb, .symbol_mask = 1U << 13, .re_mask = 1});
  message.dl_tti.pdsch.push_back(pdsch);
  return message;
}

// The TB of the message, as ran-slot keeps it for a retransmission.
BufferPtr make_tb(Rig& rig, const DlSlotRequest& message) {
  BufferPtr tb = rig.acquire_tb();
  std::ranges::fill(tb.bytes(), uint8_t{0x5A});
  tb.set_window(0, message.dl_tti.pdsch[0].tb_size_bytes);
  return tb;
}

// --- The work alone -----------------------------------------------------------------------------

enum Load : int64_t { kWithSsb, kWithoutSsb, kNoMessage, kNoMessageAndSsb };

// Arguments: RBs, Load.
void encode_slot(benchmark::State& state) {
  Rig rig(make_cell(static_cast<uint16_t>(state.range(0))));
  const L1Ports ports = rig.ports();
  const auto context = std::make_unique<CellContext>(rig.cell);
  DlIndications indications(ports);
  DlSlotEncoder encoder(rig.options(true), indications);
  encoder.configure(*context);
  const int64_t load = state.range(1);
  const SlotPoint slot = slot_point(load == kWithSsb || load == kNoMessageAndSsb ? 0 : 1);
  DlSlotRequest request = heavy_message(rig.cell, slot_index(slot));
  const BufferPtr tb = make_tb(rig, request);
  request.tx_data.tbs.push_back({.pdu_index = 0, .tb = {}});
  DlMessage message;
  const std::span<cs16> samples = std::span(rig.tx_samples).first(rig.slot_samples());
  test::run_and_count(state, 1, [&] {
    if (load == kNoMessage || load == kNoMessageAndSsb) {
      benchmark::DoNotOptimize(encoder.encode(slot, nullptr, samples));
      return;
    }
    request.tx_data.tbs[0].tb = tb.share();
    GSTACK_ASSERT(rig.phy_dl.try_push(request) && message.take(rig.phy_dl));
    benchmark::DoNotOptimize(encoder.encode(slot, &message, samples));
  });
  if (!rig.take_dl_indications().empty()) {
    state.SkipWithError("L1 has refused a part of the message");
  }
}
BENCHMARK(encode_slot)
    ->ArgNames({"rb", "load"})
    ->ArgsProduct({{51, 106}, {kWithSsb, kWithoutSsb, kNoMessage, kNoMessageAndSsb}});

// --- With the threads ---------------------------------------------------------------------------

struct Measurement {
  Measurement(Rig& cell, L1& back_end)
      : rig(cell),
        l1(back_end),
        ssb_message(heavy_message(cell.cell, 0)),
        plain_message(heavy_message(cell.cell, 1)),
        tb(make_tb(cell, plain_message)) {
    with_ssb.reserve(kSlots);
    without_ssb.reserve(kSlots);
    empty.reserve(kSlots);
  }

  std::vector<double>* times_of(int64_t slot) {
    if (is_empty(slot)) {
      return &empty;
    }
    return !is_heavy(slot) ? nullptr : has_ssb(slot) ? &with_ssb : &without_ssb;
  }

  static constexpr size_t kSlots = 10'000;
  Rig& rig;
  L1& l1;
  const DlSlotRequest ssb_message, plain_message;
  const BufferPtr tb;
  std::vector<double> with_ssb, without_ssb, empty;  // us from the message to tx_slot
  uint32_t missing = 0;                              // at the cutoff
};

// ran-slot and radio-tx in one: writes every message 1250 us ahead of its slot, as in the cell, and
// looks for the slot until it is there.
void measure(void* ctx, const std::atomic<bool>&) noexcept {
  auto& m = *static_cast<Measurement*>(ctx);
  Rig& rig = m.rig;
  DlSlotRequest request{};
  Notifier timer(0);
  const int64_t first = slot_count_at(rig.clock.sample_now(), rig.slot_samples()) + kLead + 1;
  const rt::RtScope scope;
  for (int64_t slot = first; slot < first + static_cast<int64_t>(Measurement::kSlots); ++slot) {
    if (slot % 10 >= 8) {
      continue;
    }
    static_cast<void>(timer.wait_until(timer.prepare(), rig.clock.slot_start_ns(slot) - 1'250'000));
    if (is_heavy(slot)) {
      request = has_ssb(slot) ? m.ssb_message : m.plain_message;
      request.tx_data.tbs.push_back({.pdu_index = 0, .tb = m.tb.share()});
    } else {
      request = DlSlotRequest{};
    }
    request.dl_tti.slot = request.ul_dci.slot = request.tx_data.slot = slot_point(slot);
    const int64_t cutoff = rig.clock.slot_start_ns(slot) - 250'000;  // of radio-tx
    const int64_t begin = monotonic_ns();
    GSTACK_ASSERT(rig.phy_dl.try_push(request));
    m.l1.dl_notifier().notify();
    TxSlot sent{};
    bool has_come = false;
    int64_t now = begin;
    while (!has_come && now < cutoff) {
      arch::cpu_relax();
      // Slots before the first message, which L1 has sent on its own, are no answer to one.
      has_come = rig.tx_slot.try_pop(sent) && sent.slot == request.dl_tti.slot;
      now = monotonic_ns();
    }
    if (!has_come) {
      ++m.missing;
    } else if (std::vector<double>* const times = m.times_of(slot); times != nullptr) {
      times->push_back(static_cast<double>(now - begin) / 1e3);
    }
  }
}

bool ask(Rig& rig, L1& l1, PhyControlRequest::Type type) {
  PhyControlRequest request{};
  request.type = type;
  request.config = rig.cell;
  GSTACK_ASSERT(rig.phy_ctl.try_push(request));
  l1.dl_notifier().notify();
  for (;;) {
    const uint32_t seen = rig.ran_slot.prepare();
    for (const PhyIndication& indication : rig.take_dl_indications()) {
      if (indication.type == PhyIndication::Type::Control) {
        return indication.control.code == ErrorCode::Ok;
      }
    }
    rig.ran_slot.wait(seen);
  }
}

void report(benchmark::State& state, const std::string& name, std::vector<double>& times) {
  std::ranges::sort(times);
  const auto at = [&](double part) {
    return times.at(static_cast<size_t>(part * static_cast<double>(times.size() - 1)));
  };
  state.counters[name + "_p50_us"] = at(0.5);
  state.counters[name + "_p999_us"] = at(0.999);
  state.counters[name + "_max_us"] = at(1);
}

// Arguments: RBs, CPU of l1-dl. The other end runs on the core of the other kind, so that nothing
// disturbs the hardware thread next to l1-dl. Priorities as in configs/host.
void message_to_tx_slot(benchmark::State& state) {
  Rig rig(make_cell(static_cast<uint16_t>(state.range(0))), SlotClock::Mode::realtime);
  const auto cpu = static_cast<size_t>(state.range(1));
  rt::ThreadPlan plan = backend::make_test_plan();
  for (rt::ThreadSpec& spec : plan.threads) {
    spec.policy = rt::SchedPolicy::fifo;
    spec.priority = 80;
    spec.cpus.set(cpu);
  }
  rt::ThreadSpec other = plan.threads[0];
  other.name = "ran-slot";
  other.cpus.reset();
  other.cpus.set(cpu < 4 ? 10 : 2);

  L1Options options = rig.options(true);
  options.threads = &plan;
  const std::unique_ptr<L1> l1 = std::move(make_l1("cpu", options)).value();
  if (const Result<void> opened = l1->open(rig.ports()); !opened) {
    state.SkipWithError(opened.error().message.c_str());
    return;
  }
  Measurement m(rig, *l1);
  for (auto _ : state) {
    GSTACK_ASSERT(ask(rig, *l1, PhyControlRequest::Type::Config) &&
                  ask(rig, *l1, PhyControlRequest::Type::Start));
    Result<rt::Thread> thread = rt::Thread::start(other, measure, &m);
    if (!thread) {
      state.SkipWithError(thread.error().message.c_str());
      break;
    }
    thread.value().join();
    GSTACK_ASSERT(ask(rig, *l1, PhyControlRequest::Type::Stop));
  }
  if (!m.with_ssb.empty()) {
    report(state, "ssb", m.with_ssb);
    report(state, "plain", m.without_ssb);
    report(state, "empty", m.empty);
  }
  state.counters["missing"] = m.missing;
  state.counters["budget_us"] = l1->dl_budget_us();
}
BENCHMARK(message_to_tx_slot)
    ->ArgNames({"rb", "cpu"})
    ->ArgsProduct({{51, 106}, {2, 10}})
    ->Iterations(1)
    ->Unit(benchmark::kSecond);

}  // namespace
}  // namespace gstack::phy
