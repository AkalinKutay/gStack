#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <utility>

#include "common/buffer/pool.h"
#include "common/types.h"
#include "ran/pdcp/counters.h"
#include "ran/pdcp/pdcp.h"
#include "ran/pdcp/pdu.h"
#include "ran/pdcp/protection.h"

namespace gstack::ran {
namespace pdcp {
namespace {

constexpr SnFormat kSn(12);  // TS 38.323 V17.5.0 table 6.3.2-1
constexpr size_t kHeader = kSn.header_bytes();
constexpr size_t kMaxPdu = kHeader + kMaxSduBytes + kMacBytes;
constexpr size_t kPacketBlock = 2304;  // of pkt_cp (ran-protocols.md 9.1)
constexpr uint32_t kSrbs = 2 * kMaxUe;
// A UE that waits for its registration has said nearly all it has to say.
constexpr uint32_t kMostUnprotected = 4;

// What the messages that wait for an earlier one may hold of a pool. A gap can stay for ever, so a
// UE that leaves one on purpose must not take the blocks of the others, nor those of DL messages
// (ran-protocols.md 9.3).
struct WaitingLimits {
  uint32_t blocks;  // of all SRBs
  uint32_t own;     // that every SRB can always have
  uint32_t max;     // of one SRB

  // The blocks that are nobody's own. The two SRBs of a UE get half of them at most.
  constexpr uint32_t shared() const noexcept { return blocks - own * kSrbs; }
  constexpr uint32_t shared_by_ue() const noexcept { return shared() / 2; }
};
constexpr WaitingLimits kSmall{.blocks = 384, .own = 4, .max = 64};
constexpr WaitingLimits kLarge{.blocks = 96, .own = 1, .max = 16};
static_assert(kSmall.own * kSrbs <= kSmall.blocks && kLarge.own * kSrbs <= kLarge.blocks);
// A UECapabilityInformation comes in up to 16 parts (TS 38.331 V17.18.0 6.2.2, segmentNumber). All
// but the first one may wait.
constexpr uint32_t kCapabilityParts = 16;
static_assert(kLarge.max >= kCapabilityParts - 1 &&
              kLarge.own + kLarge.shared_by_ue() >= kCapabilityParts - 1);

class WaitingRoom {
 public:
  WaitingRoom(BufferPool& pool, const WaitingLimits& limits) noexcept
      : pool_(pool), limits_(limits), shared_(limits.shared()) {}

  // held: the blocks that the SRB, one of this UE, has here. Empty: there is none for it.
  BufferPtr copy(std::span<const uint8_t> pdu, UeIndex ue, uint32_t& held) noexcept {
    const bool own = held < limits_.own;
    uint32_t& of_ue = shared_of_ue_[static_cast<size_t>(ue)];
    if (held >= limits_.max || (!own && (shared_ == 0 || of_ue == limits_.shared_by_ue()))) {
      return {};
    }
    BufferPtr buffer = pool_.try_acquire();
    if (!buffer || buffer.bytes().size() < pdu.size()) {
      return {};
    }
    buffer.set_window(0, static_cast<uint32_t>(pdu.size()));
    std::copy(pdu.begin(), pdu.end(), buffer.bytes().begin());
    if (!own) {
      --shared_;
      ++of_ue;
    }
    ++held;
    return buffer;
  }
  void leave(UeIndex ue, uint32_t& held) noexcept {
    if (held-- > limits_.own) {
      ++shared_;
      --shared_of_ue_[static_cast<size_t>(ue)];
    }
  }

