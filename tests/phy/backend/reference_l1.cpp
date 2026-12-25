#include "tests/phy/backend/reference_l1.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <map>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

#include "common/exec/worker_pool.h"
#include "phy/common/frequency.h"
#include "phy/common/resource_grid.h"
#include "phy/crc/crc.h"
#include "phy/downlink/csi_rs.h"
#include "phy/downlink/pdcch.h"
#include "phy/downlink/pdsch.h"
#include "phy/downlink/ssb.h"
#include "phy/ldpc/cpu/cpu_decoder.h"
#include "phy/ldpc/rate_match.h"
#include "phy/ofdm/modulator.h"
#include "tests/phy/backend/messages_from_vectors.h"
#include "tests/phy/backend/reference_receiver.h"

namespace gstack::phy::backend {
namespace {

// Everything that a valid ConfigRequest gives the DL.
struct Transmitter {
  ConfigRequest cell{};
  SsbEncoder ssb;
  PdcchEncoder pdcch;
  PdschEncoder pdsch;
  CsiRsGenerator csi_rs;
  OfdmTxTables tables;
};

// A HARQ process of a UE, docs/phy.md 6.1.
struct Record {
  LdpcSegmentation code{};
  uint32_t tb_size_bytes = 0, tbs_lbrm_bytes = 0;
  uint8_t base_graph = 0;
  uint64_t rows = 0;
  std::vector<AlignedVector<int8_t>> llr;  // by code block
  uint32_t ok = 0;                         // bit r: code block r is right
  BufferPtr block;
};

using ProcessKey = std::pair<uint16_t, uint8_t>;  // RNTI, HARQ process

class ReferenceL1 final : public L1 {
 public:
  ReferenceL1(const L1Options& options, Fault fault)
      : options_(options),
        fault_(fault),
        modulator_(options.max_fft_size, FftPlanning::Estimated),
        grid_(options.max_n_tx, options.max_carrier_n_rb),
        receiver_(options, fault) {}

  Result<void> open(const L1Ports& ports) override {
    ports_ = std::make_unique<L1Ports>(ports);
    ports.tb_ul.bind_owner();
    Result<std::unique_ptr<WorkerPool>> pool = WorkerPool::create({}, {}, ports.clock);
    if (!pool) {
      return pool.error();
    }
    pool_ = std::move(pool).value();
    decoder_ = std::make_unique<CpuLdpcDecoder>(*pool_, std::span<const WorkerSpec>(), ports.clock,
                                                LdpcCosts{});
    if (is(Fault::WorksOnNotify)) {
      watcher_ = std::thread([this] { watch(); });
    }
    return {};
  }
  void close() noexcept override {
    last_block_.reset();
    if (watcher_.joinable()) {
      closing_.store(true);
      dl_.notify();
      watcher_.join();
    }
    records_.clear();
    kept_.clear();
    late_ref_.reset();
    ports_.reset();
  }
  Notifier& dl_notifier() noexcept override { return dl_; }
  Notifier& ul_notifier() noexcept override { return ul_; }
  uint32_t dl_budget_us() const noexcept override {
    return is(Fault::DlBudgetOfAnotherBackend) ? 280 : 220;
  }

  // An exception ends the test program. NOLINTNEXTLINE(bugprone-exception-escape)
  void step(SlotPoint dl_due) noexcept override {
    const std::lock_guard<std::mutex> lock(mutex_);
    last_due_ = dl_due;
    work(dl_due);
  }

 private:
  enum class State : uint8_t { Idle, Configured, Running };

  bool is(Fault fault) const noexcept { return fault_ == fault; }
  size_t slot_samples() const noexcept { return size_t{15} * tx_->cell.fft_size; }
  // Slots without wrapping: the one closest to the clock.
  int64_t count_of(SlotPoint slot) const noexcept;
  void work(SlotPoint dl_due);
  // The thread of a back end that does not wait for step().
  void watch() {
    while (!closing_.load()) {
      const uint32_t seen = dl_.prepare();
      {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (last_due_ && ports_->phy_dl.size() != 0) {
          work(*last_due_ + 1);
        }
      }
      if (!closing_.load()) {
        dl_.wait(seen);
      }
    }
  }

  // --- DL
  void send_due_slots(SlotPoint dl_due);
  void take(const DlSlotRequest& request, SlotPoint dl_due);
  void drop(const DlSlotRequest& request);
  void send_until(SlotPoint slot);  // without messages, this one not included
  void send_without_message();
  void send(const DlSlotRequest* request);
  bool accepts(const DlTtiRequest& request);
  bool accepts(const UlDciRequest& request);
  void write_ssb(const DlTtiRequest* request);
  void write_pdcch(const PdcchPdu& pdu, size_t position, MessageId message);
  bool write_pdsch(const DlSlotRequest& request);
  void dl_error(SlotPoint slot, MessageId message, ErrorCode code);
  void dl_error(MessageId message, ErrorCode code, PduType type = PduType::None, uint16_t rnti = 0,
                uint32_t pdu = 0);

  // --- Control
  void handle_control();
  uint32_t invalid_field(const ConfigRequest& cell) const;
  ErrorCode configure(const ConfigRequest& cell);
  void respond(PhyControlRequest::Type type, ErrorCode code);

  // --- UL
  void take_requests();
  void take_samples();
  void receive_slot(SlotPoint slot, bool lost);
  void receive_request(const UlTtiRequest& request, bool lost);
  bool is_waiting(SlotPoint slot);
  void process(const UlTtiRequest& request, bool usable);
  void close_unprocessed(const UlTtiRequest& request, bool is_late);
  void close_unprocessed(const PuschPdu& pdu, SlotPoint slot);
  void release(const UlTtiRequest& request);
  ProcessKey key_of(uint16_t rnti, uint8_t harq_id) const;
  // is_taken: a PUSCH before this one in the request has the same process.
  void receive_pusch(const PuschPdu& pdu, SlotPoint slot, SlotPoint due, bool is_taken);
  void combine(Record& record, const PuschPdu& pdu, const PuschSignal& signal, bool is_new);
  int64_t latest_end_ns(SlotPoint due) const;  // of decoding
  void decode(Record& record, SlotPoint due, CrcEntry& entry);
  static void forget_llrs(Record& record);
  void finish_pusch(const CrcEntry& entry, const PuschPdu& pdu, Record& record, SlotPoint slot);
  void write_crc(const CrcEntry& entry, SlotPoint slot);
  void write_uci(const UciEntry& entry, SlotPoint slot);
  void ul_error(SlotPoint slot, ErrorCode code, PduType type, uint16_t rnti, uint32_t pdu);
  void push_ul(const PhyIndication& indication);

