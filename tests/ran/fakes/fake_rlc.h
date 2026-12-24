#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "ran/api/interfaces.h"
#include "tests/ran/fakes/fake_ran.h"

namespace gstack::ran::fakes {

// RLC with a toy format, for tests of the MAC: real sizes, segmentation and buffer rights, but no
// window, no STATUS PDU and no retransmission. A PDU is {SI, SN high, SN low} and data; SI is
// 0: whole SDU, 1: first, 2: last, 3: middle segment.
inline constexpr size_t kToyRlcHeader = 3;

// For the UE of a test: the UL PDUs of an SDU, each at most pdu_bytes long.
std::vector<std::vector<uint8_t>> toy_rlc_pdus(std::span<const uint8_t> sdu, uint16_t sn,
                                               size_t pdu_bytes);

class FakeRlc final : public IRlcFactory {
 public:
  class Entity;

  explicit FakeRlc(FakeRan& ran, size_t max_entities = kMaxUe * kMaxLc);
  ~FakeRlc() override;

  IRlcEntity* open(const BearerId& bearer, const RlcConfig& config,
                   IRlcSink& sink) noexcept override;
  void close(IRlcEntity* entity) noexcept override;

  // The open entity; aborts if there is none.
  Entity& entity(UeIndex ue, Lcid lcid);
  size_t open_count() const noexcept { return entities_.size(); }

  Faults open_faults;  // open() returns nullptr

 private:
  friend class Entity;
  FakeRan& ran_;
  const size_t max_entities_;
  std::map<std::pair<UeIndex, Lcid>, std::unique_ptr<Entity>> entities_;
  std::deque<std::unique_ptr<Entity>> closed_;  // the last ones, to catch calls after close()
};

class FakeRlc::Entity final : public IRlcEntity {
 public:
  Entity(FakeRan& ran, const BearerId& bearer, const RlcConfig& config, IRlcSink& sink)
      : ran_(ran), bearer_(bearer), config_(config), sink_(sink) {}

  // AM: the peer has everything that was sent completely. UM entities report Delivered themselves.
  void acknowledge();
  // AM: SN of the last UL SDU that a STATUS PDU would acknowledge. An SDU that the sink refused is
  // not acknowledged; the UE of the test sends its last PDU again.
  std::optional<uint16_t> acknowledged_ul() const noexcept { return acknowledged_ul_; }
  // AM: maxRetxThreshold is reached.
  void fail_link();
  const BearerId& bearer() const noexcept { return bearer_; }
  const RlcConfig& config() const noexcept { return config_; }
  uint32_t queued_bytes() const noexcept;  // of SDUs, without headers

  uint32_t pending_bytes(SlotPoint slot) const noexcept override;
  std::optional<uint32_t> head_arrival_us() const noexcept override;
  size_t pull_pdu(std::span<uint8_t> out, SlotPoint slot) noexcept override;
  void on_pdu(const BufferView& pdu, SlotPoint slot) noexcept override;
  void push_sdu(const RlcSdu& sdu) noexcept override;
  void tick(SlotPoint slot) noexcept override;
  uint32_t discard_expired(uint32_t now_us) noexcept override;
  void reconfigure(const RlcConfig& config) noexcept override;
  void reestablish(uint16_t epoch) noexcept override;

 private:
  struct Tx {
    BufferPtr sdu;
    uint32_t pdcp_sn = 0, arrival_us = 0;
    uint32_t sent = 0;       // bytes
    bool discarded = false;  // keeps its place until the SDUs before it are done
  };
  friend class FakeRlc;
  void enter(const char* method) const;
  void drop_all() noexcept;
  void settle();
  void report(uint32_t pdcp_sn);
  void flush_reports();

  FakeRan& ran_;
  BearerId bearer_;
  RlcConfig config_;
  IRlcSink& sink_;
  bool busy_ = false, closed_ = false;
  std::deque<Tx> tx_;       // not sent completely
  std::deque<Tx> unacked_;  // AM
  uint16_t tx_sn_ = 0;
  std::optional<uint32_t> delivered_;  // not reported yet
  uint32_t reported_fill_ = 0;
  std::optional<SlotPoint> last_tick_;
  std::optional<uint16_t> rx_sn_;  // of the SDU in rx_
  std::vector<uint8_t> rx_;
  std::optional<uint16_t> acknowledged_ul_;
};

// Takes what an RLC entity delivers, for tests of RLC.
class FakeRlcSink final : public IRlcSink {
 public:
  struct Sdu {
    BearerId bearer;
    std::vector<uint8_t> bytes;
  };

  explicit FakeRlcSink(FakeRan& ran) : ran_(ran) {}

  bool on_sdu(const RlcRxSdu& sdu) noexcept override;
  bool on_status(const RlcStatus& status) noexcept override;
  void on_max_retx(const BearerId& bearer) noexcept override;

  std::vector<Sdu> sdus;
  std::vector<RlcStatus> statuses;
  std::vector<BearerId> max_retx;
  Faults sdu_faults, status_faults;  // the ring is full

 private:
  FakeRan& ran_;
};

}  // namespace gstack::ran::fakes
