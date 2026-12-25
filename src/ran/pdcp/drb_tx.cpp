#include <algorithm>
#include <utility>

#include "ran/pdcp/drb.h"

namespace gstack::ran::pdcp {
namespace {

constexpr uint32_t kNone = TxNodes::kNone;
constexpr uint8_t kNoKey = UINT8_MAX;  // TxNode::key: not protected at present

}  // namespace

struct DrbTx::Batch {
  struct Item {
    uint32_t node;
    uint32_t count;
    bool again;  // in sent_ since an earlier epoch
  };
  StaticVector<Item, kBatch> items;
  uint32_t bytes = 0;
};

void DrbTx::open(const DrbSetup& setup, const SecurityConfig& security) noexcept {
  GSTACK_ASSERT(share_.held == TxBuffers::PerPool{});
  shared_.tx_buffers.open(share_);
  sink_ = setup.sink;
  compressor_ = setup.compressor;
  bearer_ = setup.bearer;
  config_ = setup.config;
  sn_ = SnFormat(config_.sn_bits);
  key_ = 0;
  keys_[key_] = Protection(security, channel());
  first_count_ = setup.first_count;
  head_ = delivered_ = submit_ = tx_next_ = first_count_;
  reported_fill_ = ring_bytes_ = 0;
  now_us_.reset();
  report_due_ = threshold_reported_ = work_left_ = false;
}

void DrbTx::close() noexcept {
  resend_ = vacate_at_ = kNone;
  keys_.fill(Protection{});
  key_users_.fill(0);
  pending_.clear();
  report_.reset();
  compressor_ = nullptr;
}

bool DrbTx::drain(Work& work, bool wait_for_rlc) noexcept {
  if (!give_all(queue_, work, wait_for_rlc) || !give_all(sent_, work, wait_for_rlc) ||
      !give_all(lost_, work, wait_for_rlc)) {
    return false;
  }
  shared_.tx_buffers.close(share_);
  return true;
}

Channel DrbTx::channel() const noexcept {
  const bool gnb = shared_.side == PdcpSide::Gnb;
  const bool sdap_header = gnb ? config_.sdap_dl_header : config_.sdap_ul_header;
  return {.bearer = static_cast<uint8_t>(bearer_.lcid - drb_lcid(1)),
          .direction = static_cast<uint8_t>(gnb ? 1 : 0),
          .clear_bytes = static_cast<uint8_t>(sn_.header_bytes() + (sdap_header ? 1 : 0)),
          .srb = false};
}

void DrbTx::on_sdu(BufferPtr sdu, uint32_t arrival_us) noexcept {
  const size_t size = sdu.bytes().size();
  const size_t sdap_bytes = channel().clear_bytes - sn_.header_bytes();
  if (size <= sdap_bytes || size > kMaxSduBytes) {
    shared_.counters.bad_size.add();
    return;
  }
  GSTACK_ASSERT(sdu.offset() >= sn_.header_bytes() &&
                sdu.block()->capacity - sdu.offset() - size >= kMacBytes &&
                "no room for the PDCP header and the MAC-I");
  const bool large = shared_.packets.is_large(sdu.block());
  if (!shared_.tx_buffers.take(large, share_)) {
    shared_.counters.queue.add();
    return;
  }
  const uint32_t node = shared_.nodes.take();
  GSTACK_ASSERT(node != kNone && "a node for every place");
  shared_.nodes[node].sdu = std::move(sdu);
  shared_.nodes[node].arrival_us = arrival_us;
  shared_.nodes[node].key = kNoKey;
  shared_.nodes[node].large = large;
  queue_.push(node);
}

// --- To RLC -----------------------------------------------------------------------------------

// Between the command and the barrier nothing is sent (ran-protocols.md 9.5). A status report must
// be the first PDU after a re-establishment (TS 38.323 5.4.1) and the compressor is reset by the
// receiver: both need the receiver in the same epoch. Its barrier comes with ours, in another ring.
bool DrbTx::may_send() const noexcept {
  const bool needs_receiver = report_due_ || compressor_ != nullptr;
  return pending_.empty() && (!needs_receiver || rx_.active_epoch() == bearer_.epoch) &&
         shared_.out.free_slots() != 0;
}

size_t DrbTx::pump(uint32_t budget_bytes) noexcept {
  Work work;
  release_delivered(work);
  const size_t written = may_send() && vacate_keys(work) ? send(budget_bytes, work) : 0;
  // Every unit of it was progress, so a caller that goes on comes to an end.
  work_left_ = work.done();
  return written;
}

size_t DrbTx::send(uint32_t budget_bytes, Work& work) noexcept {
  size_t written = 0;
  if (std::exchange(report_due_, false)) {
    written = send_control(rx_.make_status_report());
  }
  const uint32_t fill = rlc_fill();
  const size_t budget =
      std::min<size_t>(budget_bytes, fill < kRlcFillTarget ? kRlcFillTarget - fill : 0);
  while (written < budget) {
    Batch batch;
    collect(batch, static_cast<uint32_t>(budget - written), work);
    if (batch.items.empty()) {
      break;
    }
    submit(batch);
    written += batch.bytes;
  }
  check_threshold();
  return written;
}

// ran-slot reports the fill at the start of a tick and empties the ring after that (2.1), so what
// it took from the ring in the last slot is in neither number. RLC gets at most twice the target.
uint32_t DrbTx::rlc_fill() noexcept {
  if (shared_.out.popped() >= ring_mark_) {
    ring_bytes_ = 0;
  }
  return reported_fill_ + ring_bytes_;
}

void DrbTx::collect(Batch& batch, uint32_t budget_bytes, Work& work) noexcept {
  TxNodes& nodes = shared_.nodes;
  const size_t max_items = std::min(kBatch, shared_.out.free_slots());
  const auto fits = [&](size_t size) noexcept { return batch.bytes + size <= budget_bytes; };
  while (batch.items.size() < max_items && !work.done()) {
    if (resend_ != kNone) {
      TxNode& node = nodes[resend_];
      work.visit();
      if (submit_ < delivered_) {  // is here only because RLC still has it
        resend_ = node.next;
        ++submit_;
        continue;
      }
      if (node.sdu && was_received(submit_)) {
        unset_key(resend_);
        node.sdu.reset();  // keeps its place, or the UE could make a DRB have any number of nodes
        work.release();
      }
      if (node.sdu) {
        const size_t size = node.sdu.bytes().size();
        if (!fits(size)) {
          return;
        }
        batch.items.push_back({.node = resend_, .count = submit_, .again = true});
        batch.bytes += static_cast<uint32_t>(size);
        work.crypt(size);
      }
      resend_ = node.next;
      ++submit_;
      continue;
    }
    report_.reset();  // was for the SDUs up to here
    // Less than Window_Size on the way, or the receiver may take a COUNT for one of another HFN
    // (TS 38.323 5.2.1). COUNT does not wrap (6.3.5).
    const uint32_t node = queue_.front();
    if (node == kNone || tx_next_ + 1 - delivered_ >= sn_.window() || tx_next_ == UINT32_MAX) {
      return;
    }
    if (expired(node)) {  // more than one tick() could drop
      drop_expired(work);
      continue;
    }
    if (!fits(pdu_bytes(node))) {
      return;
    }
    work.crypt(nodes[node].sdu.bytes().size());
    if (compressor_ != nullptr && !compress(node)) {
      shared_.counters.rohc_tx.add();
      give(queue_.pop());
      continue;
    }
    add_header(queue_.pop(), tx_next_);
    batch.items.push_back({.node = node, .count = tx_next_, .again = false});
    batch.bytes += static_cast<uint32_t>(nodes[node].sdu.bytes().size());
    ++tx_next_;
    ++submit_;
  }
}

// By the status report.
bool DrbTx::was_received(uint32_t count) const noexcept {
  const std::optional<StatusReport> report =
      report_ ? read_status_report(report_.bytes()) : std::nullopt;
  return report && count < report->end() && report->received(count);
}

bool DrbTx::expired(uint32_t node) const noexcept {
  // The difference is right across the wrap of the 32-bit clock; an SDU may be younger than the
  // last tick().
  if (config_.discard_ms == kInf16 || !now_us_) {
    return false;
  }
  const auto age_us = static_cast<int32_t>(*now_us_ - shared_.nodes[node].arrival_us);
  return age_us >= int32_t{config_.discard_ms} * 1000;
}

// Before they get a COUNT, so the UE sees no gap. The queue is in the order of arrival: the first
// SDU that has not expired ends it.
void DrbTx::drop_expired(Work& work) noexcept {
  while (queue_.front() != kNone && !work.done() && expired(queue_.front())) {
    shared_.counters.expired.add();
    give(queue_.pop());
    work.release();
  }
}

// Of an SDU without COUNT; the compressor may still add or remove some bytes.
size_t DrbTx::pdu_bytes(uint32_t node) const noexcept {
  return sn_.header_bytes() + shared_.nodes[node].sdu.bytes().size() + keys_[key_].mac_bytes();
}

bool DrbTx::compress(uint32_t node) noexcept {
  BufferPtr& sdu = shared_.nodes[node].sdu;
  const auto sdap_bytes = static_cast<uint32_t>(channel().clear_bytes - sn_.header_bytes());
  const std::span<uint8_t> room(sdu.bytes().data() + sdap_bytes,
                                sdu.block()->capacity - sdu.offset() - sdap_bytes - kMacBytes);
  const std::span<uint8_t> out =
      std::span(shared_.scratch).first(std::min(shared_.scratch.size(), room.size()));
  const size_t size = compressor_->compress(sdu.bytes().subspan(sdap_bytes), out);
  if (size == 0) {
    return false;
  }
  std::copy_n(out.begin(), size, room.begin());
  sdu.set_window(sdu.offset(), sdap_bytes + static_cast<uint32_t>(size));
  return true;
}

void DrbTx::add_header(uint32_t node, uint32_t count) noexcept {
  BufferPtr& sdu = shared_.nodes[node].sdu;
  const auto size = static_cast<uint32_t>(pdu_bytes(node));
  sdu.set_window(sdu.offset() - static_cast<uint32_t>(sn_.header_bytes()), size);
  sn_.write_header(sdu.bytes(), kDataPdu, count);
}

void DrbTx::submit(const Batch& batch) noexcept {
  TxNodes& nodes = shared_.nodes;
  StaticVector<PduJob, kBatch> jobs;
  for (const Batch::Item& item : batch.items) {
    jobs.push_back({.count = item.count, .pdu = nodes[item.node].sdu.bytes()});
    // RLC has given up its rights at the barrier, so nobody reads the block now (9.5).
    uncover(item.node, item.count);
  }
  keys_[key_].protect(jobs);
  for (const Batch::Item& item : batch.items) {
    TxNode& node = nodes[item.node];
    if (config_.rlc_am) {
      node.key = key_;
      ++key_users_[key_];
    }
    push(node.sdu.share(), sn_.of(item.count), node.arrival_us);
    if (!item.again) {
      sent_.push(item.node);
    }
  }
}

void DrbTx::push(BufferRef pdu, uint32_t pdcp_sn, uint32_t arrival_us) noexcept {
  shared_.out.push({.bearer = bearer_, .sdu = pdu, .pdcp_sn = pdcp_sn, .arrival_us = arrival_us});
  ring_bytes_ += pdu.len;
  ring_mark_ = shared_.out.pushed();
}

// Returns the bytes written. Control PDUs have no SN. RLC reports the number of the last SDU that
// was delivered; that of the Data PDU before this one is true and tells nothing new.
size_t DrbTx::send_control(BufferPtr pdu) noexcept {
  if (!pdu || shared_.out.free_slots() == 0) {
    shared_.counters.control.add();
    return 0;
  }
  const size_t size = pdu.bytes().size();
  push(pdu.release(), sn_.of(submit_ - 1), now_us_.value_or(0));
  return size;
}

void DrbTx::send_feedback(std::span<const uint8_t> feedback) noexcept {
  // Feedback on a context that is reset in the UE, too, is of no use.
  if (!pending_.empty() || rx_.active_epoch() != bearer_.epoch) {
    return;
  }
  BufferPtr pdu = shared_.packets.acquire(1 + feedback.size());
  if (pdu) {
    pdu.bytes()[0] = kRohcFeedback;
    std::copy(feedback.begin(), feedback.end(), pdu.bytes().begin() + 1);
  }
  send_control(std::move(pdu));
}

void DrbTx::check_threshold() noexcept {
  if (tx_next_ >= kCountThreshold && !threshold_reported_) {
    threshold_reported_ = true;
    sink_->on_count_threshold(bearer_, tx_next_);
  }
}

// --- From RLC and from the UE -----------------------------------------------------------------

void DrbTx::on_status(const RlcStatus& status) noexcept {
  if (status.type == RlcStatus::Type::Barrier) {
    if (const std::optional<Protection> keys = pending_.take(status.bearer.epoch)) {
      enter_epoch(status.bearer.epoch, *keys);
    }
    return;
  }
  if (status.bearer.epoch != bearer_.epoch) {
    return;
  }
  if (status.type == RlcStatus::Type::TxFill) {
    reported_fill_ = status.value;
    return;
  }
  // SNs before delivered_ tell nothing new: a Control PDU, or a status report was faster.
  const uint32_t on_the_way = submit_ > delivered_ ? submit_ - delivered_ : 0;
  const uint32_t ahead = sn_.of(status.value - delivered_);
  if (ahead < on_the_way) {
    delivered_ += ahead + 1;
    Work work;
    release_delivered(work);
  }
}

// RLC gives up its right some slots after it has reported the SDU. Until then the buffer is not
// free and has to count for this DRB.
bool DrbTx::in_rlc(uint32_t node) const noexcept {
  // relaxed: whoever drops the last right synchronizes (BufferPtr); this is about the number only.
  return shared_.nodes[node].sdu.block()->refs.load(std::memory_order_relaxed) != 1;
}

void DrbTx::give(uint32_t node) noexcept {
  shared_.tx_buffers.give(shared_.nodes[node].large, share_);
  shared_.nodes.give(node);
}

// false: some are left.
bool DrbTx::give_all(TxQueue& queue, Work& work, bool wait_for_rlc) noexcept {
  while (queue.front() != kNone) {
    const uint32_t node = queue.front();
    if (work.done() || (wait_for_rlc && shared_.nodes[node].sdu && in_rlc(node))) {
      return false;
    }
    give(queue.pop());
    work.release();
  }
  return true;
}

// Gives back what the UE has, up to the limit of the call.
void DrbTx::release_delivered(Work& work) noexcept {
  TxNodes& nodes = shared_.nodes;
  while (sent_.front() != kNone && !work.done()) {
    const uint32_t node = sent_.front();
    if (nodes[node].sdu) {
      if (head_ >= delivered_ || in_rlc(node)) {
        break;
      }
      unset_key(node);
    }
    if (node == resend_) {
      resend_ = nodes[node].next;
      ++submit_;
    }
    if (node == vacate_at_) {
      vacate_at_ = nodes[node].next;
      ++vacate_count_;
    }
    give(sent_.pop());
    ++head_;
    delivered_ = std::max(delivered_, head_);
    work.release();
  }
}

// TS 38.323 5.4.2. What RLC has already will still be sent; the UE drops it.
void DrbTx::on_status_report(std::span<const uint8_t> pdu) noexcept {
  const std::optional<StatusReport> report = read_status_report(pdu);
  if (!report || report->fmc > tx_next_) {
    shared_.counters.malformed.add();
    return;
  }
  // Looked up when an SDU is about to be sent again. Without a buffer all of them are.
  report_ = shared_.packets.copy(pdu);
  delivered_ = std::max(delivered_, report->fmc);
  Work work;
  release_delivered(work);
}

void DrbTx::tick(uint64_t now_us, Work& work) noexcept {
  now_us_ = static_cast<uint32_t>(now_us);
  drop_expired(work);
  release_delivered(work);
  give_all(lost_, work, true);
}

// --- Re-establishment (ran-protocols.md 4.5, 9.5) ---------------------------------------------

void DrbTx::reconfigure(const PdcpConfig& config) noexcept {
  config_.discard_ms = config.discard_ms;
  config_.status_report_required = config.status_report_required;
}

void DrbTx::reestablish(uint16_t epoch, const SecurityConfig& security) noexcept {
  GSTACK_ASSERT(newer_epoch(epoch, bearer_.epoch) && "epochs go up");
  const Protection keys(security, channel());
  // TS 38.331 V17.18.0 PDCP-Config: integrityProtection cannot be changed after the setup.
  GSTACK_ASSERT(keys.mac_bytes() == keys_[key_].mac_bytes());
  pending_.add(epoch, keys);
}

void DrbTx::enter_epoch(uint16_t epoch, const Protection& keys) noexcept {
  if (key_users_[key_] != 0) {
    const std::optional<uint8_t> unused = unused_keys();
    GSTACK_ASSERT(unused && "vacate_keys() comes before the first use");
    key_ = *unused;
  }
  keys_[key_] = keys;

  bearer_.epoch = epoch;
  reported_fill_ = ring_bytes_ = 0;  // RLC is empty, and ran-slot drops what the ring still holds
  if (config_.rlc_am) {
    resend_ = sent_.front();
    submit_ = head_;
    report_due_ = config_.status_report_required;
  } else {
    lost_.append(sent_);
    head_ = delivered_ = submit_ = tx_next_ = first_count_;
    threshold_reported_ = false;
  }
}

// A set besides the present one that no SDU needs.
std::optional<uint8_t> DrbTx::unused_keys() const noexcept {
  for (uint8_t i = 0; i < kKeySets; ++i) {
    if (i != key_ && key_users_[i] == 0) {
      return i;
    }
  }
  return std::nullopt;
}

// Before the first SDU gets the present keys there must be an unused set for the keys after them.
// A UE that is re-established over and over without confirming anything leaves SDUs with the keys
// of many epochs: then the SDUs of the set with the fewest are deciphered, some in every call.
// false: not finished.
bool DrbTx::vacate_keys(Work& work) noexcept {
  if (key_users_[key_] != 0 || unused_keys()) {
    vacate_at_ = kNone;
    return true;
  }
  if (vacate_at_ == kNone) {
    vacate_ = key_ == 0 ? 1 : 0;
    for (uint8_t i = 0; i < kKeySets; ++i) {
      if (i != key_ && key_users_[i] < key_users_[vacate_]) {
        vacate_ = i;
      }
    }
    vacate_at_ = sent_.front();
    vacate_count_ = head_;
  }
  while (key_users_[vacate_] != 0) {
    if (work.done()) {
      return false;
    }
    work.visit();
    if (shared_.nodes[vacate_at_].key == vacate_) {
      work.crypt(shared_.nodes[vacate_at_].sdu.bytes().size());
      uncover(vacate_at_, vacate_count_);
    }
    vacate_at_ = shared_.nodes[vacate_at_].next;
    ++vacate_count_;
  }
  vacate_at_ = kNone;
  return true;
}

// Takes the protection off an SDU that has one.
void DrbTx::uncover(uint32_t node, uint32_t count) noexcept {
  if (shared_.nodes[node].key != kNoKey) {
    const PduJob job{.count = count, .pdu = shared_.nodes[node].sdu.bytes()};
    keys_[shared_.nodes[node].key].crypt({&job, 1});
    unset_key(node);
  }
}

void DrbTx::unset_key(uint32_t node) noexcept {
  const uint8_t key = std::exchange(shared_.nodes[node].key, kNoKey);
  if (key != kNoKey && --key_users_[key] == 0 && key != key_) {
    keys_[key] = Protection{};
  }
}

}  // namespace gstack::ran::pdcp
