#include "tests/phy/backend/bench.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <new>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "tests/phy/backend/messages_from_vectors.h"

namespace gstack::phy::backend {
namespace {

constexpr size_t kRingSlots = 20;         // docs/platform.md 3.5
constexpr uint32_t kBlockBytes = 16'384;  // docs/phy.md 6.1
constexpr uint32_t kTbDlBlocks = 256;
constexpr size_t kUlSlotsPerStep = 4;  // docs/phy.md 6.5
constexpr uint16_t kAllSymbols = 0x3FFF;
constexpr int64_t kSlotsToKeep = 200;  // of what has been sent, for the tests to look at
// What a slot of the TX ring holds before L1 writes to it: symbols without DL must become silent.
constexpr cs16 kOldSample{7'777, -7'777};

template <class T>
T value_of(Result<T> result) {
  if (!result) {
    throw std::runtime_error(result.error().message);
  }
  return std::move(result).value();
}

MappedRegion map_samples(size_t samples) {
  return value_of(MappedRegion::create(samples * sizeof(cs16), PageSize::k4K));
}

std::span<cs16> as_samples(MappedRegion& region, size_t samples) {
  return {reinterpret_cast<cs16*>(region.bytes().data()), samples};
}

MappedRegion map_blocks(uint32_t count) {
  return value_of(
      MappedRegion::create(BufferPool::required_bytes(kBlockBytes, count), PageSize::k4K));
}

template <class Function>
void for_each_block(const BufferPool& pool, uint32_t count, const Function& function) {
  const size_t stride = BufferPool::required_bytes(kBlockBytes, 1);
  for (uint32_t i = 0; i < count; ++i) {
    function(*std::launder(reinterpret_cast<BufferBlock*>(pool.memory().data() + i * stride)));
  }
}

size_t used_blocks(const BufferPool& pool, uint32_t count) {
  size_t used = 0;
  for_each_block(pool, count, [&](const BufferBlock& block) {
    used += block.refs.load(std::memory_order_acquire) != 0 ? 1U : 0U;
  });
  return used;
}

// Drops the rights that a faulty back end has lost: a pool that misses a block stops the program.
void reclaim(const BufferPool& pool, uint32_t count) {
  for_each_block(pool, count, [](BufferBlock& block) {
    while (block.refs.load(std::memory_order_acquire) != 0) {
      BufferRef ref{};
      ref.block = &block;
#if GSTACK_BUFFER_CHECK
      ref.generation = block.generation.load(std::memory_order_relaxed);
#endif
      BufferPtr::adopt(ref).reset();
    }
  });
}

bool same_bytes(std::span<const uint8_t> a, std::span<const uint8_t> b) {
  return std::equal(a.begin(), a.end(), b.begin(), b.end());
}

}  // namespace

rt::ThreadPlan make_test_plan() {
  rt::ThreadPlan plan;
  plan.arch = rt::Machine::current().arch;
  plan.page_size = PageSize::k4K;
  for (const char* const name : {"l1-dl", "l1-rx", "l1-ul"}) {
    rt::ThreadSpec spec;
    spec.name = name;
    spec.spin_us = 0;
    plan.threads.push_back(spec);
  }
  rt::ThreadSpec other;
  other.spin_us = 0;
  plan.fallback = other;
  return plan;
}

L1Options Bench::limits_of(const ConfigRequest& cell) {
  return {.max_ue = cell.max_ue,
          .max_ul_harq = cell.ul_harq_processes,
          .max_carrier_n_rb = cell.carrier_n_rb,
          .max_fft_size = cell.fft_size,
          .max_sample_rate_hz = cell.sample_rate_hz,
          .max_n_tx = cell.n_tx,
          .max_n_rx = cell.n_rx,
          .realtime = false,
          .threads = nullptr,
          .ldpc_backend = {}};
}

Bench::Bench(const L1Factory& factory, const ConfigRequest& cell, const BenchOptions& options)
    : cell_(cell),
      carrier_(carrier_of(cell)),
      options_(options),
      plan_(make_test_plan()),
      clock_(SlotClock::Mode::stepped, cell.sample_rate_hz,
             static_cast<uint32_t>(carrier_.slot_samples()), 0),
      rx_memory_(map_samples(kRingSlots * slot_samples() * cell.n_rx)),
      tx_memory_(map_samples(kRingSlots * slot_samples() * cell.n_tx)),
      tb_dl_memory_(map_blocks(kTbDlBlocks)),
      tb_ul_memory_(map_blocks(options.tb_ul_blocks)),
      rx_samples_(as_samples(rx_memory_, kRingSlots * slot_samples() * cell.n_rx)),
      tx_samples_(as_samples(tx_memory_, kRingSlots * slot_samples() * cell.n_tx)),
      tb_dl_(
          value_of(BufferPool::create("tb_dl", kBlockBytes, kTbDlBlocks, tb_dl_memory_.bytes()))),
      tb_ul_(value_of(
          BufferPool::create("tb_ul", kBlockBytes, options.tb_ul_blocks, tb_ul_memory_.bytes()))),
      mib_(cell.ssb.mib),
      silence_(slot_samples() * cell.n_rx) {
  tb_dl_->bind_owner();
  std::ranges::fill(tx_samples_, kOldSample);
  uint32_t state = 1;
  const auto small = [&state] {
    state = state * 1'103'515'245U + 12'345U;
    return static_cast<int16_t>(static_cast<int>(state >> 16 & 7U) - 3);
  };
  for (cs16& sample : silence_) {
    sample = {small(), small()};
  }
  L1Options limits = options.limits.value_or(limits_of(cell));
  limits.threads = &plan_;
  l1_ = value_of(factory.make(limits));
  const Result<void> opened = l1_->open({.phy_ctl = phy_ctl_,
                                         .phy_dl = phy_dl_,
                                         .phy_ul = phy_ul_,
                                         .ind_rx = ind_rx_,
                                         .ind_ul = ind_ul_,
                                         .ind_dl = ind_dl_,
                                         .rx_chunk = rx_chunk_,
                                         .tx_slot = tx_slot_,
                                         .rx_samples = rx_samples_,
                                         .tx_samples = tx_samples_,
                                         .tb_dl = *tb_dl_,
                                         .tb_ul = *tb_ul_,
                                         .clock = clock_,
                                         .ran_slot = ran_slot_,
                                         .radio_tx = radio_tx_,
                                         .running = running_});
  if (!opened) {
    throw std::runtime_error(opened.error().message);
  }
}

Bench::~Bench() { finish(); }

void Bench::finish() {
  if (on_air_) {
    stop();
  }
  l1_->close();
  l1_.reset();
  for (const ExpectedError& error : expected_errors_) {
    ADD_FAILURE() << "no error " << static_cast<int>(error.code) << " for message "
                  << static_cast<int>(error.message) << " of slot " << error.slot;
  }
  for (const SentTb& tb : tbs_) {
    EXPECT_TRUE(same_bytes(tb.block.bytes(), tb.bytes)) << "L1 has written to a block of tb_dl";
  }
  tbs_.clear();
  drop_rx_data();
  EXPECT_EQ(used_blocks(*tb_dl_, kTbDlBlocks), 0U) << "blocks of tb_dl that L1 has not given back";
  EXPECT_EQ(tb_ul_held(), 0U) << "blocks of tb_ul that L1 has not given back";
  reclaim(*tb_dl_, kTbDlBlocks);
  reclaim(*tb_ul_, options_.tb_ul_blocks);
}

void Bench::drop_rx_data() {
  for (const KeptTb& tb : kept_) {
    EXPECT_TRUE(same_bytes(tb.block.bytes(), tb.bytes)) << "L1 has written to a TB of L2";
  }
  kept_.clear();
}

size_t Bench::tb_ul_held() const {
  return used_blocks(*tb_ul_, options_.tb_ul_blocks) - kept_.size();
}

// --- Control -------------------------------------------------------------------------------------

ErrorCode Bench::control(PhyControlRequest::Type type, const ConfigRequest& config) {
  PhyControlRequest request{};
  request.type = type;
  request.config = config;
  asked_ = type;
  answer_.reset();
  EXPECT_TRUE(phy_ctl_.try_push(request));
  const bool was_on_air = on_air_;
  // The clock stands still in a step, so the answer to Stop may need another one (docs/phy.md 6.5);
  // in real time it takes 4 slots at most (6.4).
  const int64_t last = next_tick_ + (type == PhyControlRequest::Type::Stop ? 4 : 0);
  while (!answer_ && next_tick_ <= last) {
    run_tick(next_tick_, true);
    ++next_tick_;
    if (type == PhyControlRequest::Type::Stop) {
      on_air_ = false;  // from here on L2 is silent
    }
  }
  asked_.reset();
  if (!answer_) {
    ADD_FAILURE() << "no ControlResponse";
    return ErrorCode::MsgSlotErr;
  }
  if (type == PhyControlRequest::Type::Start && *answer_ == ErrorCode::Ok) {
    on_air_ = true;
    next_dl_ = dl_due_ + 1;
  }
  if (type == PhyControlRequest::Type::Stop && *answer_ != ErrorCode::Ok) {
    on_air_ = was_on_air;
  }
  EXPECT_EQ(running_.load(), on_air_);
  return *answer_;
}

void Bench::start(int64_t first_slot, bool configure) {
  if (configure) {
    next_tick_ = std::max(next_tick_, tick_of(first_slot) - 2);
    EXPECT_EQ(control(PhyControlRequest::Type::Config, cell_), ErrorCode::Ok);
  }
  next_tick_ = tick_of(first_slot) - 1;
  EXPECT_EQ(control(PhyControlRequest::Type::Start), ErrorCode::Ok);
}

void Bench::stop() {
  EXPECT_EQ(control(PhyControlRequest::Type::Stop), ErrorCode::Ok);
  // After the answer nothing is open any more, whatever slot it belongs to.
  for (const uint32_t handle : open_) {
    EXPECT_EQ(pdus_.at(handle).written, kNever) << "PDU " << handle << " without a result";
  }
  open_.clear();
  EXPECT_EQ(tb_ul_held(), 0U) << "blocks of tb_ul after Stop";
}

// --- Messages ------------------------------------------------------------------------------------

bool Bench::has_ssb(int64_t slot) const noexcept {
  const int64_t in_period = slot % (int64_t{2} * cell_.ssb.period_ms);
  const int64_t in_half_frame = in_period - 10 * int64_t{cell_.ssb.half_frame};
  // Case C, TS 38.213 V17.14.0 4.1: blocks 2n and 2n + 1 are in slot n of the half frame.
  return in_half_frame >= 0 && in_half_frame < 4 &&
         (cell_.ssb.position_bitmap << (2 * in_half_frame) & 0xC0) != 0;
}

DlSlotRequest& Bench::dl(int64_t slot) {
  const auto found = dl_.find(slot);
  if (found != dl_.end()) {
    return found->second.message;
  }
  DlSlotRequest& message = dl_[slot].message;
  message.dl_tti.slot = message.ul_dci.slot = message.tx_data.slot = slot_point(slot);
  if (has_ssb(slot)) {
    // The cells of the tests have one SS/PBCH block.
    const auto index = static_cast<uint8_t>(std::countl_zero(cell_.ssb.position_bitmap));
    message.dl_tti.ssb.push_back({.block_index = index, .mib = mib_});
  }
  return message;
}

UlTtiRequest& Bench::ul(int64_t slot) {
  const auto found = ul_.find(slot);
  if (found != ul_.end()) {
    return found->second.message;
  }
  UlTtiRequest& message = ul_[slot].message;
  message.slot = slot_point(slot);
  message.pusch_due = slot_point(slot + 5);  // docs/phy.md 5.4
  return message;
}

void Bench::send_dl_in(int64_t slot, int64_t tick) {
  static_cast<void>(dl(slot));
  dl_.at(slot).tick = tick;
}

void Bench::send_ul_in(int64_t slot, int64_t tick) {
  static_cast<void>(ul(slot));
  ul_.at(slot).tick = tick;
}

void Bench::send_extra_dl(int64_t tick, const DlSlotRequest& message, std::span<const uint8_t> tb,
                          std::span<const uint16_t> pdu_indices) {
  ExtraDl& extra = extra_dl_.emplace_back(ExtraDl{.tick = tick, .message = message});
  if (pdu_indices.empty()) {
    return;
  }
  BufferPtr block = tb_dl_->try_acquire();
  if (!block) {
    throw std::runtime_error("tb_dl is empty");
  }
  std::ranges::copy(tb, block.bytes().begin());
  block.set_window(0, static_cast<uint32_t>(tb.size()));
  extra.message.tx_data.tbs.clear();
  for (const uint16_t pdu_index : pdu_indices) {
    extra.message.tx_data.tbs.push_back({.pdu_index = pdu_index, .tb = block.share()});
  }
  tbs_.push_back({.slot = tick + cell_.dl_lead_slots + 1,
                  .block = std::move(block),
                  .bytes = {tb.begin(), tb.end()},
                  .is_extra = true});
}

void Bench::add_tb(int64_t slot, uint16_t pdu_index, std::span<const uint8_t> bytes) {
  BufferPtr block = tb_dl_->try_acquire();
  if (!block) {
    throw std::runtime_error("tb_dl is empty");
  }
  std::ranges::copy(bytes, block.bytes().begin());
  block.set_window(0, static_cast<uint32_t>(bytes.size()));
  // The right of L1 is made when the message is written.
  dl(slot).tx_data.tbs.push_back({.pdu_index = pdu_index, .tb = {}});
  tbs_.push_back({.slot = slot, .block = std::move(block), .bytes = {bytes.begin(), bytes.end()}});
}

UlTtiRequest& Bench::open_request(int64_t slot) {
  UlTtiRequest& request = ul(slot);
  if (ul_[slot].handled || (!ul_[slot].tick && tick_of(slot) < next_tick_)) {
    throw std::logic_error("the tick for the request of slot " + std::to_string(slot) + " is over");
  }
  return request;
}

uint32_t Bench::add(int64_t slot, PuschPdu pdu) {
  pdu.handle = next_handle_++;
  open_request(slot).pusch.push_back(pdu);
  pdus_[pdu.handle] = {.slot = slot,
                       .type = PduType::Pusch,
                       .rnti = pdu.rnti,
                       .harq_id = pdu.harq_id,
                       .tb_size_bytes = pdu.tb_size_bytes,
                       .shape = {.source = UciEntry::Source::Pusch,
                                 .harq = pdu.uci.harq_bits,
                                 .sr = 0,
                                 .csi1 = pdu.uci.csi1_bits,
                                 .csi2 = pdu.uci.csi2_bits},
                       .crc = {},
                       .uci = {},
                       .tb = {}};
  return pdu.handle;
}

uint32_t Bench::add(int64_t slot, PucchPdu pdu) {
  pdu.handle = next_handle_++;
  open_request(slot).pucch.push_back(pdu);
  pdus_[pdu.handle] = {.slot = slot,
                       .type = PduType::Pucch,
                       .rnti = pdu.rnti,
                       .harq_id = 0,
                       .tb_size_bytes = 0,
                       .shape = {.source = static_cast<UciEntry::Source>(pdu.format),
                                 .harq = pdu.harq_bits,
                                 .sr = pdu.sr_bits,
                                 .csi1 = pdu.csi1_bits,
                                 .csi2 = pdu.csi2_bits},
                       .crc = {},
                       .uci = {},
                       .tb = {}};
  return pdu.handle;
}

void Bench::write_dl(int64_t slot, Planned<DlSlotRequest>& planned) {
  DlSlotRequest message = planned.message;
  size_t next = 0;
  for (const SentTb& tb : tbs_) {
    if (tb.slot == slot && !tb.is_extra) {
      message.tx_data.tbs.data()[next++].tb = tb.block.share();  // the size may be a wrong one
    }
  }
  planned.handled = true;
  EXPECT_TRUE(phy_dl_.try_push(message));
}

void Bench::write_ul(int64_t slot, Planned<UlTtiRequest>& planned, int64_t tick) {
  const auto note = [&](uint32_t handle) {
    pdus_.at(handle).written = tick;
    open_.push_back(handle);
  };
  for (const PuschPdu& pdu : planned.message.pusch) {
    note(pdu.handle);
  }
  for (const PucchPdu& pdu : planned.message.pucch) {
    note(pdu.handle);
  }
  planned.handled = true;
  EXPECT_TRUE(phy_ul_.try_push(planned.message)) << "slot " << slot;
}

void Bench::write_extra_dl(int64_t tick) {
  std::erase_if(extra_dl_, [&](const ExtraDl& extra) {
    if (extra.tick == tick) {
      EXPECT_TRUE(phy_dl_.try_push(extra.message));
    }
    return extra.tick == tick;
  });
}

// Those of the usual tick last: they belong to the latest slot.
void Bench::write_messages(int64_t tick) {
  if (!on_air_) {
    write_extra_dl(tick);
    return;
  }
  const int64_t target = tick + cell_.dl_lead_slots + 1;
  if (dl_symbols(cell_.tdd, target) != 0) {
    dl(target);
  }
  if (!options_.is_downlink_only && ul_symbols(cell_.tdd, target) != 0) {
    ul(target);
  }
  for (auto& [slot, planned] : dl_) {
    if (!planned.handled && planned.tick.value_or(tick_of(slot)) == tick) {
      write_dl(slot, planned);
    }
  }
  write_extra_dl(tick);
  for (auto& [slot, planned] : ul_) {
    if (!planned.handled && planned.tick.value_or(tick_of(slot)) == tick) {
      write_ul(slot, planned, tick);
    }
  }
  const auto is_over = [&](const auto& entry) {
    return entry.second.handled && entry.first < target - kSlotsToKeep;
  };
  std::erase_if(dl_, is_over);
  std::erase_if(ul_, is_over);
}

// --- Air -----------------------------------------------------------------------------------------

// The UL frame arrives N_TA,offset before the DL frame leaves (docs/phy.md 1.6); 1 / Tc is
// 480 kHz * 4096.
SampleTime Bench::rx_start(int64_t slot) const noexcept {
  return slot_start_sample(slot, static_cast<uint32_t>(slot_samples())) -
         int64_t{cell_.n_ta_offset_tc} * cell_.sample_rate_hz / 1'966'080'000;
}

void Bench::write_samples(int64_t slot) {
  const Air air = air_.contains(slot) ? air_[slot] : Air{};
  air_.erase(slot);
  const std::vector<cs16>& samples = air.samples.empty() ? silence_ : air.samples;
  if (samples.size() != silence_.size()) {
    throw std::invalid_argument("not the samples of one slot");
  }
  static_cast<void>(rx_chunk_.free_slots());  // orders the samples after L1's last look at them
  const auto length = static_cast<uint32_t>(slot_samples());
  const uint32_t good = length - std::min(air.lost, length);
  const std::span<cs16> place =
      rx_samples_.subspan(static_cast<size_t>(slot) % kRingSlots * samples.size(), samples.size());
  for (size_t antenna = 0; antenna < cell_.n_rx; ++antenna) {
    std::copy_n(samples.begin() + static_cast<ptrdiff_t>(antenna * length), good,
                place.begin() + static_cast<ptrdiff_t>(antenna * length));
  }
  const SampleTime begin = rx_start(slot);
  const auto push = [&](uint32_t first, uint32_t count, uint32_t lost) {
    EXPECT_TRUE(rx_chunk_.try_push({.slot = slot_point(slot),
                                    .time = begin + first,
                                    .first_sample = first,
                                    .count = count,
                                    .lost = lost}));
  };
  const uint32_t packet = length / options_.rx_packets;
  for (uint32_t first = 0; first < good; first += packet) {
    push(first, std::min(packet, good - first), 0);
  }
  if (good < length) {
    push(good, length - good, length - good);
  }
  received_.push_back(slot);
}

// --- Time ----------------------------------------------------------------------------------------

void Bench::run_until(int64_t tick) {
  uint32_t waiting = 0;
  for (; next_tick_ <= tick; ++next_tick_) {
    ++waiting;
    const bool stepping = waiting == options_.ticks_per_step || next_tick_ == tick;
    run_tick(next_tick_, stepping);
    waiting = stepping ? 0 : waiting;
  }
}

void Bench::run_tick(int64_t tick, bool stepping) {
  if (on_air_ && !options_.is_downlink_only && ul_symbols(cell_.tdd, tick - 1) != 0) {
    write_samples(tick - 1);
  }
  const SampleTime end = rx_start(tick + clock_lead_);
  clock_end_ = std::max(clock_end_, end);
  clock_.observe(clock_end_);
  write_messages(tick);
  if (stepping) {
    step(tick);
  }
}

void Bench::step(int64_t tick) {
  ASSERT_LE(received_.size(), kUlSlotsPerStep) << "more than a step can take";
  // As the producers do; in stepped mode this must not start anything (docs/phy.md 6.5).
  l1_->dl_notifier().notify();
  l1_->ul_notifier().notify();
  if (options_.pause_us != 0) {
    std::this_thread::sleep_for(std::chrono::microseconds(options_.pause_us));
    EXPECT_EQ(ind_rx_.size() + ind_ul_.size() + ind_dl_.size() + tx_slot_.size(), 0U)
        << "L1 has worked before step()";
  }
  dl_due_ = tick + cell_.dl_lead_slots + 1;
  expect_late_messages();
  const uint32_t ran_slot = ran_slot_.prepare();
  const uint32_t radio_tx = radio_tx_.prepare();
  l1_->step(slot_point(dl_due_));
  EXPECT_TRUE(tx_slot_.size() == 0 || radio_tx_.prepare() != radio_tx) << "radio-tx sleeps on";
  collect(tick);
  EXPECT_TRUE(!answer_ || !asked_ || ran_slot_.prepare() != ran_slot) << "ran-slot sleeps on";
  received_.clear();
}

// A DL message is late if its slot is due in a step that does not see it. The request for an UL
// slot is looked for with its samples, or already with those of the UL slot before it, if that one
// is processed (docs/phy.md 6.4).
void Bench::expect_late_messages() {
  if (!on_air_) {
    return;
  }
  for (int64_t slot = next_dl_; slot <= dl_due_; ++slot) {
    if (dl_symbols(cell_.tdd, slot) != 0 && !(dl_.contains(slot) && dl_[slot].handled)) {
      late_.push_back({.slot = slot, .message = MessageId::DlTti, .code = ErrorCode::LateRequest});
    }
  }
  const auto look_for = [&](int64_t slot) {
    const bool is_there = ul_.contains(slot) && ul_[slot].handled;
    if (!is_there && slot > last_wanted_) {
      late_.push_back({.slot = slot, .message = MessageId::UlTti, .code = ErrorCode::LateRequest});
    }
    last_wanted_ = std::max(last_wanted_, slot);
    return is_there;
  };
  for (const int64_t slot : received_) {
    const bool was_late = std::ranges::find(late_slots_, slot) != late_slots_.end();
    const bool is_processed = look_for(slot) && !was_late;
    if (is_processed && ul_symbols(cell_.tdd, slot) == kAllSymbols &&
        ul_symbols(cell_.tdd, slot + 1) != 0 && !look_for(slot + 1)) {
      late_slots_.push_back(slot + 1);
    }
  }
}

// --- Results -------------------------------------------------------------------------------------

void Bench::collect(int64_t tick) {
  collect_sent(tick);
  Event event{};
  event.tick = tick;
  event.ring = Event::Ring::Rx;
  while (ind_rx_.try_pop(event.indication)) {
    take(event);
  }
  event.ring = Event::Ring::Ul;
  while (ind_ul_.try_pop(event.indication)) {
    take(event);
  }
  event.ring = Event::Ring::Dl;
  while (ind_dl_.try_pop(event.indication)) {
    EXPECT_FALSE(asked_ && answer_) << "an event behind the ControlResponse";
    take(event);
  }
  for (const ExpectedError& error : late_) {
    ADD_FAILURE() << "no LateRequest for "
                  << (error.message == MessageId::DlTti ? "DL slot " : "UL slot ") << error.slot;
  }
  late_.clear();
  check_open_pdus(tick);
  check_dl_blocks();
}

void Bench::collect_sent(int64_t tick) {
  TxSlot sent{};
  for (; on_air_ && next_dl_ <= dl_due_; ++next_dl_) {
    const uint16_t symbols = dl_symbols(cell_.tdd, next_dl_);
    if (symbols == 0) {
      continue;
    }
    if (!tx_slot_.try_pop(sent)) {
      ADD_FAILURE() << "slot " << next_dl_ << " has not been sent";
      continue;
    }
    EXPECT_EQ(sent.slot, slot_point(next_dl_));
    EXPECT_EQ(sent.time, slot_start_sample(next_dl_, static_cast<uint32_t>(slot_samples())));
    EXPECT_EQ(sent.tx_active_mask & ~symbols, 0) << "symbols that are not DL";
    const std::span<const cs16> samples = tx_samples_.subspan(
        static_cast<size_t>(next_dl_) % kRingSlots * slot_samples(), slot_samples());
    for (size_t l = 0; l < kSymbols; ++l) {
      if ((sent.tx_active_mask >> l & 1) == 0) {
        const auto of_symbol = samples.subspan(symbol_start(cell_.fft_size, l),
                                               cp_length(cell_.fft_size, l) + cell_.fft_size);
        EXPECT_TRUE(std::ranges::all_of(of_symbol, [](cs16 x) { return x.i == 0 && x.q == 0; }))
            << "a signal in symbol " << l << " of slot " << next_dl_
            << ", which is not in tx_active_mask";
      }
    }
    sent_[next_dl_] = {
        .tick = tick, .symbols = sent.tx_active_mask, .samples = {samples.begin(), samples.end()}};
  }
  while (tx_slot_.try_pop(sent)) {
    ADD_FAILURE() << "unexpected TxSlot, slot index " << slot_index(sent.slot);
  }
}

void Bench::take(const Event& event) {
  Event& kept = events_.emplace_back(event);
  const PhyIndication& indication = kept.indication;
  using Type = PhyIndication::Type;
  using Ring = Event::Ring;
  switch (indication.type) {
    case Type::Crc:
      EXPECT_EQ(event.ring, Ring::Ul);
      take_crc(kept, indication.crc);
      return;
    case Type::RxData:
      EXPECT_EQ(event.ring, Ring::Ul);
      take_rx_data(kept, indication.rx_data);
      return;
    case Type::Uci:
      EXPECT_EQ(event.ring, Ring::Ul);
      take_uci(kept, indication.uci);
      return;
    case Type::Rach:
      EXPECT_EQ(event.ring, Ring::Rx);
      return;
    case Type::Error:
      take_error(kept, indication.error);
      return;
    case Type::Control:
      EXPECT_EQ(event.ring, Ring::Dl);
      if (!asked_ ||
          static_cast<uint8_t>(indication.control.message) != static_cast<uint8_t>(*asked_)) {
        ADD_FAILURE() << "a ControlResponse that nobody has asked for";
        return;
      }
      answer_ = indication.control.code;
      return;
    case Type::Slot:
      break;
  }
  ADD_FAILURE() << "L1 makes no event of type " << static_cast<int>(indication.type);
}

Bench::PduRecord* Bench::find(const Event& event, uint32_t handle, uint16_t rnti) {
  const auto found = pdus_.find(handle);
  if (found == pdus_.end() || found->second.written == kNever) {
    ADD_FAILURE() << "a result for the unknown PDU " << handle;
    return nullptr;
  }
  PduRecord& pdu = found->second;
  EXPECT_EQ(event.indication.slot, slot_point(pdu.slot)) << "PDU " << handle;
  EXPECT_EQ(rnti, pdu.rnti) << "PDU " << handle;
  return &pdu;
}

void Bench::take_crc(const Event& event, const CrcEntry& entry) {
  PduRecord* const pdu = find(event, entry.handle, entry.rnti);
  if (pdu == nullptr) {
    return;
  }
  EXPECT_EQ(pdu->type, PduType::Pusch) << "a Crc for the PUCCH " << entry.handle;
  EXPECT_FALSE(pdu->crc.has_value()) << "a second Crc for PDU " << entry.handle;
  EXPECT_EQ(entry.harq_id, pdu->harq_id);
  if (entry.pusch.state == DetState::Present) {
    EXPECT_GE(entry.pusch.margin_db, 0);
    EXPECT_TRUE(std::isfinite(entry.sinr_db) && std::isfinite(entry.rsrp_dbfs) &&
                std::isfinite(entry.rssi_dbfs) && std::isfinite(entry.cfo_hz));
    EXPECT_TRUE(entry.n_cb >= 1 && entry.n_cb <= 16) << int{entry.n_cb};
    const uint32_t all = (1U << entry.n_cb) - 1;
    EXPECT_EQ(entry.cb_ok_mask & ~all, 0U);
    if (entry.tb_ok) {
      EXPECT_EQ(entry.cb_ok_mask, all);
      EXPECT_FALSE(entry.deadline_hit);
    }
  } else {
    EXPECT_FALSE(entry.tb_ok) << "nothing was decoded";
    if (entry.pusch.state == DetState::Dtx) {
      EXPECT_LT(entry.pusch.margin_db, 0);
    }
  }
  pdu->crc = entry;
}

void Bench::take_rx_data(const Event& event, const RxDataEntry& entry) {
  // First of all the right to the block, whatever else is wrong.
  BufferPtr block = BufferPtr::adopt(entry.tb);
  if (!block) {
    ADD_FAILURE() << "RxData without a block";
    return;
  }
  events_.back().tb.assign(block.bytes().begin(), block.bytes().end());
  const std::vector<uint8_t>& bytes = events_.back().tb;
  if (options_.keep_rx_data) {
    kept_.push_back({.block = std::move(block), .bytes = bytes});
  }
  PduRecord* const pdu = find(event, entry.handle, entry.rnti);
  if (pdu == nullptr) {
    return;
  }
  // The element before this one, docs/phy.md 6.1.
  const PhyIndication* const before =
      events_.size() < 2 ? nullptr : &events_[events_.size() - 2].indication;
  EXPECT_TRUE(before != nullptr && before->type == PhyIndication::Type::Crc &&
              before->crc.handle == entry.handle && before->crc.tb_ok)
      << "RxData does not follow the Crc of its PDU " << entry.handle;
  EXPECT_EQ(entry.harq_id, pdu->harq_id);
  EXPECT_EQ(bytes.size(), pdu->tb_size_bytes);
  ++pdu->rx_data;
  pdu->tb = bytes;
}

void Bench::take_uci(const Event& event, const UciEntry& entry) {
  PduRecord* const pdu = find(event, entry.handle, entry.rnti);
  if (pdu == nullptr) {
    return;
  }
  EXPECT_FALSE(pdu->shape.is_empty()) << "a Uci for the PUSCH without UCI " << entry.handle;
  EXPECT_FALSE(pdu->uci.has_value()) << "a second Uci for PDU " << entry.handle;
  EXPECT_EQ(entry.source, pdu->shape.source);
  std::vector<bool> used(8 * kMaxUciBytes);
  const auto check = [&](const UciPart& part, uint16_t n_bits, const char* name) {
    SCOPED_TRACE(std::string(name) + " of PDU " + std::to_string(entry.handle));
    ASSERT_EQ(part.n_bits, n_bits);
    ASSERT_LE(size_t{part.bit_offset} + part.n_bits, used.size());
    for (size_t i = part.bit_offset; i < size_t{part.bit_offset} + part.n_bits; ++i) {
      EXPECT_FALSE(used[i]) << "bit " << i << " belongs to two parts";
      used[i] = true;
    }
    if (n_bits == 0) {
      return;
    }
    if (part.detection.state == DetState::Present) {
      // Only 12 bits and more have a CRC; those of format 2 are coded together.
      const uint32_t coded = entry.source == UciEntry::Source::Pusch
                                 ? n_bits
                                 : uint32_t{pdu->shape.harq} + pdu->shape.sr + pdu->shape.csi1;
      EXPECT_EQ(part.crc == CrcStatus::NotPresent, coded <= 11);
      EXPECT_GE(part.detection.margin_db, 0);
    } else if (part.detection.state == DetState::Dtx) {
      EXPECT_LT(part.detection.margin_db, 0);
    }
  };
  check(entry.harq, pdu->shape.harq, "HARQ-ACK");
  check(entry.sr, pdu->shape.sr, "SR");
  check(entry.csi1, pdu->shape.csi1, "CSI part 1");
  check(entry.csi2, pdu->shape.csi2, "CSI part 2");
  pdu->uci = entry;
}

void Bench::take_error(const Event& event, const ErrorIndication& error) {
  if (error.message == MessageId::Config) {
    EXPECT_EQ(asked_, PhyControlRequest::Type::Config);
    return;  // the test looks at the order and the field
  }
  const auto matches = [&](const ExpectedError& expected) {
    return event.indication.slot == expected.undefined_slot.value_or(slot_point(expected.slot)) &&
           error.message == expected.message && error.code == expected.code &&
           error.pdu_type == expected.pdu_type && error.rnti == expected.rnti &&
           error.pdu == expected.pdu;
  };
  // The ring belongs to the thread that finds the error (docs/phy.md 6.1, 6.4).
  const bool is_of_l1_ul = error.pdu_type == PduType::Pusch || error.pdu_type == PduType::Pucch;
  const auto ring = error.message != MessageId::UlTti ? Event::Ring::Dl
                    : is_of_l1_ul                     ? Event::Ring::Ul
                                                      : Event::Ring::Rx;
  EXPECT_EQ(event.ring, ring) << "error " << static_cast<int>(error.code) << " in another ring";
  // The result of the PDU closes it, so its error comes before.
  if (is_of_l1_ul) {
    if (const PduRecord* const pdu = find(event, error.pdu, error.rnti); pdu != nullptr) {
      EXPECT_FALSE(error.pdu_type == PduType::Pusch ? pdu->crc.has_value() : pdu->uci.has_value())
          << "an error behind the result of PDU " << error.pdu;
    }
  }
  for (std::vector<ExpectedError>* const list : {&late_, &expected_errors_}) {
    const auto found = std::find_if(list->begin(), list->end(), matches);
    if (found != list->end()) {
      list->erase(found);
      return;
    }
  }
  if (std::none_of(tolerated_errors_.begin(), tolerated_errors_.end(), matches)) {
    ADD_FAILURE() << "unexpected error " << static_cast<int>(error.code) << " for message "
                  << static_cast<int>(error.message) << ", slot index "
                  << slot_index(event.indication.slot) << ", PDU type "
                  << static_cast<int>(error.pdu_type) << ", PDU " << error.pdu << ", RNTI "
                  << error.rnti;
  }
}

// When step() returns, every PDU of an UL slot that was in the rings has its results.
void Bench::check_open_pdus(int64_t tick) {
  std::erase_if(open_, [&](uint32_t handle) {
    const PduRecord& pdu = pdus_.at(handle);
    const bool has_crc = pdu.type != PduType::Pusch || pdu.crc.has_value();
    const bool has_uci = pdu.shape.is_empty() || pdu.uci.has_value();
    const bool is_due = pdu.slot < tick;
    const bool is_complete = has_crc && has_uci;
    if (is_due && !asked_) {
      EXPECT_TRUE(is_complete) << "PDU " << handle << " of slot " << pdu.slot
                               << " has no result after the step";
    }
    if (is_complete) {
      EXPECT_EQ(pdu.rx_data, pdu.crc.has_value() && pdu.crc->tb_ok ? 1U : 0U)
          << "RxData of PDU " << handle;
    }
    return is_complete || (is_due && !asked_);
  });
}

// L1 needs a TB only until the slot is encoded; also for a message that it does not use.
void Bench::check_dl_blocks() const {
  for (const SentTb& tb : tbs_) {
    if (tb.slot <= dl_due_) {
      EXPECT_EQ(tb.block.block()->refs.load(std::memory_order_acquire), 1U)
          << "rights to a TB of slot " << tb.slot;
    }
  }
}

const CrcEntry& Bench::crc(uint32_t handle) {
  const std::optional<CrcEntry>& entry = pdus_.at(handle).crc;
  if (!entry) {
    throw std::logic_error("no Crc for PDU " + std::to_string(handle));
  }
  return *entry;
}

const UciEntry* Bench::uci(uint32_t handle) {
  const PduRecord& pdu = pdus_.at(handle);
  if (pdu.shape.is_empty()) {
    return nullptr;
  }
  if (!pdu.uci) {
    throw std::logic_error("no Uci for PDU " + std::to_string(handle));
  }
  return &*pdu.uci;
}

const std::vector<uint8_t>& Bench::tb(uint32_t handle) { return pdus_.at(handle).tb; }

std::vector<RachEntry> Bench::rach(int64_t slot) const {
  std::vector<RachEntry> found;
  for (const Event& event : events_) {
    if (event.indication.type == PhyIndication::Type::Rach &&
        event.indication.slot == slot_point(slot)) {
      found.push_back(event.indication.rach);
    }
  }
  return found;
}

std::vector<uint8_t> Bench::bits(const UciEntry& entry, const UciPart& part) {
  std::vector<uint8_t> result;
  for (size_t i = part.bit_offset; i < size_t{part.bit_offset} + part.n_bits; ++i) {
    result.push_back(entry.payload.at(i / 8) >> (7 - i % 8) & 1);
  }
  return result;
}

}  // namespace gstack::phy::backend
