#include "phy/processor/ul_intake.h"

#include <algorithm>
#include <array>
#include <bit>
#include <limits>

#include "phy/ofdm/symbol_timing.h"
#include "phy/processor/ul_schedule.h"

namespace gstack::phy {
namespace {

constexpr FftPlanning planning(bool realtime) noexcept {
  return realtime ? FftPlanning::Measured : FftPlanning::Estimated;
}

// A list carries its length, and a wrong one must not lead beyond the message. false: it was wrong.
template <class T, size_t N>
bool cut_to_capacity(StaticVector<T, N>& list) noexcept {
  const bool is_valid = list.size() <= N;
  list.resize(std::min(list.size(), N));
  return is_valid;
}

// false: MsgSlotErr. Whatever is wrong, the lists can be read afterwards.
bool check_format(UlTtiRequest& request) noexcept {
  bool is_valid = cut_to_capacity(request.pusch);
  is_valid = cut_to_capacity(request.pucch) && is_valid;
  is_valid = cut_to_capacity(request.prach) && is_valid;
  is_valid = cut_to_capacity(request.harq_release) && is_valid;
  // The earliest tick after the slot whose results L2 can still use.
  return is_valid && (request.pusch.empty() || slot_distance(request.pusch_due, request.slot) >= 2);
}

UlSlotJob::Type job_type(L1Control::Type type) noexcept {
  switch (type) {
    case L1Control::Type::Config:
      return UlSlotJob::Type::Config;
    case L1Control::Type::Start:
      return UlSlotJob::Type::Start;
    case L1Control::Type::Stop:
      return UlSlotJob::Type::Stop;
    case L1Control::Type::Step:
      break;
  }
  return UlSlotJob::Type::Step;
}

}  // namespace

UlIntake::UlIntake(const L1Options& options, const L1Ports& ports, CpuL1Rings& rings,
                   std::span<ResourceGrid> grids)
    : realtime_(options.realtime),
      ports_(ports),
      rings_(rings),
      grids_(grids),
      demodulator_(options.max_fft_size, planning(options.realtime)),
      prach_(options.max_fft_size, options.max_n_rx, planning(options.realtime)),
      no_grid_(metrics::counter("ul_grid_empty")),
      dropped_(metrics::counter("ind_rx_dropped")),
      symbol_us_(metrics::histogram("stage_us", "l1_ofdm")),
      prach_us_(metrics::histogram("stage_us", "l1_prach")),
      prach_event_(trace::event("l1_prach")) {}

bool UlIntake::serve() noexcept {
  L1Control control{};
  // The control element first: what was written before it is in the other rings by now.
  const bool has_control = !is_stopping_ && rings_.l1_ctl.try_pop(control);
  const bool has_worked = (has_control || realtime_) && take_rings();
  if (has_control) {
    handle(control);
  }
  if (is_stopping_ && (!reception_.is_received || ports_.clock.now_ns() >= stop_limit_ns())) {
    finish_stop();
    return true;
  }
  return has_control || has_worked;
}

void UlIntake::sleep(uint32_t seen) noexcept {
  if (is_stopping_) {
    static_cast<void>(rings_.rx.wait_until(seen, stop_limit_ns()));
  } else {
    rings_.rx.wait(seen);
  }
}

// Samples that come later than ever planned must not hold up a Stop: the answer is due within four
// slots, also if the radio has nothing more to say.
int64_t UlIntake::stop_limit_ns() const noexcept {
  constexpr int64_t kLatestArrivalNs = 150'000;
  return ports_.clock.slot_start_ns(reception_.slot + 1) + kLatestArrivalNs;
}

int64_t UlIntake::slot_on_air() const noexcept {
  return slot_count_at(ports_.clock.sample_now(), cell_->slot_samples);
}

bool UlIntake::take_rings() noexcept {
  bool has_worked = false;
  for (RxChunk chunk{}; ports_.rx_chunk.try_pop(chunk);) {
    has_worked = true;
    if (is_on_) {
      take(chunk);
    }
  }
  // Behind the samples, so that a request which is still in time finds its slot.
  return (cell_ != nullptr && pass_late(sought_)) || has_worked;
}

void UlIntake::handle(const L1Control& control) noexcept {
  switch (control.type) {
    case L1Control::Type::Config:
      cell_ = control.context;
      break;
    case L1Control::Type::Start:
      is_on_ = true;
      // A slot that has begun already is not complete.
      sought_ = slot_on_air();
      reception_ = {};
      reception_.slot = sought_;
      break;
    case L1Control::Type::Stop:
      is_stopping_ = true;  // passed on by finish_stop()
      return;
    case L1Control::Type::Step:
      break;
  }
  pass(job_type(control.type), control.context);
}

void UlIntake::finish_stop() noexcept {
  if (reception_.is_received) {
    finish_slot();
  }
  if (has_awaited_) {
    pass_late(awaited_);
    has_awaited_ = false;
  }
  static_cast<void>(pass_late(std::numeric_limits<int64_t>::max()));
  is_on_ = false;
  is_stopping_ = false;
  pass(UlSlotJob::Type::Stop, nullptr);
}

// --- Requests ------------------------------------------------------------------------------------

bool UlIntake::has_head() noexcept {
  while (!has_head_ && ports_.phy_ul.try_pop(head_.request)) {
    head_.is_usable = check_format(head_.request);
    has_head_ = belongs_to_slot(head_.request);
    if (!has_head_ || !head_.is_usable) {
      error(head_.request.slot, ErrorCode::MsgSlotErr, PduType::None, 0);
    }
    if (has_head_) {
      head_.slot = slot_count_near(head_.request.slot, slot_on_air());
    } else {
      pass_late(head_.request);  // no slot will ever ask for it
    }
  }
  return has_head_;
}

// Whether the slot has UL symbols, and a tick can have asked for it already.
bool UlIntake::belongs_to_slot(const UlTtiRequest& request) const noexcept {
  const SlotPoint slot = request.slot;
  if (slot.hsfn >= kHyperFrames || slot.sfn >= kFrames || slot.slot >= kSlotsPerFrame ||
      cell_->symbols.ul[slot.slot] == 0) {
    return false;
  }
  // Tick k is for slot k + dl_lead_slots + 1. It may come up to N_TA,offset before slot k begins.
  return slot_count_near(slot, slot_on_air()) <=
         slot_on_air() + 1 + cell_->config.dl_lead_slots + 1;
}

void UlIntake::look_for(int64_t slot) noexcept {
  if (slot <= sought_) {
    return;
  }
  if (has_awaited_) {  // its samples have not come, not even as lost ones
    pass_late(awaited_);
    has_awaited_ = false;
  }
  static_cast<void>(pass_late(slot - 1));
  sought_ = slot;
  if (!has_head() || head_.slot != slot) {
    error(slot_point(slot), ErrorCode::LateRequest, PduType::None, 0);
  } else if (head_.is_usable) {
    awaited_ = head_.request;
    has_awaited_ = true;
    has_head_ = false;
  }
  // Else pass_late() finds it in its turn, behind the slot before.
}

bool UlIntake::pass_late(int64_t last_slot) noexcept {
  bool has_passed = false;
  while (has_head() && head_.slot <= last_slot) {
    pass_late(head_.request);
    has_head_ = false;
    has_passed = true;
  }
  return has_passed;
}

void UlIntake::pass_late(const UlTtiRequest& request) noexcept {
  job_.type = UlSlotJob::Type::Late;
  job_.grid = kNoGrid;
  job_.lost_samples = 0;
  job_.has_next = false;
  job_.context = nullptr;
  job_.request = request;
  pass(job_);
}

// --- Samples -------------------------------------------------------------------------------------

void UlIntake::take(const RxChunk& chunk) noexcept {
  const int64_t slot = slot_count_near(chunk.slot, slot_on_air());
  if (slot != reception_.slot) {
    if (reception_.is_received) {  // the rest of its samples has not come, not even as lost ones
      finish_slot();
    }
    reception_ = {};
    reception_.slot = slot;
  }
  const uint32_t end = chunk.first_sample + chunk.count;
  reception_.n_samples += chunk.count - chunk.lost;
  const auto first_ul =
      static_cast<size_t>(std::countr_zero(cell_->symbols.ul[slot_point(slot).slot]));
  if (!reception_.is_expected && end > symbol_start(cell_->config.fft_size, first_ul)) {
    begin_slot();
  }
  if (!reception_.is_received) {
    return;
  }
  // Nothing is missing so far. What was too late to be read, no later chunk makes good.
  if (reception_.n_samples == end && !demodulate(end)) {
    reception_.n_samples = 0;
  }
  if (end == cell_->slot_samples) {
    finish_slot();
  }
}

// The first UL symbol of the slot is on air.
void UlIntake::begin_slot() noexcept {
  reception_.is_expected = true;
  look_for(reception_.slot);
  if (!has_awaited_ || reception_.slot != sought_) {
    return;
  }
  reception_.is_received = true;
  request_ = awaited_;
  has_awaited_ = false;
  if (!rings_.grid_free.try_pop(reception_.grid)) {
    reception_.grid = kNoGrid;
    no_grid_.add();
  }
}

bool UlIntake::demodulate(uint32_t n_samples) noexcept {
  if (reception_.grid == kNoGrid) {
    return true;
  }
  if (is_overwritten(reception_.slot)) {
    return false;
  }
  const SlotPoint slot = slot_point(reception_.slot);
  ResourceGrid& grid = grids_[reception_.grid];
  for (uint8_t& l = reception_.next_symbol;
       l < kSymbolsPerSlot && symbol_start(cell_->config.fft_size, l + size_t{1}) <= n_samples;
       ++l) {
    if ((cell_->symbols.ul[slot.slot] >> l & 1) == 0) {
      continue;
    }
    const int64_t begin_ns = ports_.clock.now_ns();
    for (size_t antenna = 0; antenna < cell_->config.n_rx; ++antenna) {
      demodulator_.demodulate_symbol(cell_->rx, slot.slot, l, samples_of(reception_.slot, antenna),
                                     grid.symbol(antenna, l));
    }
    symbol_us_.record(static_cast<uint64_t>(ports_.clock.now_ns() - begin_ns) / 1'000);
  }
  return !is_overwritten(reception_.slot);
}

void UlIntake::finish_slot() noexcept {
  reception_.is_received = false;
  const UlTtiRequest* const next = next_request();  // may pass on others, so it comes first
  job_.type = reception_.grid == kNoGrid ? UlSlotJob::Type::Late : UlSlotJob::Type::Slot;
  job_.grid = reception_.grid;
  job_.lost_samples = cell_->slot_samples - reception_.n_samples;
  job_.has_next = next != nullptr;
  job_.context = nullptr;
  job_.request = request_;
  if (next != nullptr) {
    job_.next = *next;
  }
  pass(job_);
  if (job_.lost_samples == 0 && !request_.prach.empty()) {
    const int64_t begin_ns = ports_.clock.now_ns();
    find_preambles();
    prach_us_.record(static_cast<uint64_t>(ports_.clock.now_ns() - begin_ns) / 1'000);
  }
}

const UlTtiRequest* UlIntake::next_request() noexcept {
  constexpr uint16_t kFullSlot = (1U << kSymbolsPerSlot) - 1;
  const int64_t next = reception_.slot + 1;
  // After a Stop L2 owes no request any more.
  if (is_stopping_ || cell_->symbols.ul[slot_point(next).slot] == 0) {
    return nullptr;
  }
  // Behind a full UL slot the request has to be there by now. Behind a special slot it has time
  // until the first symbol.
  if (cell_->symbols.ul[slot_point(reception_.slot).slot] == kFullSlot) {
    look_for(next);
    return has_awaited_ ? &awaited_ : nullptr;
  }
  return has_head() && head_.slot == next && head_.is_usable ? &head_.request : nullptr;
}

void UlIntake::find_preambles() noexcept {
  const trace::Scope scope(prach_event_, slot_index(request_.slot));
  const int64_t slot = reception_.slot;
  std::array<std::span<const cs16>, 2> samples;  // CpuL1 has at most two antennas
  for (size_t antenna = 0; antenna < cell_->config.n_rx; ++antenna) {
    samples[antenna] = samples_of(slot, antenna);
  }
  for (size_t i = 0; i < request_.prach.size(); ++i) {
    const PrachPdu& pdu = request_.prach[i];
    const uint32_t n_symbols = uint32_t{pdu.n_occasions_time} * cell_->prach.shape.n_symbols;
    if (!is_valid(cell_->prach, pdu) || (symbol_range(pdu.start_symbol, n_symbols) &
                                         ~uint32_t{cell_->symbols.ul[request_.slot.slot]}) != 0) {
      error(request_.slot, ErrorCode::InvalidPdu, PduType::Prach, static_cast<uint32_t>(i));
      continue;
    }
    for (size_t occasion = 0; occasion < pdu.n_occasions_time; ++occasion) {
      if (is_overwritten(slot)) {
        return;
      }
      prach_.detect(cell_->prach, pdu, occasion, std::span(samples).first(cell_->config.n_rx),
                    preambles_);
      if (is_overwritten(slot)) {
        return;
      }
      PhyIndication indication{};
      indication.type = PhyIndication::Type::Rach;
      indication.slot = request_.slot;
      for (const RachEntry& preamble : preambles_) {
        indication.rach = preamble;
        push(indication);
      }
    }
  }
}

size_t UlIntake::ring_slots() const noexcept {
  return ports_.rx_samples.size() / (size_t{cell_->slot_samples} * cell_->config.n_rx);
}

// radio-rx takes the place for another slot only behind free_slots() of rx_chunk, a whole ring of
// slots later. If this thread has popped later chunks by then, its reads of these samples are over.
// If it has not, is_overwritten() tells.
std::span<const cs16> UlIntake::samples_of(int64_t slot, size_t antenna) const noexcept {
  const size_t length = cell_->slot_samples;
  const size_t place = slot_index(slot_point(slot)) % ring_slots();
  return ports_.rx_samples.subspan((place * cell_->config.n_rx + antenna) * length, length);
}

// radio-rx does not wait for this thread. The slot that comes to this place has the same number in
// its frame, so with its samples a PUSCH or an UCI would even seem to be right.
bool UlIntake::is_overwritten(int64_t slot) const noexcept {
  const int64_t next = slot + static_cast<int64_t>(ring_slots());
  return ports_.clock.sample_now() > slot_start_sample(next, cell_->slot_samples);
}

// --- Output --------------------------------------------------------------------------------------

void UlIntake::pass(UlSlotJob::Type type, const CellContext* context) noexcept {
  job_.type = type;
  job_.grid = kNoGrid;
  job_.lost_samples = 0;
  job_.has_next = false;
  job_.context = context;
  pass(job_);
}

// Late requests can come in larger numbers than ul_job holds. l1-ul makes room without waiting for
// this thread, and tells it whenever it has taken something else than a Slot: of those there are
// never more than grids, half of what the ring holds.
void UlIntake::pass(const UlSlotJob& job) noexcept {
  for (;;) {
    const uint32_t seen = rings_.rx.prepare();
    if (rings_.ul_job.try_push(job)) {
      rings_.ul.notify();
      return;
    }
    rings_.rx.wait(seen);
  }
}

void UlIntake::error(SlotPoint slot, ErrorCode code, PduType type, uint32_t pdu) noexcept {
  PhyIndication indication{};
  indication.type = PhyIndication::Type::Error;
  indication.slot = slot;
  indication.error = {
      .message = MessageId::UlTti, .code = code, .pdu_type = type, .rnti = 0, .pdu = pdu};
  push(indication);
}

void UlIntake::push(const PhyIndication& indication) noexcept {
  if (!ports_.ind_rx.try_push(indication)) {
    dropped_.add();
  }
}

}  // namespace gstack::phy
