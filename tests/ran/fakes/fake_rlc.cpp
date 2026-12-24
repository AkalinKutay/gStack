#include "tests/ran/fakes/fake_rlc.h"

#include <algorithm>
#include <numeric>
#include <string>

namespace gstack::ran::fakes {
namespace {

enum : uint8_t { kWhole = 0, kFirst = 1, kLast = 2, kMiddle = 3 };

void write_header(std::span<uint8_t> out, uint8_t si, uint16_t sn) {
  out[0] = si;
  out[1] = static_cast<uint8_t>(sn >> 8);
  out[2] = static_cast<uint8_t>(sn);
}

uint8_t segment_info(bool first, bool last) {
  if (first) {
    return last ? kWhole : kFirst;
  }
  return last ? kLast : kMiddle;
}

void check_config(const RlcConfig& config) {
  const bool am = config.mode == RlcConfig::Mode::Am;
  GSTACK_ASSERT((config.sn_bits == 12 || config.sn_bits == (am ? 18 : 6)) && "sn_bits");
}

}  // namespace

std::vector<std::vector<uint8_t>> toy_rlc_pdus(std::span<const uint8_t> sdu, uint16_t sn,
                                               size_t pdu_bytes) {
  GSTACK_ASSERT(!sdu.empty() && pdu_bytes > kToyRlcHeader);
  std::vector<std::vector<uint8_t>> pdus;
  for (size_t at = 0; at < sdu.size();) {
    const size_t part = std::min(sdu.size() - at, pdu_bytes - kToyRlcHeader);
    std::vector<uint8_t> pdu(kToyRlcHeader + part);
    write_header(pdu, segment_info(at == 0, at + part == sdu.size()), sn);
    std::copy_n(sdu.begin() + static_cast<std::ptrdiff_t>(at), part, pdu.begin() + kToyRlcHeader);
    pdus.push_back(std::move(pdu));
    at += part;
  }
  return pdus;
}

// --- Factory ----------------------------------------------------------------------------------

FakeRlc::FakeRlc(FakeRan& ran, size_t max_entities) : ran_(ran), max_entities_(max_entities) {}
FakeRlc::~FakeRlc() = default;

IRlcEntity* FakeRlc::open(const BearerId& bearer, const RlcConfig& config,
                          IRlcSink& sink) noexcept {
  const rt::RtExemption exempt;
  ran_.record("Rlc.open");
  GSTACK_ASSERT(bearer.ue != kNoUe && bearer.lcid >= 1 && bearer.lcid <= 32 && "bearer");
  GSTACK_ASSERT(!entities_.contains({bearer.ue.index, bearer.lcid}) &&
                "the bearer is open already, perhaps for the last UE with this index");
  check_config(config);
  if (open_faults.next() || entities_.size() >= max_entities_) {
    return nullptr;
  }
  auto entity = std::make_unique<Entity>(ran_, bearer, config, sink);
  Entity* const opened = entity.get();
  entities_.emplace(std::pair{bearer.ue.index, bearer.lcid}, std::move(entity));
  return opened;
}

void FakeRlc::close(IRlcEntity* entity) noexcept {
  const rt::RtExemption exempt;
  ran_.record("Rlc.close");
  const auto it = std::find_if(entities_.begin(), entities_.end(),
                               [&](const auto& item) { return item.second.get() == entity; });
  GSTACK_ASSERT(it != entities_.end() && "close() of an entity that is not open");
  constexpr size_t kKept = 256;
  it->second->drop_all();
  it->second->closed_ = true;
  closed_.push_back(std::move(it->second));
  entities_.erase(it);
  if (closed_.size() > kKept) {
    closed_.pop_front();
  }
}

FakeRlc::Entity& FakeRlc::entity(UeIndex ue, Lcid lcid) {
  const auto it = entities_.find({ue, lcid});
  GSTACK_ASSERT(it != entities_.end() && "test: the bearer is not open");
  return *it->second;
}

// --- Entity: DL -------------------------------------------------------------------------------

void FakeRlc::Entity::enter(const char* method) const {
  ran_.record(std::string("Rlc.") + method);
  GSTACK_ASSERT(!closed_ && "call to an entity after close()");
}

void FakeRlc::Entity::drop_all() noexcept {
  tx_.clear();
  unacked_.clear();
  tx_sn_ = 0;
  delivered_.reset();
  reported_fill_ = 0;
  rx_sn_.reset();
  acknowledged_ul_.reset();
}

void FakeRlc::Entity::push_sdu(const RlcSdu& sdu) noexcept {
  const rt::RtExemption exempt;
  enter("push_sdu");
  const Entered entered(busy_, "push_sdu");
  GSTACK_ASSERT(sdu.bearer.ue == bearer_.ue && sdu.bearer.lcid == bearer_.lcid &&
                "SDU of another bearer");
  GSTACK_ASSERT(sdu.bearer.epoch == bearer_.epoch && "SDU of another epoch (9.5)");
  GSTACK_ASSERT(sdu.sdu.block != nullptr && sdu.sdu.len > 0 && "SDU without data");
  tx_.push_back({.sdu = BufferPtr::adopt(sdu.sdu),
                 .pdcp_sn = sdu.pdcp_sn,
                 .arrival_us = sdu.arrival_us,
                 .sent = 0,
                 .discarded = false});
}

uint32_t FakeRlc::Entity::queued_bytes() const noexcept {
  return std::accumulate(tx_.begin(), tx_.end(), 0U, [](uint32_t sum, const Tx& tx) {
    return tx.discarded ? sum : sum + static_cast<uint32_t>(tx.sdu.bytes().size()) - tx.sent;
  });
}

uint32_t FakeRlc::Entity::pending_bytes(SlotPoint) const noexcept {
  const rt::RtExemption exempt;
  enter("pending_bytes");
  const auto sdus =
      std::count_if(tx_.begin(), tx_.end(), [](const Tx& tx) { return !tx.discarded; });
  return queued_bytes() + static_cast<uint32_t>(sdus) * static_cast<uint32_t>(kToyRlcHeader);
}

std::optional<uint32_t> FakeRlc::Entity::head_arrival_us() const noexcept {
  const rt::RtExemption exempt;
  enter("head_arrival_us");
  return tx_.empty() ? std::nullopt : std::optional{tx_.front().arrival_us};
}

size_t FakeRlc::Entity::pull_pdu(std::span<uint8_t> out, SlotPoint) noexcept {
  const rt::RtExemption exempt;
  enter("pull_pdu");
  const Entered entered(busy_, "pull_pdu");
  if (tx_.empty() || out.size() <= kToyRlcHeader) {
    return 0;
  }
  Tx& tx = tx_.front();
  const std::span<const uint8_t> left = tx.sdu.bytes().subspan(tx.sent);
  const size_t part = std::min(left.size(), out.size() - kToyRlcHeader);
  const bool last = part == left.size();
  write_header(out, segment_info(tx.sent == 0, last), tx_sn_);
  std::copy_n(left.begin(), part, out.begin() + kToyRlcHeader);
  tx.sent += static_cast<uint32_t>(part);
  if (last) {
    ++tx_sn_;
    if (config_.mode == RlcConfig::Mode::Am) {
      unacked_.push_back(std::move(tx));
    } else {
      report(tx.pdcp_sn);  // UM: Delivered means sent or discarded (3.4)
    }
    tx_.pop_front();
    settle();
  }
  return kToyRlcHeader + part;
}

void FakeRlc::Entity::acknowledge() {
  GSTACK_ASSERT(config_.mode == RlcConfig::Mode::Am && "test: only AM has acknowledgements");
  const Entered entered(busy_, "acknowledge");
  if (!unacked_.empty()) {
    report(unacked_.back().pdcp_sn);
    unacked_.clear();
  }
}

void FakeRlc::Entity::fail_link() {
  GSTACK_ASSERT(config_.mode == RlcConfig::Mode::Am && "test: only AM has retransmissions");
  const Entered entered(busy_, "fail_link");
  sink_.on_max_retx(bearer_);
}

// Discarded SDUs count as delivered once nothing before them is left.
void FakeRlc::Entity::settle() {
  while (!tx_.empty() && tx_.front().discarded) {
    report(tx_.front().pdcp_sn);
    tx_.pop_front();
  }
}

void FakeRlc::Entity::report(uint32_t pdcp_sn) {
  delivered_ = pdcp_sn;
  flush_reports();
}

void FakeRlc::Entity::flush_reports() {
  using Type = RlcStatus::Type;
  if (delivered_ &&
      sink_.on_status({.type = Type::Delivered, .bearer = bearer_, .value = *delivered_})) {
    delivered_.reset();
  }
}

void FakeRlc::Entity::tick(SlotPoint slot) noexcept {
  const rt::RtExemption exempt;
  enter("tick");
  const Entered entered(busy_, "tick");
  GSTACK_ASSERT((!last_tick_ || slot_distance(slot, *last_tick_) > 0) && "two ticks for one slot");
  last_tick_ = slot;
  flush_reports();
  const uint32_t fill = queued_bytes();
  if (fill != reported_fill_ &&
      sink_.on_status({.type = RlcStatus::Type::TxFill, .bearer = bearer_, .value = fill})) {
    reported_fill_ = fill;
  }
}

uint32_t FakeRlc::Entity::discard_expired(uint32_t now_us) noexcept {
  const rt::RtExemption exempt;
  enter("discard_expired");
  const Entered entered(busy_, "discard_expired");
  if (config_.mode == RlcConfig::Mode::Am || config_.discard_ms == kInf16) {
    return 0;
  }
  uint32_t count = 0;
  for (Tx& tx : tx_) {
    // The difference is right across the wrap of the 32-bit clock.
    if (!tx.discarded && tx.sent == 0 && now_us - tx.arrival_us > config_.discard_ms * 1000U) {
      tx.discarded = true;
      tx.sdu.reset();
      ++count;
    }
  }
  settle();
  return count;
}

// --- Entity: UL and state ---------------------------------------------------------------------

void FakeRlc::Entity::on_pdu(const BufferView& pdu, SlotPoint) noexcept {
  const rt::RtExemption exempt;
  enter("on_pdu");
  const Entered entered(busy_, "on_pdu");
  const std::span<const uint8_t> bytes = pdu.bytes();
  if (bytes.size() <= kToyRlcHeader || bytes[0] > kMiddle) {
    return;
  }
  const uint8_t si = bytes[0];
  const auto sn = static_cast<uint16_t>(bytes[1] << 8 | bytes[2]);
  if (si == kWhole || si == kFirst) {
    rx_.clear();
    rx_sn_ = sn;
  } else if (rx_sn_ != sn) {
    return;  // the first segment is missing
  }
  const std::span<const uint8_t> data = bytes.subspan(kToyRlcHeader);
  const size_t before = rx_.size();
  rx_.insert(rx_.end(), data.begin(), data.end());
  if (si == kWhole || si == kLast) {
    const BufferPtr sdu = ran_.buffer(rx_);
    const BufferRef ref = sdu.share();
    if (sink_.on_sdu({.bearer = bearer_, .sdu = ref, .barrier = false})) {
      acknowledged_ul_ = sn;
    } else {
      BufferPtr::adopt(ref);
      if (config_.mode == RlcConfig::Mode::Am) {
        rx_.resize(before);  // as if this PDU had not come
        return;
      }
    }
    rx_sn_.reset();
  }
}

void FakeRlc::Entity::reconfigure(const RlcConfig& config) noexcept {
  const rt::RtExemption exempt;
  enter("reconfigure");
  const Entered entered(busy_, "reconfigure");
  GSTACK_ASSERT(config.mode == config_.mode && config.sn_bits == config_.sn_bits &&
                "mode and sn_bits cannot change");
  config_ = config;
}

void FakeRlc::Entity::reestablish(uint16_t epoch) noexcept {
  const rt::RtExemption exempt;
  enter("reestablish");
  const Entered entered(busy_, "reestablish");
  GSTACK_ASSERT(epoch != bearer_.epoch && "re-established twice for one epoch");
  flush_reports();  // still of the old epoch
  drop_all();
  bearer_.epoch = epoch;
}

// --- Sink -------------------------------------------------------------------------------------

bool FakeRlcSink::on_sdu(const RlcRxSdu& sdu) noexcept {
  const rt::RtExemption exempt;
  ran_.record("RlcSink.on_sdu");
  GSTACK_ASSERT(!sdu.barrier && "only mac/slot makes barriers");
  if (sdu_faults.next()) {
    return false;
  }
  const BufferPtr data = BufferPtr::adopt(sdu.sdu);
  GSTACK_ASSERT(data && "SDU without data");
  sdus.push_back({.bearer = sdu.bearer, .bytes = copy_of(data.bytes())});
  return true;
}

bool FakeRlcSink::on_status(const RlcStatus& status) noexcept {
  const rt::RtExemption exempt;
  ran_.record("RlcSink.on_status");
  GSTACK_ASSERT(status.type != RlcStatus::Type::Barrier && "only mac/slot makes barriers");
  if (status_faults.next()) {
    return false;
  }
  statuses.push_back(status);
  return true;
}

void FakeRlcSink::on_max_retx(const BearerId& bearer) noexcept {
  const rt::RtExemption exempt;
  ran_.record("RlcSink.on_max_retx");
  max_retx.push_back(bearer);
}

}  // namespace gstack::ran::fakes
