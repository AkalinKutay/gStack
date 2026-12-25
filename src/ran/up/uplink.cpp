#include "ran/up/uplink.h"

#include <algorithm>
#include <memory>
#include <new>
#include <span>
#include <utility>

#include "common/types.h"

namespace gstack::ran::up {
namespace {

// Payload bytes of the blocks (ran-protocols.md 9.1)
constexpr uint32_t kSmallBlock = 2304, kLargeBlock = 9344;

}  // namespace

// GtpTxItem has no default value, so that the items are made in place.
class Uplink::Batch {
 public:
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init): only room for the items
  Batch() noexcept {}
  Batch(const Batch&) = delete;
  Batch& operator=(const Batch&) = delete;
  ~Batch() { std::destroy_n(items_, size_); }

  bool full() const noexcept { return size_ == kBatch; }
  void add(const Origin& from, const Packet& packet) noexcept {
    const auto size = static_cast<uint32_t>(packet.sdu.bytes().size());
    ::new (static_cast<void*>(items_ + size_)) GtpTxItem{.ue = from.ue,
                                                         .session = from.session,
                                                         .qfi = packet.qfi,
                                                         .sdu = BufferView(packet.sdu, 0, size)};
    ++size_;
  }
  std::span<const GtpTxItem> items() const noexcept { return {items_, size_}; }

 private:
  alignas(GtpTxItem) std::array<std::byte, kBatch * sizeof(GtpTxItem)> memory_;
  GtpTxItem* const items_ = reinterpret_cast<GtpTxItem*>(memory_.data());
  size_t size_ = 0;
};

Uplink::Uplink(IN3Port& n3, const UplinkLimits& limits)
    : n3_(n3),
      packets_(limits.packets),
      limits_{limits.transport_blocks, limits.small_blocks, limits.large_blocks},
      packets_per_ms_(limits.packets_per_ms),
      max_credit_(int64_t{limits.saved_packets} * kPerPacket) {
  GSTACK_ASSERT(packets_per_ms_ > 0 && max_credit_ > 0);
}

void Uplink::open(size_t place, UeKey ue, PduSessionId session) noexcept {
  GSTACK_ASSERT(!waiting().contains(place));
  origins_[place] = {.ue = ue, .session = session};
}

size_t Uplink::kind_of(const BufferBlock& block) noexcept {
  return block.capacity > kLargeBlock ? 0 : block.capacity <= kSmallBlock ? 1 : 2;
}

void Uplink::push(size_t place, Qfi qfi, BufferPtr sdu) noexcept {
  if (packets_.full()) {
    send_batch();  // before anything is decided: it may take the last packet of this DRB
  }
  const bool first = !waiting().contains(place);
  if ((first || packets_.back(place).sdu.block() != sdu.block()) &&
      !take_block(place, kind_of(*sdu.block()), first)) {
    dropped_.add();
    return;
  }
  packets_.push(place, {.sdu = std::move(sdu), .qfi = qfi});
}

bool Uplink::take_block(size_t place, size_t kind, bool first) noexcept {
  Share& share = shares_[static_cast<size_t>(origins_[place].ue.index)];
  if (share.waiting[kind] + waiting_blocks_[kind] >= limits_[kind]) {
    if (!first || share.extra_at != kPlaces) {
      return false;
    }
    share.extra_at = place;
  }
  ++share.waiting[kind];
  ++waiting_blocks_[kind];
  return true;
}

void Uplink::give_block(size_t place, size_t kind) noexcept {
  Share& share = shares_[static_cast<size_t>(origins_[place].ue.index)];
  --share.waiting[kind];
  --waiting_blocks_[kind];
  if (share.extra_at == place) {
    share.extra_at = kPlaces;
  }
}

// --- To N3 ---------------------------------------------------------------------------------------

void Uplink::refill(uint64_t now_us) noexcept {
  const auto passed_us = static_cast<int64_t>(std::min<uint64_t>(now_us - refilled_us_, 1'000'000));
  credit_ = std::min(credit_ + passed_us * packets_per_ms_, max_credit_);
  refilled_us_ = now_us;
}

uint64_t Uplink::may_send_at_us() const noexcept {
  return may_send() ? refilled_us_
                    : refilled_us_ + static_cast<uint64_t>(-credit_ / packets_per_ms_) + 1;
}

void Uplink::send_batch() noexcept {
  Batch batch;
  while (!batch.full() && !waiting().empty()) {
    const size_t place = waiting().next(turn_);
    turn_ = place + 1;
    for (size_t i = 0; i < kInTurn && !batch.full() && waiting().contains(place); ++i) {
      move_to(batch, place);
    }
  }
  send(batch);
}

void Uplink::send_batch_of(size_t place) noexcept {
  Batch batch;
  while (!batch.full() && waiting().contains(place)) {
    move_to(batch, place);
  }
  send(batch);
}

void Uplink::move_to(Batch& batch, size_t place) noexcept {
  const Packet packet = packets_.pop(place);
  const BufferBlock* const block = packet.sdu.block();
  if (!waiting().contains(place) || packets_.front(place).sdu.block() != block) {
    give_block(place, kind_of(*block));
  }
  batch.add(origins_[place], packet);
}

// What had to go before its time is not held against those that come after it: they wait for one
// batch at most.
void Uplink::send(const Batch& batch) noexcept {
  const std::span<const GtpTxItem> items = batch.items();
  credit_ = std::max(credit_ - static_cast<int64_t>(items.size()) * kPerPacket,
                     -static_cast<int64_t>(kBatch) * kPerPacket);
  n3_.send(items);
}

}  // namespace gstack::ran::up