  const L1Options options_;
  const Fault fault_;
  Notifier dl_{0}, ul_{0};
  std::unique_ptr<L1Ports> ports_;
  OfdmModulator modulator_;
  ResourceGrid grid_;
  ReferenceReceiver receiver_;
  std::unique_ptr<WorkerPool> pool_;
  std::unique_ptr<CpuLdpcDecoder> decoder_;

  State state_ = State::Idle;
  std::optional<Transmitter> tx_;
  SlotPoint next_{};  // next slot to send
  uint32_t mib_ = 0;
  uint16_t first_sfn_ = 0;
  bool has_sent_ssb_ = false;
  std::vector<SlotPoint> without_message_;  // slots that have been sent like this, the last ones
  std::optional<DlSlotRequest> stale_;      // faults only
  BufferPtr late_ref_;
  std::vector<BufferPtr> kept_;

  std::vector<UlTtiRequest> waiting_;     // in slot order
  std::optional<SlotPoint> last_wanted_;  // the newest slot whose request was looked for
  uint32_t samples_seen_ = 0, samples_lost_ = 0;
  uint32_t slots_of_step_ = 0;  // UL slots with a PDU
  std::map<ProcessKey, Record> records_;
  std::vector<PhyIndication> held_back_;  // faults only
  BufferPtr last_block_;

