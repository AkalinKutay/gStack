#include "tests/phy/processor_ul/virtual_decoder.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <utility>

#include "phy/uplink/pusch_decoding.h"
#include "tests/phy/backend/messages_from_vectors.h"
#include "tests/phy/pusch/pusch_pdus.h"

namespace gstack::phy::test {
namespace {

using gstack::test::Group;
using gstack::test::Job;
using gstack::test::kLaptop;
using gstack::test::Window;

constexpr uint32_t kBlocks = 64;
constexpr double kPlanCheck = 1.3;  // us
// The CRC of the TBs of a whole band and their Crc; a smaller TB takes its share.
constexpr double kReport = 30;
constexpr std::array<uint8_t, 4> kRv = {0, 2, 3, 1};

// Thousand cycles of a code block with 4 and 8 iterations, Z_c = 384, by transmission: both tables
// in docs/phy.md 5.3. Smaller blocks take less, in proportion.
struct Cost {
  double p4, p8, e4, e8;
  double get(bool is_p, double iterations) const {
    return is_p ? p4 + (iterations - 4) * (p8 - p4) / 4 : e4 + (iterations - 4) * (e8 - e4) / 4;
  }
};
constexpr std::array<Cost, 4> kDraft = {
    {{44, 77, 82, 135}, {88, 166, 162, 296}, {103, 195, 193, 355}, {130, 248, 234, 438}}};
constexpr std::array<Cost, 4> kProduction = {
    {{35, 67, 52, 101}, {69, 132, 109, 216}, {80, 154, 127, 256}, {100, 194, 160, 319}}};

}  // namespace

std::vector<TbLoad> full_band(bool is_wide, uint8_t transmission) {
  return {{.start_rb = 0,
           .n_rb = static_cast<uint16_t>(is_wide ? 106 : 51),
           .transmission = transmission}};
}

UplinkTimeline::Pinned::Pinned() {
  GSTACK_ASSERT(sched_getaffinity(0, sizeof(before_), &before_) == 0);
  cpu_set_t one;
  CPU_ZERO(&one);
  CPU_SET(static_cast<size_t>(sched_getcpu()), &one);
  GSTACK_ASSERT(sched_setaffinity(0, sizeof(one), &one) == 0);
}
UplinkTimeline::Pinned::~Pinned() { sched_setaffinity(0, sizeof(before_), &before_); }

UplinkTimeline::State::State(const Load& the_load) : load(the_load), pool(kLaptop) {
  for (size_t w = 0; w < kLaptopWorkers; ++w) {
    pool.set_ratio(w, load.known.at(w));
    workers.at(w).ratio = load.known.at(w);
  }
}

UplinkTimeline::UplinkTimeline(bool is_wide)
    : is_wide_(is_wide),
      cell_(std::make_unique<CellContext>(backend::make_cell(
          {.n_rb = static_cast<uint16_t>(is_wide ? 106 : 51), .offset_to_carrier = 5}))),
      clock_(SlotClock::Mode::stepped, cell_->config.sample_rate_hz, cell_->slot_samples, 0),
      soft_(HarqBuffer::required_bytes(
          {.max_ue = 1, .max_ul_harq = 16, .max_carrier_n_rb = cell_->config.carrier_n_rb})),
      blocks_(BufferPool::required_bytes(16'384, kBlocks)),
      tb_ul_(std::move(BufferPool::create("tb_ul", 16'384, kBlocks, blocks_).value())),
      llrs_(size_t{8} * 14 * 12 * 106) {
  tb_ul_->bind_owner();
  harq_ = std::make_unique<HarqBuffer>(
      HarqBuffer::Limits{
          .max_ue = 1, .max_ul_harq = 16, .max_carrier_n_rb = cell_->config.carrier_n_rb},
      soft_, *tb_ul_);
  decoding_ = std::make_unique<UlDecoding>(back_end_, completions_, *harq_, indications_, clock_);
  decoding_->configure(*cell_);
}

UplinkTimeline::~UplinkTimeline() { harq_->release_all(); }

double UplinkTimeline::cycles(bool is_p, uint64_t active_rows, uint16_t lifting_size,
                              double iterations) const {
  // The transmissions add up to 4, 27, 37 and 46 rows, for smaller bands one or two less.
  const int rows = std::popcount(active_rows);
  const size_t transmission = rows <= 13 ? 0 : rows <= 31 ? 1 : rows <= 41 ? 2 : 3;
  const Cost& cost = (state_->load.with_draft_decoder ? kDraft : kProduction).at(transmission);
  return cost.get(is_p, iterations) * lifting_size / 384;
}

// --- l1-ul ---------------------------------------------------------------------------------------

// The PDUs of a slot, and the transmissions before that have filled the soft buffers.
void UplinkTimeline::prepare(size_t slot) {
  const SlotLoad& load = state_->load.slots[slot];
  UlTtiRequest& request = requests_[slot];
  request = {};
  request.slot = slot_point(kFirstSlot + static_cast<int64_t>(slot));
  request.pusch_due = request.slot + 5;
  request.pucch.resize(load.n_uci);
  request.prach.resize(slot);  // behind the second slot
  std::vector<Tb>& tbs = tbs_[slot];
  tbs.clear();
  for (size_t i = 0; i < load.tbs.size(); ++i) {
    const TbLoad& tb = load.tbs[i];
    PuschPdu pdu = make_pdu({.start_vrb = tb.start_rb,
                             .n_rb = tb.n_rb,
                             .qam_order = 8,
                             .code_rate_x10240 = 9'480,
                             .carrier_n_rb = cell_->config.carrier_n_rb});
    pdu.rnti = static_cast<uint16_t>(0x4601 + slot);
    pdu.harq_id = static_cast<uint8_t>(i);
    pdu.handle = static_cast<uint32_t>(slot * kMaxPusch + i);
    PuschGrant grant;
    for (uint8_t t = 0; t < tb.transmission; ++t) {
      pdu.rv = kRv.at(t);
      pdu.new_data = t == 0;
      GSTACK_ASSERT(make_pusch_grant(is_wide_ ? kCell40 : kCell, request.slot.slot, pdu, grant));
      if (t + 1U < tb.transmission) {
        HarqRecord* const record = harq_->record_for(pdu, grant);
        combine(grant, std::span(llrs_).first(grant.g_bits), *record);
      }
    }
    request.pusch.push_back(pdu);
    tbs.push_back({.pdu = pdu, .grant = grant});
  }
}

Outcome UplinkTimeline::run(const Load& load) {
  state_ = std::make_unique<State>(load);
  State& s = *state_;
  set_clock();
  for (size_t slot = 0; slot < 2; ++slot) {
    prepare(slot);
  }
  size_t next = 0;
  while (s.now < 5'000) {
    const bool is_over = next == 2 || !load.slots[next].is_requested;
    if (is_over && decoding_->is_idle()) {
      break;
    }
    // As in the tables of the document, the last symbol takes 10 us on both bands.
    if (!is_over && s.now >= arrival(next) + 10 + load.wake) {
      receive(next++);
    } else if (!s.done.empty() && s.now >= s.done.front() + load.wake) {
      take_results();
    } else {
      pass(1, false);
    }
  }
  EXPECT_TRUE(decoding_->is_idle());
  harq_->release_all();
  return s.outcome;
}

void UplinkTimeline::receive(size_t slot) {
  State& s = *state_;
  const SlotLoad& load = s.load.slots[slot];
  const int64_t prach_ns = clock_.now_ns();
  FoundPuschs found;
  if (!load.is_lost) {
    pass(10.0 * load.n_uci + (load.tbs.empty() ? 0 : 80 * half()), true);
    for (size_t i = 0; i < load.tbs.size(); ++i) {
      const Tb& tb = tbs_[slot][i];
      CrcEntry crc = crc_not_processed(tb.pdu);
      crc.pusch.state = DetState::Present;
      found.push_back({.granted = {.pdu = &requests_[slot].pusch[i], .grant = &tb.grant},
                       .ul_sch = std::span(llrs_).first(tb.grant.g_bits),
                       .crc = crc});
    }
  }
  std::vector<GrantedPusch> granted;
  std::optional<ComingSlot> coming;
  if (slot == 0 && s.load.slots[1].is_requested) {
    for (size_t i = 0; i < tbs_[1].size(); ++i) {
      granted.push_back({.pdu = &requests_[1].pusch[i], .grant = &tbs_[1][i].grant});
    }
    coming = {.request = &requests_[1], .puschs = granted};
  }
  s.slot = slot;
  s.recovered = 0;
  decoding_->decode(requests_[slot], found, coming ? &*coming : nullptr,
                    load.is_lost || slot == 0 ? 0 : prach_ns);
  recover_rates(found.size());
  take_results();
}

// The Crcs of the jobs that have ended, one after the other. l1-ul looks again before it sleeps.
void UplinkTimeline::take_results() {
  State& s = *state_;
  while (!s.done.empty()) {
    s.done.clear();
    static_cast<void>(decoding_->collect());
    for (PhyIndication x{}; ind_ul_.try_pop(x);) {
      if (x.type == PhyIndication::Type::RxData) {
        BufferPtr::adopt(x.rx_data.tb).reset();
        continue;
      }
      ASSERT_EQ(x.type, PhyIndication::Type::Crc);
      const size_t slot = x.crc.handle / kMaxPusch;
      const TbLoad& tb = s.load.slots[slot].tbs[x.crc.handle % kMaxPusch];
      pass(kReport * tb.n_rb / cell_->config.carrier_n_rb, true);
      SlotOutcome& outcome = s.outcome.at(slot);
      outcome.not_accepted += x.crc.deadline_hit && x.crc.ldpc_iterations == 0 ? 1 : 0;
      outcome.end = std::max(outcome.end, s.now - arrival(slot));
      outcome.margin = std::min(outcome.margin, due(slot) - s.now);
    }
  }
}

// --- What UlDecoding calls -----------------------------------------------------------------------

void UplinkTimeline::set_busy(const UlBusyWindows& windows) {
  const auto in_us = [](const auto& list) {
    std::vector<Window> result;
    result.reserve(list.size());
    for (const BusyWindow& window : list) {
      result.emplace_back(static_cast<double>(window.begin_ns) / 1'000,
                          static_cast<double>(window.end_ns) / 1'000);
    }
    return result;
  };
  state_->pool.set_calendar(0, in_us(windows.l1_ul));
  state_->pool.set_calendar(1, in_us(windows.l1_rx));
}

bool UplinkTimeline::fits(std::span<const UlPlanSlot> slots, bool alone) {
  std::vector<Group> groups;
  std::vector<double> limits;
  for (const UlPlanSlot& slot : slots) {
    for (size_t i = 0; i < slot.tbs.size(); ++i) {
      const UlPlanTb& tb = slot.tbs[i];
      if ((slot.accepted >> i & 1) != 0 && tb.n_cb != 0) {
        groups.push_back({.ready = static_cast<double>(tb.ready_ns) / 1'000,
                          .p = cycles(true, tb.active_rows, tb.lifting_size, slot.limit),
                          .e = cycles(false, tb.active_rows, tb.lifting_size, slot.limit),
                          .count = tb.n_cb});
        limits.push_back(static_cast<double>(slot.deadline_ns) / 1'000);
      }
    }
  }
  const std::vector<double> ends =
      state_->pool.estimate(static_cast<double>(clock_.now_ns()) / 1'000, groups, alone);
  pass(kPlanCheck, true);
  for (size_t g = 0; g < ends.size(); ++g) {
    if (ends[g] > limits[g]) {
      return false;
    }
  }
  return true;
}

// RM_i of docs/phy.md 5.4 at 2.1 GHz.
void UplinkTimeline::recover_rates(size_t end) {
  State& s = *state_;
  for (; s.recovered < end; ++s.recovered) {
    const auto& [pdu, grant] = tbs_[s.slot][s.recovered];
    const double clear =
        pdu.new_data ? 0.2 * grant.segmentation.n_blocks * grant.segmentation.n_cb : 0;
    pass((500 + 0.45 * grant.g_bits + clear) / 2'100, true);
  }
}

// The number of the TB in its slot.
size_t UplinkTimeline::tb_of(const LdpcJob& job, size_t slot) const {
  const auto found = std::ranges::find_if(tbs_[slot], [&](const Tb& tb) {
    const HarqRecord* const record = harq_->find(tb.pdu.rnti, tb.pdu.harq_id);
    return record != nullptr && record->job == &job;
  });
  GSTACK_ASSERT(found != tbs_[slot].end());
  return static_cast<size_t>(found - tbs_[slot].begin());
}

bool UplinkTimeline::submit(LdpcJob& job) {
  State& s = *state_;
  const size_t slot = s.slot;
  // Those in front of this TB that the plan has not accepted have taken their time as well.
  const size_t tb = tb_of(job, slot);
  recover_rates(tb + 1);
  const size_t number = s.jobs.size();
  s.jobs.push_back({.job = &job, .slot = slot});
  SlotOutcome& outcome = s.outcome.at(slot);
  outcome.planned = outcome.limit = job.iteration_limit.load();
  std::vector<Job> blocks;
  for (size_t b = 0; b < job.cbs.size(); ++b) {
    const auto of = [&](bool is_p, double iterations) {
      return cycles(is_p, job.active_rows, job.lifting_size, iterations);
    };
    blocks.push_back({.id = static_cast<uint32_t>(number * kMaxCb + b),
                      .p = of(true, job.iteration_limit.load()),
                      .e = of(false, job.iteration_limit.load()),
                      .min_p = of(true, 4),
                      .min_e = of(false, 4),
                      .deadline = static_cast<double>(job.deadline_ns) / 1'000});
  }
  const bool is_taken = s.pool.submit(static_cast<double>(clock_.now_ns()) / 1'000, blocks);
  for (size_t w = 0; w < kLaptopWorkers; ++w) {
    Worker& worker = s.workers[w];
    if (worker.is_asleep) {
      worker.is_asleep = false;
      worker.awake_at = s.now + (w == 0 ? 0 : s.load.wake);
    }
  }
  return is_taken;
}

// --- Time ----------------------------------------------------------------------------------------

// Time 0 of the run is T(kFirstSlot + 1), as in the tables of the document.
void UplinkTimeline::set_clock() {
  const double us = static_cast<double>((kFirstSlot + 1) * 500) + state_->now;
  clock_.observe(std::llround(us * cell_->config.sample_rate_hz / 1e6));
}

void UplinkTimeline::pass(double us, bool l1_ul_works) {
  State& s = *state_;
  s.now += us;
  for (; s.passed + 1 <= s.now; s.passed += 1) {
    const double absolute = static_cast<double>((kFirstSlot + 1) * 500) + s.passed;
    clock_.observe(std::llround(absolute * cell_->config.sample_rate_hz / 1e6));
    for (size_t w = 0; w < kLaptopWorkers; ++w) {
      if (!is_interrupted(w, s.passed, l1_ul_works)) {
        play(w, s.passed);
      }
    }
  }
  set_clock();
}

// l1-ul has CPU 0. On CPU 6 l1-rx demodulates the symbols of the second slot and looks for PRACH.
bool UplinkTimeline::is_interrupted(size_t worker, double time, bool l1_ul_works) const {
  if (worker != 1) {
    return worker == 0 && l1_ul_works;
  }
  const SlotLoad& second = state_->load.slots[1];
  if (!second.is_requested || second.is_lost) {
    return false;
  }
  for (int symbol = 1; symbol <= 14; ++symbol) {
    const double end = symbol * 500.0 / 14 + second.delay;
    if (time >= end && time < end + 10 * half()) {
      return true;
    }
  }
  const double prach = 500 + second.delay + 10 * half() + state_->load.wake;
  return time >= prach && time < prach + 150 * half();
}

// --- Workers -------------------------------------------------------------------------------------

// What the worker does between time and time + 1.
void UplinkTimeline::play(size_t w, double time) {
  State& s = *state_;
  Worker& worker = s.workers[w];
  if (worker.is_asleep || time < worker.awake_at) {
    return;
  }
  const double end = time + 1;
  const double speed = kLaptop[w].speed / (s.load.real[w]);  // thousand cycles per us
  while (time < end - 1e-9) {
    if (worker.job == nullptr) {
      if (!start_block(w, time)) {
        return;
      }
      continue;
    }
    const double need = worker.left / speed;
    if (time + need > end) {
      worker.left -= (end - time) * speed;
      return;
    }
    time += need;
    end_iteration(w, time);
  }
}

// false: nothing to do. Rule 5: a block that cannot get 4 iterations is given up.
bool UplinkTimeline::start_block(size_t w, double time) {
  State& s = *state_;
  Worker& worker = s.workers[w];
  const double absolute = static_cast<double>((kFirstSlot + 1) * 500) + time;
  const std::optional<uint32_t> id = s.pool.take(w, absolute);
  if (!id) {
    if (s.pool.pending() == 0) {
      s.pool.fall_asleep(w);
      worker.is_asleep = true;
    }
    return false;
  }
  const Running& running = s.jobs.at(*id / kMaxCb);
  LdpcJob& job = *running.job;
  worker.job = &job;
  worker.block = *id % kMaxCb;
  worker.slot = running.slot;
  ++s.outcome.at(worker.slot).runs;
  const bool is_p = kLaptop[w].performance;
  const double least = cycles(is_p, job.active_rows, job.lifting_size, 4);
  if (absolute + least * worker.ratio / kLaptop[w].speed >
      static_cast<double>(job.deadline_ns) / 1'000) {
    ++s.outcome.at(worker.slot).cut;
    end_block(w, CbStatus::NotDecoded, 0, time);
    return true;
  }
  // With the work before the first iteration.
  worker.left = cycles(is_p, job.active_rows, job.lifting_size, 1);
  worker.began = time;
  worker.shortest = 0;
  job.cbs[worker.block].iterations = 0;
  return true;
}

void UplinkTimeline::end_iteration(size_t w, double time) {
  State& s = *state_;
  Worker& worker = s.workers[w];
  LdpcJob& job = *worker.job;
  const bool is_p = kLaptop[w].performance;
  const double first = cycles(is_p, job.active_rows, job.lifting_size, 1);
  const double others = cycles(is_p, job.active_rows, job.lifting_size, 5) -
                        cycles(is_p, job.active_rows, job.lifting_size, 4);
  const double modelled = others / kLaptop[w].speed;
  const uint8_t iterations = ++job.cbs[worker.block].iterations;
  double took = time - worker.began;
  if (iterations == 1) {
    took *= others / first;
  }
  worker.shortest = worker.shortest == 0 ? took : std::min(worker.shortest, took);
  worker.began = time;
  worker.left = others;
  const bool is_right = iterations >= s.load.slots[worker.slot].right_after;
  const bool is_done = is_right || iterations >= job.iteration_limit.load();
  const double absolute = static_cast<double>((kFirstSlot + 1) * 500) + time;
  const bool is_cut = !is_done && absolute + std::max(modelled * worker.ratio, worker.shortest) >
                                      static_cast<double>(job.deadline_ns) / 1'000;
  if (!is_done && !is_cut) {
    return;
  }
  const double x = worker.shortest / modelled;
  worker.ratio = std::max({1.0, x, worker.ratio - (worker.ratio - x) / 16});
  s.pool.set_ratio(w, worker.ratio);
  s.outcome.at(worker.slot).cut += is_cut ? 1 : 0;
  end_block(w,
            is_right ? CbStatus::Ok
            : is_cut ? CbStatus::NotDecoded
                     : CbStatus::CrcFail,
            iterations, time);
}

void UplinkTimeline::end_block(size_t w, CbStatus status, uint8_t iterations, double time) {
  State& s = *state_;
  Worker& worker = s.workers[w];
  LdpcJob& job = *std::exchange(worker.job, nullptr);
  job.cbs[worker.block].status = status;
  job.cbs[worker.block].iterations = iterations;
  if (job.cbs_left.fetch_sub(1) != 1) {
    return;
  }
  SlotOutcome& outcome = s.outcome.at(worker.slot);
  outcome.limit = job.iteration_limit.load();
  const auto below_four =
      static_cast<int>(std::count_if(job.cbs.begin(), job.cbs.end(), [](const LdpcCodeBlock& cb) {
        return cb.status != CbStatus::Ok && cb.iterations < 4;
      }));
  outcome.blocks_below_four += below_four;
  outcome.tbs_below_four += below_four != 0 ? 1 : 0;
  s.done.push_back(time);
  GSTACK_ASSERT(job.completion->execute(job.on_done, 0));
}

}  // namespace gstack::phy::test