 private:
  BufferPool& pool_;
  WaitingLimits limits_;
  uint32_t shared_;  // blocks left besides the own ones
  std::array<uint32_t, kMaxUe> shared_of_ue_{};
};

struct SrbShared {
  PdcpSide side;
  DlSrbRing& out;
  std::array<WaitingRoom, 2> rooms;  // for messages that fit into pkt_cp, and for the others
  Counters counters;
};

class SrbEntity final : public ISrbPdcp {
 public:
  SrbEntity(SrbShared& shared, const BearerId& bearer, ISrbSink& sink)
      : shared_(shared),
        bearer_(bearer),
        sink_(sink),
        tx_keys_(SecurityConfig{}, channel(true)),
        rx_keys_(SecurityConfig{}, channel(false)) {
    GSTACK_ASSERT((bearer.lcid == 1 || bearer.lcid == 2) && "SRB1 or SRB2");
    GSTACK_ASSERT(static_cast<size_t>(bearer.ue.index) < kMaxUe);
  }
  SrbEntity(const SrbEntity&) = delete;
  SrbEntity& operator=(const SrbEntity&) = delete;
  ~SrbEntity() override { forget_waiting(); }

  uint32_t send(BufferPtr pdu) override;
  void on_sdu(const RlcRxSdu& sdu) override;
  void set_tx_security(const SecurityConfig& config) override {
    GSTACK_ASSERT(!refresh_ && "the keys change at the barrier");
    tx_keys_ = Protection(config, channel(true));
  }
  void set_rx_security(const SecurityConfig& config) override {
    GSTACK_ASSERT(!refresh_ && "the keys change at the barrier");
    // The SecurityModeCommand has gone out: integrity without the cipher, which comes later.
    const bool is_smc = bearer_.lcid == 1 && !rx_keys_.checks_integrity() && !config.cipher;
    rx_keys_ = Protection(config, channel(false));
    unprotected_left_ = is_smc && rx_keys_.checks_integrity() ? kMostUnprotected : 0;
  }
  void reestablish(uint16_t epoch, const SecurityConfig& config, bool at_barrier) override;

 private:
  struct Refresh {
    uint16_t epoch;
    Protection tx_keys, rx_keys;
  };
  struct Waiting {
    BufferPtr pdu;
    size_t room;
  };
  using WaitingMap = std::map<uint32_t, Waiting>;

  Channel channel(bool tx) const noexcept {
    const bool downlink = tx == (shared_.side == PdcpSide::Gnb);
    return {.bearer = static_cast<uint8_t>(bearer_.lcid - 1),
            .direction = static_cast<uint8_t>(downlink ? 1 : 0),
            .clear_bytes = static_cast<uint8_t>(kHeader),
            .srb = true};
  }
  void start_epoch(uint16_t epoch, const Protection& tx_keys, const Protection& rx_keys);
  void on_data_pdu(BufferPtr pdu);
  void wait(uint32_t count, std::span<const uint8_t> pdu);
  BufferPtr take(WaitingMap::iterator waiting);
  void forget_waiting();
  bool deliver(BufferPtr pdu);