  std::mutex mutex_;  // against the thread of a fault
  std::thread watcher_;
  std::atomic<bool> closing_{false};
  std::optional<SlotPoint> last_due_;
};

int64_t ReferenceL1::count_of(SlotPoint slot) const noexcept {
  const int64_t now =
      slot_count_at(ports_->clock.sample_now(), static_cast<uint32_t>(slot_samples()));
  return now + slot_distance(slot, slot_point(now));
}

void ReferenceL1::work(SlotPoint dl_due) {
  for (const PhyIndication& indication : std::exchange(held_back_, {})) {
    GSTACK_ASSERT(ports_->ind_ul.try_push(indication));
  }
  send_due_slots(dl_due);
  if (state_ == State::Running) {
    if (is(Fault::ResponseBeforeResults)) {
      handle_control();
      if (state_ != State::Running) {
        return;
      }
    }
    take_requests();
    slots_of_step_ = 0;
    take_samples();
  }
  const bool was_running = state_ == State::Running;
  handle_control();
  if (!was_running && state_ == State::Running) {
    next_ = dl_due + 1;
    without_message_.clear();
    has_sent_ssb_ = false;
    last_wanted_.reset();
  }
}

// --- DL ------------------------------------------------------------------------------------------

// Lists that claim to be longer than they can be, docs/phy.md 6.4.
template <class T, size_t N>
bool is_list(const StaticVector<T, N>& list) {
  return list.size() <= N;
}
bool are_lists(const StaticVector<PdcchPdu, kMaxPdcch>& pdus) {
  return is_list(pdus) &&
         std::ranges::all_of(pdus, [](const PdcchPdu& pdu) { return is_list(pdu.dci); });
}
bool are_lists(const DlTtiRequest& request) {
  return is_list(request.ssb) && are_lists(request.pdcch) && is_list(request.pdsch) &&
         is_list(request.csi_rs) && std::ranges::all_of(request.pdsch, [](const PdschPdu& pdu) {
           return is_list(pdu.reserved);
         });
}

uint32_t symbols_from(uint32_t first, uint32_t count) { return ((1U << count) - 1) << first; }
uint32_t symbols_of(const StaticVector<PdcchPdu, kMaxPdcch>& pdus) {
  uint32_t symbols = 0;
  for (const PdcchPdu& pdu : pdus) {
    symbols |= symbols_from(pdu.start_symbol, pdu.n_symbols);
  }
  return symbols;
}

bool is_slot_point(SlotPoint slot) {
  return slot.hsfn < kHyperFrames && slot.sfn < kFrames && slot.slot < kSlotsPerFrame;
}

void ReferenceL1::dl_error(SlotPoint slot, MessageId message, ErrorCode code) {
  const SlotPoint next = std::exchange(next_, slot);
  dl_error(message, code);
  next_ = next;
}

void ReferenceL1::dl_error(MessageId message, ErrorCode code, PduType type, uint16_t rnti,
                           uint32_t pdu) {
  PhyIndication indication{};
  indication.type = PhyIndication::Type::Error;
  indication.slot = next_;
  indication.error = {.message = message, .code = code, .pdu_type = type, .rnti = rnti, .pdu = pdu};
  // The last place belongs to a ControlResponse, docs/phy.md 6.1.
  if (ports_->ind_dl.free_slots() > (is(Fault::ErrorsFillTheRing) ? 0U : 1U)) {
    static_cast<void>(ports_->ind_dl.try_push(indication));
  }
}

void ReferenceL1::drop(const DlSlotRequest& request) {
  const auto& tbs = request.tx_data.tbs;
  for (size_t i = 0; i < std::min(tbs.size(), tbs.capacity()); ++i) {
    BufferPtr right = BufferPtr::adopt(tbs.data()[i].tb);
    if (is(Fault::DlTbKept)) {
      kept_.push_back(std::move(right));
    }
  }
}

// docs/phy.md 6.4, 6.5: first the messages, then the slots that are due without one.
void ReferenceL1::send_due_slots(SlotPoint dl_due) {
  DlSlotRequest request;
  while (!(is(Fault::DlMessagesWaitForStart) && state_ != State::Running) &&
         ports_->phy_dl.try_pop(request)) {
    take(request, dl_due);
  }
  if (state_ == State::Running) {
    send_until(dl_due + 1);
  }
}

void ReferenceL1::take(const DlSlotRequest& request, SlotPoint dl_due) {
  const SlotPoint slot = request.dl_tti.slot;
  if (state_ != State::Running) {
    dl_error(slot, MessageId::DlTti, ErrorCode::InvalidState);
    drop(request);
    return;
  }
  const bool is_target = is_slot_point(slot) && dl_symbols(tx_->cell.tdd, slot_index(slot)) != 0 &&
                         slot_distance(slot, dl_due) <= 0;
  const bool is_over = is_target && slot_distance(slot, next_) < 0;
  if (is_over && std::ranges::find(without_message_, slot) != without_message_.end()) {
    // LateRequest has told already that the message was missing.
    if (is(Fault::DlLateMessageReported)) {
      dl_error(slot, MessageId::DlTti, ErrorCode::LateRequest);
    }
    if (is(Fault::DlLateMessageUsedLater)) {
      stale_ = request;
    } else if (is(Fault::DlLateMessageLeaks) && !request.tx_data.tbs.empty()) {
      late_ref_ = BufferPtr::adopt(request.tx_data.tbs[0].tb);
    } else {
      drop(request);
    }
    return;
  }
  if (!is_target || is_over) {
    if (!is(Fault::DlForeignSlotNotReported)) {
      dl_error(slot, MessageId::DlTti, ErrorCode::SfnOutOfSync);
    }
    if (is(Fault::DlRefusedMessageLeaks) && !request.tx_data.tbs.empty()) {
      late_ref_ = BufferPtr::adopt(request.tx_data.tbs[0].tb);
    } else {
      drop(request);
    }
    return;
  }
  // The ring keeps the order: for the slots in between, no message will come any more.
  if (is(Fault::DlSkippedSlotSpoilsMessage) && next_ != slot) {
    dl_error(slot, MessageId::DlTti, ErrorCode::SfnOutOfSync);
    drop(request);
    return;
  }
  send_until(slot);
  send(&request);
  drop(request);
  next_ = next_ + 1;
}

void ReferenceL1::send_until(SlotPoint slot) {
  while (slot_distance(slot, next_) > 0) {
    if (dl_symbols(tx_->cell.tdd, slot_index(next_)) != 0) {
      send_without_message();
    }
    next_ = next_ + 1;
  }
}

void ReferenceL1::send_without_message() {
  if (!is(Fault::DlNoLateRequest)) {
    dl_error(MessageId::DlTti, ErrorCode::LateRequest);
  }
  without_message_.push_back(next_);
  if (without_message_.size() > 64) {
    without_message_.erase(without_message_.begin());
  }
  if (!is(Fault::DlSlotSkippedWithoutMessage)) {
    send(nullptr);
  }
}

bool ReferenceL1::accepts(const DlTtiRequest& request) {
  const uint32_t others = ~uint32_t{dl_symbols(tx_->cell.tdd, slot_index(next_))};
  bool is_valid = are_lists(request);
  if (is_valid && !is(Fault::DlSignalBehindTheDl)) {
    uint32_t symbols = symbols_of(request.pdcch);
    for (const PdschPdu& pdu : request.pdsch) {
      symbols |= symbols_from(pdu.start_symbol, pdu.n_symbols);
    }
    for (const CsiRsPdu& pdu : request.csi_rs) {
      symbols |= pdu.type == kCsiRsZeroPower ? 0 : 1U << pdu.l0;
    }
    is_valid = (symbols & others) == 0;
  }
  if (!is_valid) {
    dl_error(MessageId::DlTti, ErrorCode::MsgSlotErr);
  }
  return is_valid;
}

// The UL grants; without any, L2 does not fill in this part (docs/phy.md 6.2).
bool ReferenceL1::accepts(const UlDciRequest& request) {
  if (request.pdcch.empty()) {
    return false;
  }
  if (request.slot != next_) {
    dl_error(MessageId::UlDci, ErrorCode::InvalidSfn);
    return false;
  }
  const uint32_t others = ~uint32_t{dl_symbols(tx_->cell.tdd, slot_index(next_))};
  if (!are_lists(request.pdcch) || (symbols_of(request.pdcch) & others) != 0) {
    dl_error(MessageId::UlDci, ErrorCode::UlDciErr);
    return false;
  }
  return true;
}

void ReferenceL1::write_ssb(const DlTtiRequest* request) {
  const uint8_t blocks = tx_->ssb.blocks(next_);
  bool is_silent = request == nullptr && is(Fault::DlSilentWithoutMessage);
  if (request != nullptr && request->ssb.empty()) {
    if (blocks != 0 && !is(Fault::DlBchMissingNotReported)) {
      dl_error(MessageId::DlTti, ErrorCode::BchMissing);
    }
    is_silent = is(Fault::DlSilentWithoutSsbPdu);
  } else if (request != nullptr) {
    const SsbPdu& pdu = request->ssb[0];
    const bool is_here = (pdu.block_index < 8 && (blocks >> pdu.block_index & 1) != 0) ||
                         is(Fault::DlBlockIndexIgnored);
    const bool is_valid = is_here && tx_->ssb.accepts(pdu.mib);
    if (!is_valid) {
      dl_error(MessageId::DlTti, ErrorCode::InvalidPdu, PduType::Ssb);
    }
    if ((is_valid && !is(Fault::DlNewMibForgotten)) || is(Fault::DlInvalidMibUsed)) {
      mib_ = pdu.mib;
    }
    if (is_valid && blocks != 0 && is(Fault::DlNewMibForgotten)) {
      tx_->ssb.encode(next_, pdu.mib, grid_);
      return;
    }
  }
  if (blocks == 0) {
    return;
  }
  SlotPoint slot = next_;
  if (is(Fault::DlFrozenSfn)) {
    first_sfn_ = std::exchange(has_sent_ssb_, true) ? first_sfn_ : slot.sfn;
    slot.sfn = first_sfn_;
  }
  if (!is_silent) {
    tx_->ssb.encode(slot, mib_, grid_);
  }
}

void ReferenceL1::write_pdcch(const PdcchPdu& pdu, size_t position, MessageId message) {
  if (is(Fault::DlLongCoresetMissing) && pdu.n_symbols == 3) {
    return;
  }
  const uint16_t invalid = tx_->pdcch.encode(next_, pdu, grid_);
  for (size_t i = 0; i < pdu.dci.size(); ++i) {
    if ((invalid >> i & 1) != 0) {
      const size_t number =
          is(Fault::DlDciErrorCountsAllLists) ? 16 * position + i : 256 * position + i;
      dl_error(message, ErrorCode::InvalidPdu, PduType::Pdcch, pdu.dci[i].rnti,
               static_cast<uint32_t>(number));
    }
  }
}

// false: the slot ends here, for a fault.
bool ReferenceL1::write_pdsch(const DlSlotRequest& request) {
  const auto& pdus = request.dl_tti.pdsch;
  const auto& tbs = request.tx_data.tbs;
  if (pdus.empty() && tbs.empty()) {
    return true;  // docs/phy.md 6.2: L2 has not filled in this part
  }
  if (request.tx_data.slot != next_ && !is(Fault::DlForeignTxDataUsed)) {
    dl_error(MessageId::TxData, ErrorCode::InvalidSfn);
    if (is(Fault::DlTxErrBehindInvalidSfn)) {
      dl_error(MessageId::TxData, ErrorCode::TxErr);
    }
    return true;
  }
  if (!is_list(tbs)) {
    dl_error(MessageId::TxData, ErrorCode::TxErr);
    return true;
  }
  std::vector<bool> used(tbs.size());
  bool is_malformed = false;
  for (size_t i = 0; i < pdus.size(); ++i) {
    PdschPdu pdu = pdus[i];
    const auto n =
        static_cast<size_t>(std::ranges::find(tbs, pdu.pdu_index, &TxTb::pdu_index) - tbs.begin());
    if (n == tbs.size() || used[n]) {
      is_malformed = true;
      continue;
    }
    used[n] = true;
    const BufferRef& ref = tbs[n].tb;
    const bool fits = ref.block != nullptr && ref.len <= ref.block->capacity &&
                      ref.offset <= ref.block->capacity - ref.len;
    if (!fits || (ref.len != pdu.tb_size_bytes && !is(Fault::DlLengthOfTbIgnored))) {
      is_malformed = true;
      continue;
    }
    if (is(Fault::DlEighthPdschMissing) && i == 7) {
      continue;
    }
    if (is(Fault::DlRetransmissionAsRv0)) {
      pdu.rv = 0;
    }
    if (is(Fault::DlInvalidPduSent)) {
      pdu.new_data = false;
    }
    const std::span<const uint8_t> tb = {ref.block->data() + ref.offset, pdu.tb_size_bytes};
    if (!tx_->pdsch.encode(next_, pdu, tb, tx_->ssb.blocks(next_), grid_)) {
      dl_error(MessageId::DlTti, ErrorCode::InvalidPdu, PduType::Pdsch, pdu.rnti, pdu.pdu_index);
      if (is(Fault::DlInvalidPduStopsSlot)) {
        return false;
      }
    }
  }
  if (is_malformed || std::ranges::count(used, true) != std::ssize(tbs)) {
    dl_error(MessageId::TxData, ErrorCode::TxErr);
  }
  return true;
}

void ReferenceL1::send(const DlSlotRequest* request) {
  grid_.resize(tx_->cell.n_tx, tx_->cell.carrier_n_rb);
  grid_.clear();
  if (request != nullptr && !accepts(request->dl_tti)) {
    if (is(Fault::DlMalformedMessageCountsAsLate)) {
      dl_error(MessageId::DlTti, ErrorCode::LateRequest);
    }
    request = nullptr;
  }
  write_ssb(request == nullptr ? nullptr : &request->dl_tti);
  const bool has_periodic =
      request == nullptr ? !is(Fault::DlSilentWithoutMessage) : !is(Fault::DlPeriodicCsiRsOnlyLate);
  if (has_periodic) {
    tx_->csi_rs.write_periodic(next_, grid_);
  }
  if (request == nullptr && stale_) {
    stale_->dl_tti.slot = stale_->ul_dci.slot = stale_->tx_data.slot = next_;
    request = &*stale_;
  }
  if (request != nullptr) {
    const DlTtiRequest& tti = request->dl_tti;
    const bool goes_on = write_pdsch(*request);
    for (size_t i = 0; goes_on && i < tti.pdcch.size(); ++i) {
      write_pdcch(tti.pdcch[i], i, MessageId::DlTti);
    }
    for (size_t i = 0; goes_on && i < tti.csi_rs.size(); ++i) {
      if (is(Fault::DlAperiodicCsiRsMissing)) {
        break;
      }
      if (!tx_->csi_rs.write(next_, tti.csi_rs[i], grid_)) {
        dl_error(MessageId::DlTti, ErrorCode::InvalidPdu, PduType::CsiRs, 0,
                 static_cast<uint32_t>(i));
      }
    }
    if (goes_on && accepts(request->ul_dci) && !is(Fault::DlNoUlGrants)) {
      for (size_t i = 0; i < request->ul_dci.pdcch.size(); ++i) {
        write_pdcch(request->ul_dci.pdcch[i], i, MessageId::UlDci);
      }
    }
  }
  if (stale_ && request == &*stale_) {
    drop(*stale_);
    stale_.reset();
  }

  const size_t length = slot_samples();
  static_cast<void>(ports_->tx_slot.free_slots());  // radio-tx is done with the old samples
  const std::span<cs16> samples = ports_->tx_samples.subspan(
      slot_index(next_) % (ports_->tx_samples.size() / length) * length, length);
  const uint16_t symbols = dl_symbols(tx_->cell.tdd, slot_index(next_));
  if (is(Fault::DlUlSymbolsNotSilent)) {
    for (size_t l = 0; l < kSymbols; ++l) {
      if ((symbols >> l & 1) != 0) {
        modulator_.modulate_symbol(tx_->tables, next_.slot, l, std::as_const(grid_).symbol(0, l),
                                   samples);
      }
    }
  } else {
    modulator_.modulate_slot(tx_->tables, next_.slot, grid_, 0, symbols, samples);
  }
  if (is(Fault::DlSamplesSpoiledByUl) && ports_->rx_chunk.size() != 0) {
    std::fill(samples.begin(), samples.end(), cs16{1'234, -4'321});
  }
  if (is(Fault::DlOneSampleLate)) {
    std::rotate(samples.begin(), samples.end() - 1, samples.end());
  }
  const int64_t count = count_of(next_) + (is(Fault::DlTimeOfNextSlot) ? 1 : 0);
  GSTACK_ASSERT(ports_->tx_slot.try_push(
      {.slot = next_,
       .time = slot_start_sample(count, static_cast<uint32_t>(length)),
       .tx_active_mask = is(Fault::DlMaskOfWholeSlot) ? uint16_t{0x3FFF} : symbols}));
  ports_->radio_tx.notify();
}

// --- Control -------------------------------------------------------------------------------------

// Position of the first invalid field in ConfigRequest, from 1; 0: none.
uint32_t ReferenceL1::invalid_field(const ConfigRequest& cell) const {
  const bool unlimited = is(Fault::AcceptsConfigBeyondLimits);
  const std::array<std::pair<uint32_t, bool>, 7> limits = {{
      {8, cell.carrier_n_rb <= options_.max_carrier_n_rb},
      {10, cell.sample_rate_hz <= options_.max_sample_rate_hz},
      {11, cell.fft_size <= options_.max_fft_size},
      {12, cell.n_tx <= options_.max_n_tx},
      {13, cell.n_rx <= options_.max_n_rx},
      {22, cell.max_ue <= options_.max_ue},
      {23, cell.ul_harq_processes <= options_.max_ul_harq},
  }};
  for (const auto& [field, is_valid] : limits) {
    // The memory of this back end is as large as the limits, so the fault stops at the UEs.
    if (!is_valid && !(unlimited && field >= 22)) {
      return field;
    }
  }
  const CarrierLayout carrier{.center_arfcn = cell.dl_carrier_center_arfcn,
                              .offset_to_carrier = cell.offset_to_carrier,
                              .n_rb = cell.carrier_n_rb};
  const uint32_t rate = 30'000U * cell.fft_size;
  const uint32_t period = cell.tdd.period_slots;
  const bool tdd_valid = period != 0 && 20 % period == 0 && cell.tdd.dl_symbols <= 14 &&
                         cell.tdd.ul_symbols <= 14 &&
                         cell.tdd.dl_slots + cell.tdd.ul_slots <= period;
  const std::array<std::pair<uint32_t, bool>, 14> values = {{
      {1, cell.phys_cell_id < 1008},
      {2, cell.dl_carrier_center_arfcn % 2 == 0},
      {3, cell.ul_carrier_center_arfcn == cell.dl_carrier_center_arfcn},
      {4, cell.dl_point_a_arfcn == point_a_arfcn(carrier)},
      {5, cell.ul_point_a_arfcn == cell.dl_point_a_arfcn},
      {6, arfcn_to_gscn(cell.ssb_arfcn) && place_ssb(carrier, cell.ssb_arfcn)},
      {7, cell.offset_to_carrier <= kMaxOffsetToCarrier},
      {8, cell.carrier_n_rb == 51 || cell.carrier_n_rb == 106},
      {9, cell.scs_mu == 1},
      {10, cell.sample_rate_hz == rate},
      {11, cell.fft_size == 768 || cell.fft_size == 1536},
      {17, tdd_valid},
      {21, std::isfinite(cell.dl_rms_dbfs) && cell.dl_rms_dbfs < 0},
      {24, cell.ldpc_max_iterations >= kMinLdpcIterations},
  }};
  for (const auto& [field, is_valid] : values) {
    if (!is_valid) {
      return field;
    }
  }
  if (!SsbEncoder::create(cell)) {
    return 18;
  }
  if (!ReferenceReceiver::is_valid_cell(cell)) {
    return 19;
  }
  return CsiRsGenerator::create(cell) ? 0 : 20;
}

ErrorCode ReferenceL1::configure(const ConfigRequest& cell) {
  const uint32_t field = invalid_field(cell);
  if (field != 0) {
    if (!is(Fault::NamesNoConfigField)) {
      PhyIndication indication{};
      indication.type = PhyIndication::Type::Error;
      indication.error = {.message = MessageId::Config,
                          .code = ErrorCode::InvalidConfig,
                          .pdu_type = PduType::ConfigField,
                          .rnti = 0,
                          .pdu = field};
      if (is(Fault::ErrorBehindResponse)) {
        respond(PhyControlRequest::Type::Config, ErrorCode::InvalidConfig);
      }
      GSTACK_ASSERT(ports_->ind_dl.try_push(indication));
    }
    if (is(Fault::ForgetsCellOnBadConfig)) {
      tx_.reset();
      state_ = State::Idle;
    }
    return ErrorCode::InvalidConfig;
  }
  const Carrier carrier = carrier_of(cell);
  const double rms = is(Fault::DlLevelOfAnotherCell)
                         ? -14
                         : static_cast<double>(cell.dl_rms_dbfs) + (is(Fault::DlLevel) ? 0.2 : 0.0);
  tx_.emplace(Transmitter{
      .cell = cell,
      .ssb = *SsbEncoder::create(cell),
      .pdcch = PdcchEncoder(cell.offset_to_carrier),
      .pdsch = *PdschEncoder::create(cell),
      .csi_rs = *CsiRsGenerator::create(cell),
      .tables =
          make_tx_tables({.n_rb = cell.carrier_n_rb,
                          .fft_size = cell.fft_size,
                          .carrier_hz = is(Fault::DlNoPhaseCompensation) ? 0 : carrier.center_hz},
                         static_cast<float>(rms))});
  receiver_.configure(cell);
  mib_ = cell.ssb.mib;
  return ErrorCode::Ok;
}

void ReferenceL1::respond(PhyControlRequest::Type type, ErrorCode code) {
  PhyIndication indication{};
  indication.type = PhyIndication::Type::Control;
  indication.control = {.message = static_cast<MessageId>(type), .code = code};
  const bool written = ports_->ind_dl.try_push(indication);
  GSTACK_ASSERT(written || is(Fault::ErrorsFillTheRing));
  ports_->ran_slot.notify();
}

void ReferenceL1::handle_control() {
  PhyControlRequest request;  // NOLINT(cppcoreguidelines-pro-type-member-init): popped
  while (ports_->phy_ctl.try_pop(request)) {
    ErrorCode code = ErrorCode::InvalidState;
    switch (request.type) {
      case PhyControlRequest::Type::Config:
        if (state_ != State::Running || is(Fault::ReconfiguresWhileRunning)) {
          code = configure(request.config);
          if (code == ErrorCode::Ok && state_ == State::Idle) {
            state_ = State::Configured;
          }
          if (code != ErrorCode::Ok && is(Fault::ErrorBehindResponse)) {
            continue;  // has been answered
          }
        }
        break;
      case PhyControlRequest::Type::Start:
        if (state_ == State::Configured ||
            (state_ == State::Idle && is(Fault::StartsWithoutConfig))) {
          state_ = tx_ ? State::Running : State::Idle;
          ports_->running.store(true, std::memory_order_release);
          code = ErrorCode::Ok;
        }
        break;
      case PhyControlRequest::Type::Stop:
        if (state_ == State::Running) {
          state_ = State::Configured;
          if (!is(Fault::StaysRunningAfterStop)) {
            ports_->running.store(false, std::memory_order_release);
          }
          for (const UlTtiRequest& waiting : std::exchange(waiting_, {})) {
            if (!is(Fault::UlStopLeavesRequests)) {
              close_unprocessed(waiting, true);
            }
          }
          kept_.clear();
          last_block_.reset();
          if (!is(Fault::UlStopKeepsRecords)) {
            records_.clear();
          }
          code = ErrorCode::Ok;
        }
        break;
    }
    respond(request.type, code);
  }
}

// --- UL ------------------------------------------------------------------------------------------

void ReferenceL1::push_ul(const PhyIndication& indication) {
  if (is(Fault::UlResultsOneStepLate) && state_ == State::Running) {
    held_back_.push_back(indication);
    return;
  }
  GSTACK_ASSERT(ports_->ind_ul.try_push(indication));
}

void ReferenceL1::ul_error(SlotPoint slot, ErrorCode code, PduType type, uint16_t rnti,
                           uint32_t pdu) {
  PhyIndication indication{};
  indication.type = PhyIndication::Type::Error;
  indication.slot = slot;
  indication.error = {
      .message = MessageId::UlTti, .code = code, .pdu_type = type, .rnti = rnti, .pdu = pdu};
  if (type == PduType::Pusch || type == PduType::Pucch || is(Fault::UlErrorsInOneRing)) {
    push_ul(indication);
  } else {
    GSTACK_ASSERT(ports_->ind_rx.try_push(indication));
  }
}

void ReferenceL1::write_crc(const CrcEntry& entry, SlotPoint slot) {
  PhyIndication indication{};
  indication.type = PhyIndication::Type::Crc;
  indication.slot = slot;
  indication.crc = entry;
  if (is(Fault::UlWrongMeasurements)) {
    indication.crc.sinr_db = -40;
    indication.crc.rsrp_dbfs = indication.crc.rssi_dbfs = 99;
    indication.crc.cfo_hz = 5'000 - entry.cfo_hz;
  }
  if (is(Fault::UlNoIterations)) {
    indication.crc.ldpc_iterations = 0;
  }
  if (is(Fault::UlNoMargin) && entry.pusch.state == DetState::Present) {
    indication.crc.pusch.margin_db = 0;
  }
  push_ul(indication);
  if (is(Fault::UlCrcTwice)) {
    push_ul(indication);
  }
}

void ReferenceL1::write_uci(const UciEntry& entry, SlotPoint slot) {
  if (is(Fault::UlNoUciForPusch) && entry.source == UciEntry::Source::Pusch) {
    return;
  }
  PhyIndication indication{};
  indication.type = PhyIndication::Type::Uci;
  indication.slot = slot;
  indication.uci = entry;
  if (is(Fault::UlWrongMeasurements)) {
    indication.uci.sinr_db = -40;
    indication.uci.rssi_dbfs = 99;
    indication.uci.timing_offset_ns = 4'000 - 7 * entry.timing_offset_ns;
  }
  push_ul(indication);
}

// The requests that no slot waits for any more, docs/phy.md 6.4.
void ReferenceL1::take_requests() {
  UlTtiRequest request;
  while (ports_->phy_ul.try_pop(request)) {
    const auto distance = [&](SlotPoint slot, SlotPoint from) {
      return is(Fault::UlNoWrap)
                 ? (int64_t{slot.sfn} - from.sfn) * kSlotsPerFrame + slot.slot - from.slot
                 : int64_t{slot_distance(slot, from)};
    };
    if (last_wanted_ && distance(request.slot, *last_wanted_) <= 0) {
      close_unprocessed(request, true);
    } else {
      waiting_.push_back(request);
    }
  }
}

void ReferenceL1::take_samples() {
  RxChunk chunk{};
  while (ports_->rx_chunk.try_pop(chunk)) {
    samples_seen_ += chunk.count;
    samples_lost_ += chunk.lost;
    if (samples_seen_ == slot_samples()) {
      receive_slot(chunk.slot, samples_lost_ != 0 && !is(Fault::UlLostSamplesIgnored));
      samples_seen_ = samples_lost_ = 0;
    }
  }
}

// docs/phy.md 6.4: looks for the request of a slot, once.
bool ReferenceL1::is_waiting(SlotPoint slot) {
  const bool is_first_look = last_wanted_ != slot;
  last_wanted_ = slot;
  if (!waiting_.empty() && waiting_.front().slot == slot) {
    return true;
  }
  if (is_first_look && !is(Fault::UlNoLateRequest)) {
    ul_error(slot, ErrorCode::LateRequest, PduType::None, 0, 0);
  }
  return false;
}

void ReferenceL1::receive_slot(SlotPoint slot, bool lost) {
  if (!is_waiting(slot)) {
    return;
  }
  const UlTtiRequest request = waiting_.front();
  waiting_.erase(waiting_.begin());
  receive_request(request, lost);
  // Behind a full UL slot, the plan for the decoder needs the next request now.
  if (ul_symbols(tx_->cell.tdd, slot_index(slot)) == 0x3FFF &&
      ul_symbols(tx_->cell.tdd, slot_index(slot + 1)) != 0 &&
      !is(Fault::UlLooksForRequestTooLate)) {
    static_cast<void>(is_waiting(slot + 1));
  }
}

void ReferenceL1::receive_request(const UlTtiRequest& request, bool lost) {
  const SlotPoint slot = request.slot;
  const size_t length = slot_samples() * tx_->cell.n_rx;
  const bool has_pdus = !request.pusch.empty() || !request.pucch.empty();
  slots_of_step_ += has_pdus ? 1 : 0;
  if ((!lost || is(Fault::UlLostSlotIsCombined)) &&
      !(is(Fault::UlSecondSlotReadsFirstGrid) && has_pdus && slots_of_step_ > 1)) {
    receiver_.take_slot(
        slot.slot,
        std::span<const cs16>(ports_->rx_samples)
            .subspan(slot_index(slot) % (ports_->rx_samples.size() / length) * length, length));
  }
  if (slot_distance(request.pusch_due, slot) < 2 && !request.pusch.empty() &&
      !is(Fault::UlEarlyDueAccepted)) {
    ul_error(slot, ErrorCode::MsgSlotErr, PduType::None, 0, 0);
    process(request, false);
    return;
  }
  if (is(Fault::UlNothingInSpecialSlot) && ul_symbols(tx_->cell.tdd, slot_index(slot)) != 0x3FFF) {
    process(request, false);
    return;
  }
  process(request, !lost);
}

void ReferenceL1::release(const UlTtiRequest& request) {
  if (is(Fault::UlReleaseIgnored)) {
    return;
  }
  for (const HarqRelease& released : request.harq_release) {
    std::erase_if(records_, [&](const auto& entry) {
      return entry.first.first == key_of(released.rnti, 0).first &&
             (is(Fault::UlReleaseTooMuch) || (released.harq_mask >> entry.first.second & 1) != 0);
    });
  }
}

void ReferenceL1::close_unprocessed(const PuschPdu& pdu, SlotPoint slot) {
  if (pdu.uci.harq_bits + pdu.uci.csi1_bits + pdu.uci.csi2_bits != 0) {
    write_uci(empty_uci(pdu, DetState::NotProcessed), slot);
  }
  CrcEntry entry{};
  entry.handle = pdu.handle;
  entry.rnti = pdu.rnti;
  entry.harq_id = pdu.harq_id;
  entry.pusch.state = DetState::NotProcessed;
  write_crc(entry, slot);
}

void ReferenceL1::close_unprocessed(const UlTtiRequest& request, bool is_late) {
  if (!(is_late && is(Fault::UlLateReleaseIgnored))) {
    release(request);
  }
  if (is_late && is(Fault::UlLateRequestIgnored)) {
    return;
  }
  for (const PucchPdu& pdu : request.pucch) {
    write_uci(empty_uci(pdu, DetState::NotProcessed), request.slot);
  }
  for (const PuschPdu& pdu : request.pusch) {
    if (pdu.new_data && !is(Fault::UlLateNewDataKeepsRecord)) {
      records_.erase(key_of(pdu.rnti, pdu.harq_id));
    }
    close_unprocessed(pdu, request.slot);
  }
}

void ReferenceL1::process(const UlTtiRequest& request, bool usable) {
  if (!usable) {
    for (const PuschPdu& pdu : request.pusch) {
      const auto found = records_.find(key_of(pdu.rnti, pdu.harq_id));
      if (is(Fault::UlLostSlotIsCombined) && !pdu.new_data && found != records_.end()) {
        UciEntry uci{};
        combine(found->second, pdu, receiver_.receive(pdu, uci), false);
      }
    }
    close_unprocessed(request, false);
    return;
  }
  if (!is(Fault::UlReleaseBehindPdus)) {
    release(request);
  }
  for (size_t i = 0; i < request.prach.size(); ++i) {
    if (!receiver_.is_valid(request.prach[i])) {
      ul_error(request.slot, ErrorCode::InvalidPdu, PduType::Prach, 0, static_cast<uint32_t>(i));
      continue;
    }
    for (const RachEntry& entry : receiver_.receive(request.prach[i])) {
      PhyIndication indication{};
      indication.type = PhyIndication::Type::Rach;
      indication.slot = request.slot;
      indication.rach = entry;
      if (is(Fault::UlWrongMeasurements)) {
        indication.rach.snr_db = indication.rach.power_dbfs = -99;
      }
      GSTACK_ASSERT(ports_->ind_rx.try_push(indication));
    }
  }
  for (const PucchPdu& pdu : request.pucch) {
    UciEntry entry = empty_uci(pdu, DetState::NotProcessed);
    if (receiver_.is_valid(pdu)) {
      receiver_.receive(pdu, entry);
    } else {
      ul_error(request.slot, ErrorCode::InvalidPdu, PduType::Pucch, pdu.rnti, pdu.handle);
    }
    write_uci(entry, request.slot);
  }
  for (const PuschPdu& pdu : request.pusch) {
    // One process has one TB in a slot: the first one that names it.
    const bool is_taken = std::any_of(request.pusch.begin(), &pdu, [&](const PuschPdu& before) {
      return before.rnti == pdu.rnti && before.harq_id == pdu.harq_id;
    });
    receive_pusch(pdu, request.slot, request.pusch_due,
                  is_taken && !is(Fault::UlProcessTwiceInASlot));
  }
  if (is(Fault::UlReleaseBehindPdus)) {
    release(request);
  }
}

ProcessKey ReferenceL1::key_of(uint16_t rnti, uint8_t harq_id) const {
  return {is(Fault::UlRecordsWithoutRnti) ? uint16_t{0} : rnti, harq_id};
}

void ReferenceL1::receive_pusch(const PuschPdu& pdu, SlotPoint slot, SlotPoint due, bool is_taken) {
  const ProcessKey key = key_of(pdu.rnti, pdu.harq_id);
  const auto found = records_.find(key);
  const bool is_other = found != records_.end() && !pdu.new_data &&
                        (found->second.tb_size_bytes != pdu.tb_size_bytes ||
                         found->second.base_graph != pdu.ldpc_base_graph ||
                         found->second.tbs_lbrm_bytes != pdu.tbs_lbrm_bytes);
  if (is_taken || !receiver_.is_valid(pdu) ||
      (is_other && !is(Fault::UlRetransmissionOfOtherSize))) {
    if (is_other && is(Fault::UlMismatchDropsRecord)) {
      records_.erase(key);
    }
    if (!is(Fault::UlInvalidPduErrorAfterCrc)) {
      ul_error(slot, ErrorCode::InvalidPdu, PduType::Pusch, pdu.rnti, pdu.handle);
    }
    if (!is(Fault::UlInvalidPduNotClosed)) {
      close_unprocessed(pdu, slot);
    }
    if (is(Fault::UlInvalidPduErrorAfterCrc)) {
      ul_error(slot, ErrorCode::InvalidPdu, PduType::Pusch, pdu.rnti, pdu.handle);
    }
    return;
  }

  UciEntry uci{};
  const PuschSignal signal = receiver_.receive(pdu, uci);
  if (is(Fault::UlDeadlineDropsUci) && ports_->clock.now_ns() > latest_end_ns(due)) {
    uci = empty_uci(pdu, DetState::NotProcessed);
  }
  if (pdu.uci.harq_bits + pdu.uci.csi1_bits + pdu.uci.csi2_bits != 0) {
    write_uci(uci, slot);
  }
  CrcEntry entry{};
  entry.handle = pdu.handle;
  entry.rnti = pdu.rnti;
  entry.harq_id = pdu.harq_id;
  entry.pusch = signal.detection;
  entry.sinr_db = signal.sinr_db;
  entry.rsrp_dbfs = signal.rsrp_dbfs;
  entry.rssi_dbfs = signal.rssi_dbfs;
  entry.cfo_hz = signal.cfo_hz;
  entry.timing_offset_ns = static_cast<int32_t>(std::lround(signal.timing_offset_ns));
  if (is(Fault::UlDependsOnRuns)) {
    static std::atomic<uint32_t> runs{0};
    entry.sinr_db += static_cast<float>(runs.fetch_add(1)) * 1e-3F;
  }
  if (signal.detection.state != DetState::Present) {
    if (is(Fault::UlDtxIsCombined) && !pdu.new_data && found != records_.end()) {
      combine(found->second, pdu, signal, false);
    }
    if (pdu.new_data ? !is(Fault::UlDtxOfNewDataKeepsRecord) : is(Fault::UlDtxDropsRecord)) {
      records_.erase(key);
    }
    if (!is(Fault::UlNoCrcForDtx)) {
      write_crc(entry, slot);
    }
    return;
  }

  Record& record = records_[key];
  const bool is_new = (pdu.new_data && !is(Fault::UlNewDataKeepsLlrs)) || record.llr.empty() ||
                      record.tb_size_bytes != pdu.tb_size_bytes;
  if (is_new) {
    record = Record{};
    record.code = *segment(pdu.ldpc_base_graph, pdu.tb_size_bytes, pdu.tbs_lbrm_bytes);
    record.tb_size_bytes = pdu.tb_size_bytes;
    record.tbs_lbrm_bytes = pdu.tbs_lbrm_bytes;
    record.base_graph = pdu.ldpc_base_graph;
    record.llr.resize(record.code.n_blocks, AlignedVector<int8_t>(record.code.n_cb));
  }
  const uint64_t rows_before = record.rows;
  combine(record, pdu, signal, is_new);
  entry.n_cb = record.code.n_blocks;
  entry.cb_ok_mask = static_cast<uint16_t>(record.ok);
  if (!record.block) {
    record.block = last_block_ ? std::move(last_block_) : ports_->tb_ul.try_acquire();
  }
  if (record.block) {
    decode(record, due, entry);
  } else {
    if (!is(Fault::UlExhaustionNotReported)) {
      ul_error(slot, ErrorCode::PoolExhausted, PduType::Pusch, pdu.rnti, pdu.handle);
    }
    if (is(Fault::UlExhaustionDropsLlrs)) {
      forget_llrs(record);
    }
  }
  if (is(Fault::UlRowsForgottenWithoutDecoding) && (entry.deadline_hit || !record.block)) {
    record.rows = rows_before;
  }
  finish_pusch(entry, pdu, record, slot);
  if (entry.tb_ok) {
    records_.erase(key);
  }
}

void ReferenceL1::combine(Record& record, const PuschPdu& pdu, const PuschSignal& signal,
                          bool is_new) {
  if (is(Fault::UlRowsOfLastTransmission)) {
    record.rows = 0;
  }
  const LdpcRateMatching rm = rate_matching(record.code, pdu.rv, pdu.qam_order);
  const auto g_bits = static_cast<uint32_t>(signal.ul_sch.size());
  uint32_t at = 0;
  for (uint32_t r = 0; r < record.code.n_blocks; ++r) {
    const uint32_t e = rate_matched_bits(g_bits, pdu.qam_order, record.code.n_blocks, r);
    rate_dematch(rm, std::span(signal.ul_sch).subspan(at, e), is_new, record.llr[r].data());
    record.rows |= transmitted_rows(rm, e);
    at += e;
  }
}

int64_t ReferenceL1::latest_end_ns(SlotPoint due) const {
  return ports_->clock.slot_start_ns(count_of(due)) - 180'000;
}

void ReferenceL1::forget_llrs(Record& record) {
  for (AlignedVector<int8_t>& llr : record.llr) {
    std::fill(llr.begin(), llr.end(), int8_t{0});
  }
}

void ReferenceL1::decode(Record& record, SlotPoint due, CrcEntry& entry) {
  const LdpcSegmentation& code = record.code;
  if (is(Fault::UlDecodesAgain)) {
    record.ok = 0;
  }
  // The clock stands still in here: either all of the block is in time or nothing of it.
  const auto limit_ns = static_cast<uint64_t>(latest_end_ns(due));
  LdpcJob job{};
  job.base_graph = code.base_graph;
  job.lifting_size = code.lifting_size;
  job.n_cb = code.n_cb;
  job.info_bits = code.info_bits;
  job.filler_bits = code.filler_bits;
  job.out_bits = code.out_bits;
  job.active_rows = record.rows;
  job.crc = code.crc;
  job.deadline_ns = is(Fault::UlDeadlineIgnored) ? UINT64_MAX : limit_ns;
  job.iteration_limit.store(tx_->cell.ldpc_max_iterations);
  std::vector<uint32_t> numbers;
  for (uint32_t r = 0; r < code.n_blocks; ++r) {
    if ((record.ok >> r & 1) == 0) {
      numbers.push_back(r);
      job.cbs.push_back({.llr = record.llr[r].data(),
                         .bits = record.block.bytes().data() + size_t{r} * code.out_bits / 8,
                         .status = CbStatus::NotDecoded,
                         .iterations = 0});
    }
  }
  job.cbs_left.store(static_cast<uint8_t>(job.cbs.size()));
  InlineExecutor executor;
  job.completion = &executor;
  job.on_done = [](uint32_t) noexcept {};
  if (!job.cbs.empty()) {
    GSTACK_ASSERT(decoder_->submit(job));
  }
  for (size_t i = 0; i < job.cbs.size(); ++i) {
    record.ok |= job.cbs[i].status == CbStatus::Ok ? 1U << numbers[i] : 0U;
    entry.deadline_hit |= job.cbs[i].status == CbStatus::NotDecoded;
    entry.ldpc_iterations = std::max(entry.ldpc_iterations, job.cbs[i].iterations);
  }
  if (entry.deadline_hit && is(Fault::UlDeadlineDropsLlrs)) {
    forget_llrs(record);
  }
  entry.deadline_hit = entry.deadline_hit && !is(Fault::UlDeadlineNotReported);
  entry.cb_ok_mask = static_cast<uint16_t>(record.ok);
  const bool all_ok = record.ok == (1U << code.n_blocks) - 1;
  entry.tb_ok =
      all_ok && (code.n_blocks == 1 || is(Fault::UlTbCrcIgnored) ||
                 crc(CrcType::Crc24A, record.block.bytes().data(), code.tb_bits + 24) == 0);
}

void ReferenceL1::finish_pusch(const CrcEntry& entry, const PuschPdu& pdu, Record& record,
                               SlotPoint slot) {
  PhyIndication data{};
  if (entry.tb_ok) {
    record.block.set_window(0, pdu.tb_size_bytes);
    if (is(Fault::UlTbBitWrong)) {
      record.block.bytes().back() ^= 1;
    }
    data.type = PhyIndication::Type::RxData;
    data.slot = slot;
    data.rx_data = {
        .handle = pdu.handle,
        .rnti = pdu.rnti,
        .harq_id = pdu.harq_id,
        .tb = is(Fault::UlReusesBlockOfL2) ? record.block.share() : record.block.release()};
    last_block_ = std::move(record.block);  // empty without the fault
    if (is(Fault::UlDataBeforeCrc)) {
      push_ul(data);
    }
  }
  write_crc(entry, slot);
  if (entry.tb_ok && !is(Fault::UlDataBeforeCrc)) {
    push_ul(data);
  }
}

}  // namespace

std::unique_ptr<L1> make_reference_l1(const L1Options& options, Fault fault) {
  return std::make_unique<ReferenceL1>(options, fault);
}

L1Factory reference_factory(Fault fault) {
  return {.name = "reference",
          .make = [fault](const L1Options& options) -> Result<std::unique_ptr<L1>> {
            return make_reference_l1(options, fault);
          }};
}

}  // namespace gstack::phy::backend
