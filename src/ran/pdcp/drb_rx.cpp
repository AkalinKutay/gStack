#include <algorithm>
#include <utility>

#include "ran/pdcp/drb.h"

namespace gstack::ran::pdcp {
namespace {

// What a decompressed packet may have on top of the compressed one: IPv6, UDP and RTP take 60 bytes
// (ran-protocols.md 4.6), extension headers and CSRC lists some more.
constexpr size_t kMaxHeaderGrowth = 256;

// Exchanges the bits within every octet: the first COUNT of a status report is in the top bit.
constexpr uint64_t reverse_octets(uint64_t bits) noexcept {
  bits = (bits >> 1 & 0x5555555555555555) | (bits & 0x5555555555555555) << 1;
  bits = (bits >> 2 & 0x3333333333333333) | (bits & 0x3333333333333333) << 2;
  return (bits >> 4 & 0x0F0F0F0F0F0F0F0F) | (bits & 0x0F0F0F0F0F0F0F0F) << 4;
}

}  // namespace

void DrbRx::open(const DrbSetup& setup, const SecurityConfig& security) noexcept {
  sink_ = setup.sink;
  compressor_ = setup.compressor;
  bearer_ = setup.bearer;
  config_ = setup.config;
  sn_ = SnFormat(config_.sn_bits);
  keys_ = Protection(security, channel());
  window_.open(sn_.size());
  first_count_ = setup.first_count;
  rx_next_ = rx_deliv_ = handed_over_ = first_count_;
  reordering_ = status_report_seen_ = threshold_reported_ = false;
}

void DrbRx::close() noexcept {
  next_epoch_.reset();
  rx_deliv_ = rx_next_;
  uint32_t deliveries = kDeliveriesPerCall;
  hand_over(deliveries);
  keys_ = Protection{};
  pending_.clear();
  compressor_ = nullptr;
}

bool DrbRx::drain(Work& work) noexcept {
  while (!window_.empty()) {
    if (work.done()) {
      return false;
    }
    handed_over_ = window_.find(handed_over_, rx_deliv_);
    take(handed_over_);
    shared_.counters.closed.add();
    work.release();
  }
  return true;
}

Channel DrbRx::channel() const noexcept {
  const bool gnb = shared_.side == PdcpSide::Gnb;
  const bool sdap_header = gnb ? config_.sdap_ul_header : config_.sdap_dl_header;
  return {.bearer = static_cast<uint8_t>(bearer_.lcid - drb_lcid(1)),
          .direction = static_cast<uint8_t>(gnb ? 0 : 1),
          .clear_bytes = static_cast<uint8_t>(sn_.header_bytes() + (sdap_header ? 1 : 0)),
          .srb = false};
}

void DrbRx::on_sdu(const RlcRxSdu& sdu) noexcept {
  BufferPtr pdu = BufferPtr::adopt(sdu.sdu);
  uint32_t deliveries = kDeliveriesPerCall;
  hand_over(deliveries);
  if (sdu.barrier) {
    if (const std::optional<Protection> keys = pending_.take(sdu.bearer.epoch)) {
      on_barrier({.epoch = sdu.bearer.epoch, .keys = *keys}, deliveries);
    }
    return;
  }
  if (sdu.bearer.epoch != bearer_.epoch || next_epoch_) {
    shared_.counters.stale.add();
    return;
  }
  const std::span<const uint8_t> bytes = pdu.bytes();
  if (bytes.empty()) {
    shared_.counters.malformed.add();
  } else if ((bytes[0] & kDataPdu) != 0) {
    on_data_pdu(std::move(pdu), deliveries);
  } else {
    on_control_pdu(bytes);
  }
}

void DrbRx::on_control_pdu(std::span<const uint8_t> pdu) noexcept {
  switch (pdu[0] & kControlTypeMask) {
    case kStatusReport: {
      // The UE sends one after a re-establishment (TS 38.323 5.4.1; no DAPS, no data recovery). A
      // second one is not taken: each of them costs the sender a copy.
      if (config_.rlc_am && !std::exchange(status_report_seen_, true)) {
        tx_.on_status_report(pdu);
        return;
      }
      break;
    }
    case kRohcFeedback:
      if (compressor_ != nullptr && pdu.size() > 1) {
        compressor_->on_feedback(pdu.subspan(1));
        return;
      }
      break;
    default:  // EHC and UDC are not configured, the rest is reserved: 5.10
      break;
  }
  shared_.counters.malformed.add();
}

// TS 38.323 5.2.2.1
void DrbRx::on_data_pdu(BufferPtr pdu, uint32_t& deliveries) noexcept {
  const std::span<uint8_t> bytes = pdu.bytes();
  const size_t header = sn_.header_bytes();
  const size_t mac = keys_.mac_bytes();
  if (bytes.size() <= header + mac) {
    shared_.counters.malformed.add();
    return;
  }
  const std::optional<uint32_t> received = sn_.received_count(rx_deliv_, sn_.read_sn(bytes));
  if (!received) {
    shared_.counters.no_count.add();
    return;
  }
  const uint32_t count = *received;
  const bool duplicate = count < rx_deliv_ || window_.contains(count);
  if (!duplicate || keys_.checks_integrity()) {
    // Nobody else uses these bytes: the SDUs of a transport block do not overlap (9.3).
    const PduJob job{.count = count, .pdu = bytes};
    keys_.crypt({&job, 1});
    if (!keys_.verify(job)) {
      shared_.counters.integrity.add();
      sink_->on_drb_integrity_failure(bearer_, count);
      return;
    }
  }
  if (duplicate) {
    shared_.counters.duplicate.add();
    return;
  }

  pdu.set_window(pdu.offset() + static_cast<uint32_t>(header),
                 static_cast<uint32_t>(bytes.size() - header - mac));
  receive(count, std::move(pdu), deliveries);
  update_reordering();
  check_threshold();
}

// An SDU that was not received before; count >= RX_DELIV.
void DrbRx::receive(uint32_t count, BufferPtr sdu, uint32_t& deliveries) noexcept {
  if (count - handed_over_ >= sn_.size()) {
    // Farther from what the sink has than an SN reaches. Only a UE that skips whole windows gets
    // here, faster than the calls hand over what waits.
    shared_.counters.no_buffer.add();
    return;
  }
  rx_next_ = std::max(rx_next_, count + 1);
  if (count != rx_deliv_ && !store(count, sdu, false)) {
    // No memory to wait for what is missing: as if t-Reordering had expired for it.
    shared_.counters.gap_given_up.add();
    rx_deliv_ = count;
    hand_over(deliveries);
  }
  if (sdu) {  // count = RX_DELIV
    // If others are still to be handed over, it waits for its turn, at any price. A page is free
    // after its 256 SDUs at the latest.
    while (handed_over_ != rx_deliv_ && !store(count, sdu, true)) {
      uint32_t one = 1;
      hand_over(one);
    }
    if (sdu) {
      deliver(count, std::move(sdu));
      ++handed_over_;
    }
    ++rx_deliv_;
  }
  rx_deliv_ = window_.find_gap(rx_deliv_, rx_next_);
  hand_over(deliveries);
}

// false: there is no memory for it, and sdu is still the caller's.
bool DrbRx::store(uint32_t count, BufferPtr& sdu, bool urgent) noexcept {
  const BufferBlock* block = sdu.block();
  bool foreign = !shared_.packets.owns(block);
  if (foreign && !shared_.held.hold(block, false)) {
    BufferPtr copy;
    if (shared_.copies < shared_.max_copies) {
      copy = shared_.packets.copy(sdu.bytes());
    }
    if (copy) {
      shared_.counters.copied.add();
      sdu = std::move(copy);
      foreign = false;
    } else if (!urgent || !shared_.held.hold(block, true)) {
      return false;
    }
  }
  if (window_.insert(count, sdu)) {
    shared_.copies += foreign ? 0U : 1U;
    return true;
  }
  if (foreign) {
    shared_.held.drop(block);
  }
  return false;
}

BufferPtr DrbRx::take(uint32_t count) noexcept {
  BufferPtr sdu = window_.take(count);
  if (shared_.packets.owns(sdu.block())) {
    --shared_.copies;
  } else {
    shared_.held.drop(sdu.block());
  }
  return sdu;
}

// Gives the sink what is below RX_DELIV and counts it.
void DrbRx::hand_over(uint32_t& deliveries) noexcept {
  while (handed_over_ != rx_deliv_) {
    handed_over_ = window_.find(handed_over_, rx_deliv_);
    if (handed_over_ == rx_deliv_ || deliveries == 0) {
      break;
    }
    deliver(handed_over_, take(handed_over_));
    ++handed_over_;
    --deliveries;
  }
  if (next_epoch_ && handed_over_ == rx_deliv_) {
    const Epoch next = *next_epoch_;
    next_epoch_.reset();
    enter_epoch(next);
  }
}

void DrbRx::deliver(uint32_t count, BufferPtr sdu) noexcept {
  if (compressor_ != nullptr) {
    sdu = decompress(sdu.bytes());
    if (!sdu) {
      return;  // the sink sees the gap in COUNT
    }
  }
  sink_->on_drb_sdu(bearer_, count, std::move(sdu));
}

// The SDAP header, and with it the end marker of SDAP, is not compressed (TS 38.323 5.7.5).
BufferPtr DrbRx::decompress(std::span<const uint8_t> sdu) noexcept {
  const size_t sdap_bytes = channel().clear_bytes - sn_.header_bytes();
  const std::span<const uint8_t> compressed = sdu.subspan(sdap_bytes);
  BufferPtr packet = shared_.packets.acquire(sdu.size() + kMaxHeaderGrowth);
  if (!packet) {
    shared_.counters.no_buffer.add();
    return {};
  }
  std::copy_n(sdu.begin(), sdap_bytes, packet.bytes().begin());
  size_t size = 0;
  if (!compressed.empty()) {
    size = compressor_->decompress(compressed, packet.bytes().subspan(sdap_bytes), tx_);
    if (size == 0) {
      shared_.counters.rohc_rx.add();
      return {};
    }
  }
  packet.set_window(0, static_cast<uint32_t>(sdap_bytes + size));
  return packet;
}

// --- t-Reordering -----------------------------------------------------------------------------

void DrbRx::update_reordering() noexcept {
  if (reordering_ && rx_deliv_ >= rx_reord_) {
    reordering_ = false;
  }
  if (!reordering_ && rx_deliv_ < rx_next_) {
    start_reordering();
  }
}

void DrbRx::start_reordering() noexcept {
  reordering_ = true;
  rx_reord_ = rx_next_;
  deadline_us_ = kNotSet;
}

void DrbRx::tick(uint64_t now_us) noexcept {
  Work work;
  tx_.tick(now_us, work);
  shared_.drain(work);
  uint32_t deliveries = kDeliveriesPerCall;
  hand_over(deliveries);
  if (!reordering_) {
    return;
  }
  const uint64_t deadline_us = config_.t_reordering_ms == kInf16
                                   ? kNever
                                   : now_us + uint64_t{config_.t_reordering_ms} * 1000;
  if (deadline_us_ == kNotSet) {
    deadline_us_ = deadline_us;
  }
  if (now_us < deadline_us_) {
    return;
  }
  // 5.2.2.2
  shared_.counters.reordering_expired.add();
  rx_deliv_ = window_.find_gap(rx_reord_, rx_next_);
  hand_over(deliveries);
  reordering_ = false;
  if (rx_deliv_ < rx_next_) {
    start_reordering();
    deadline_us_ = deadline_us;
  }
}

void DrbRx::reconfigure(const PdcpConfig& config) noexcept {
  GSTACK_ASSERT(config.sn_bits == config_.sn_bits && config.rlc_am == config_.rlc_am &&
                config.rohc_max_cid == config_.rohc_max_cid &&
                config.rohc_rtp == config_.rohc_rtp && config.rohc_udp == config_.rohc_udp &&
                config.sdap_ul_header == config_.sdap_ul_header &&
                config.sdap_dl_header == config_.sdap_dl_header && "fixed when the DRB was opened");
  const bool restart = reordering_ && config.t_reordering_ms != config_.t_reordering_ms;
  config_ = config;
  if (restart) {
    start_reordering();  // 5.2.2.3
  }
}

void DrbRx::check_threshold() noexcept {
  if (rx_next_ >= kCountThreshold && !threshold_reported_) {
    threshold_reported_ = true;
    sink_->on_count_threshold(bearer_, rx_next_);
  }
}

// --- Re-establishment (ran-protocols.md 4.5, 9.5) ---------------------------------------------

void DrbRx::reestablish(uint16_t epoch, const SecurityConfig& security) noexcept {
  GSTACK_ASSERT(newer_epoch(epoch, bearer_.epoch) && "epochs go up");
  const Protection keys(security, channel());
  GSTACK_ASSERT(keys.mac_bytes() == keys_.mac_bytes());  // as in the sender
  pending_.add(epoch, keys);
}

void DrbRx::on_barrier(const Epoch& next, uint32_t& deliveries) noexcept {
  if (config_.rlc_am) {
    enter_epoch(next);
    return;
  }
  // What waits goes to the sink before the new epoch starts.
  reordering_ = false;
  rx_deliv_ = rx_next_;
  next_epoch_ = next;
  hand_over(deliveries);
}

void DrbRx::enter_epoch(const Epoch& next) noexcept {
  if (!config_.rlc_am) {
    rx_next_ = rx_deliv_ = handed_over_ = first_count_;
    threshold_reported_ = false;
  }
  if (compressor_ != nullptr) {
    compressor_->reset();
  }
  keys_ = next.keys;
  bearer_.epoch = next.epoch;
  status_report_seen_ = false;
}

BufferPtr DrbRx::make_status_report() const noexcept {
  // The bitmap goes from the COUNT after the first missing one to the last one received.
  const uint32_t n_bits = rx_next_ > rx_deliv_ ? rx_next_ - rx_deliv_ - 1 : 0;
  const size_t n_octets =
      std::min<size_t>((n_bits + 7) / 8, kMaxControlPduBytes - kStatusReportHeader);
  BufferPtr pdu = shared_.packets.acquire(kStatusReportHeader + n_octets);
  if (!pdu) {
    return {};
  }
  write_status_report_header(pdu.bytes(), rx_deliv_);
  const std::span<uint8_t> bitmap = pdu.bytes().subspan(kStatusReportHeader);
  for (size_t i = 0; i < n_octets; i += 8) {
    uint64_t bits = reverse_octets(window_.presence(rx_deliv_ + 1 + static_cast<uint32_t>(i) * 8));
    for (size_t k = i; k < std::min(i + 8, n_octets); ++k, bits >>= 8) {
      bitmap[k] = static_cast<uint8_t>(bits);
    }
  }
  return pdu;
}

}  // namespace gstack::ran::pdcp