  SrbShared& shared_;
  BearerId bearer_;
  ISrbSink& sink_;
  Protection tx_keys_, rx_keys_;
  std::optional<Refresh> refresh_;
  uint32_t tx_next_ = 0;   // TX_NEXT
  uint32_t rx_deliv_ = 0;  // RX_DELIV
  // By COUNT, still protected: only when its turn comes is it certain which keys apply, because the
  // message before it may change them. t-Reordering is infinite (TS 38.331 V17.18.0 9.2.1), so
  // there is no RX_NEXT, no RX_REORD and no timer.
  WaitingMap waiting_;
  std::array<uint32_t, 2> held_{};  // by waiting_, in each of the rooms
  bool stuck_ = false;              // a message is lost for good: nothing is delivered any more
  // Messages from before the UE had the keys that may still come (ISrbSink::on_srb_unprotected())
  uint32_t unprotected_left_ = 0;
};

uint32_t SrbEntity::send(BufferPtr pdu) {
  GSTACK_ASSERT(pdu && "send() without a message");
  GSTACK_ASSERT(tx_next_ != UINT32_MAX && "COUNT does not wrap");
  const size_t size = pdu.bytes().size();
  GSTACK_ASSERT(size > 0 && size <= kMaxSduBytes && pdu.offset() >= kHeader &&
                pdu.block()->capacity - pdu.offset() - size >= kMacBytes &&
                "no room for the header and the MAC-I around the message");
  pdu.set_window(pdu.offset() - static_cast<uint32_t>(kHeader),
                 static_cast<uint32_t>(kHeader + size + kMacBytes));
  const uint32_t count = tx_next_++;
  kSn.write_header(pdu.bytes(), 0, count);
  const PduJob job{.count = count, .pdu = pdu.bytes()};
  tx_keys_.protect({&job, 1});
  const uint32_t sn = kSn.of(count);
  // arrival_us counts only for RLC UM and for flows with a delay budget (2.4.1).
  GSTACK_ASSERT(shared_.out.try_push(
                    {.bearer = bearer_, .sdu = pdu.release(), .pdcp_sn = sn, .arrival_us = 0}) &&
                "dl_srb is full");
  return sn;
}

void SrbEntity::on_sdu(const RlcRxSdu& sdu) {
  BufferPtr pdu = BufferPtr::adopt(sdu.sdu);
  if (sdu.barrier) {
    if (refresh_ && refresh_->epoch == sdu.bearer.epoch) {
      const Refresh refresh = *refresh_;
      start_epoch(refresh.epoch, refresh.tx_keys, refresh.rx_keys);
    }
    return;
  }
  if (sdu.bearer.epoch != bearer_.epoch) {
    shared_.counters.stale.add();
    return;
  }
  on_data_pdu(std::move(pdu));
}

// TS 38.323 5.2.2.1
void SrbEntity::on_data_pdu(BufferPtr pdu) {
  const std::span<const uint8_t> bytes = pdu.bytes();
  if (bytes.size() <= kHeader + kMacBytes || bytes.size() > kMaxPdu) {
    shared_.counters.malformed.add();
    return;
  }
  if (stuck_) {
    shared_.counters.no_buffer.add();
    return;
  }
  const std::optional<uint32_t> count = kSn.received_count(rx_deliv_, kSn.read_sn(bytes));
  if (!count) {
    shared_.counters.no_count.add();
    return;
  }
  if (*count < rx_deliv_) {
    // Not verified: with keys that came after it, it would count as an integrity failure.
    shared_.counters.duplicate.add();
    return;
  }
  if (*count > rx_deliv_) {
    wait(*count, bytes);
    return;
  }
  while (deliver(std::move(pdu))) {
    const auto next = waiting_.find(rx_deliv_);
    if (next == waiting_.end()) {
      break;
    }
    pdu = take(next);
  }
}

// Always a copy, so that a UE cannot keep the blocks of L1 and RLC (ran-protocols.md 9.3). RLC has
// confirmed the message, so the UE will not send it again: if there is no room for it, the SRB
// stands still from there on, and the connection has to be released.
void SrbEntity::wait(uint32_t count, std::span<const uint8_t> pdu) {
  const auto same = waiting_.find(count);
  if (same != waiting_.end()) {
    // 5.2.2.1: a PDU that fails the check counts as not received, so it must not keep out the right
    // one. Counter mode: the second crypt() undoes the first one.
    const PduJob job{.count = count, .pdu = same->second.pdu.bytes()};
    rx_keys_.crypt({&job, 1});
    const bool valid = rx_keys_.verify(job);
    rx_keys_.crypt({&job, 1});
    shared_.counters.duplicate.add();
    if (valid) {
      return;
    }
    take(same);
  }
  const size_t room = pdu.size() <= kPacketBlock ? 0 : 1;
  BufferPtr copy = shared_.rooms[room].copy(pdu, bearer_.ue.index, held_[room]);
  if (!copy) {
    shared_.counters.no_buffer.add();
    forget_waiting();
    stuck_ = true;
    sink_.on_srb_stuck(bearer_.ue, bearer_.lcid);
    return;
  }
  waiting_.emplace(count, Waiting{.pdu = std::move(copy), .room = room});
}

BufferPtr SrbEntity::take(WaitingMap::iterator waiting) {
  BufferPtr pdu = std::move(waiting->second.pdu);
  const size_t room = waiting->second.room;
  shared_.rooms[room].leave(bearer_.ue.index, held_[room]);
  waiting_.erase(waiting);
  return pdu;
}

void SrbEntity::forget_waiting() {
  while (!waiting_.empty()) {
    take(waiting_.begin());
  }
}

// The PDU with COUNT = RX_DELIV. false: it was not valid. The sink may change the keys, or start
// COUNT anew, before it returns.
bool SrbEntity::deliver(BufferPtr pdu) {
  const PduJob job{.count = rx_deliv_, .pdu = pdu.bytes()};
  const auto size = static_cast<uint32_t>(job.pdu.size() - kHeader - kMacBytes);
  rx_keys_.crypt({&job, 1});
  if (!rx_keys_.verify(job)) {
    const std::span<const uint8_t> mac = job.pdu.last(kMacBytes);
    if (unprotected_left_ != 0 &&
        std::all_of(mac.begin(), mac.end(), [](uint8_t octet) { return octet == 0; }) &&
        sink_.on_srb_unprotected(bearer_.ue, bearer_.lcid, BufferView(pdu, kHeader, size))) {
      if (unprotected_left_ != 0) {  // the sink may have changed the keys
        --unprotected_left_;
      }
      ++rx_deliv_;
      return true;
    }
    shared_.counters.integrity.add();
    sink_.on_srb_integrity_failure(bearer_.ue, bearer_.lcid);
    return false;
  }
  unprotected_left_ = 0;
  ++rx_deliv_;
  sink_.on_srb_sdu(bearer_.ue, bearer_.lcid, BufferView(pdu, kHeader, size));
  return true;
}

void SrbEntity::reestablish(uint16_t epoch, const SecurityConfig& config, bool at_barrier) {
  GSTACK_ASSERT(newer_epoch(epoch, bearer_.epoch) && "epochs go up");
  GSTACK_ASSERT(config.integrity && "re-establishment needs AS security");
  const Protection tx_keys(config, channel(true)), rx_keys(config, channel(false));
  if (!at_barrier) {
    start_epoch(epoch, tx_keys, rx_keys);
    return;
  }
  GSTACK_ASSERT(!refresh_ && "a second key refresh before the barrier of the first one");
  refresh_ = Refresh{.epoch = epoch, .tx_keys = tx_keys, .rx_keys = rx_keys};
}

// TS 38.323 5.1.2
void SrbEntity::start_epoch(uint16_t epoch, const Protection& tx_keys, const Protection& rx_keys) {
  bearer_.epoch = epoch;
  tx_keys_ = tx_keys;
  rx_keys_ = rx_keys;
  tx_next_ = rx_deliv_ = unprotected_left_ = 0;
  forget_waiting();
  stuck_ = false;
  refresh_.reset();
}

class SrbFactory final : public ISrbPdcpFactory {
 public:
  SrbFactory(PdcpSide side, DlSrbRing& out, BufferPool& packets, BufferPool& large_packets)
      : shared_{.side = side,
                .out = out,
                .rooms = {WaitingRoom(packets, kSmall), WaitingRoom(large_packets, kLarge)},
                .counters = Counters(side)} {}

  std::unique_ptr<ISrbPdcp> create(const BearerId& bearer, ISrbSink& sink) override {
    return std::make_unique<SrbEntity>(shared_, bearer, sink);
  }

 private:
  SrbShared shared_;
};

}  // namespace
}  // namespace pdcp

std::unique_ptr<ISrbPdcpFactory> make_srb_pdcp_factory(PdcpSide side, DlSrbRing& out,
                                                       BufferPool& packets,
                                                       BufferPool& large_packets) {
  return std::make_unique<pdcp::SrbFactory>(side, out, packets, large_packets);
}

}  // namespace gstack::ran
