#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <vector>

#include "ran/api/interfaces.h"
#include "ran/rlc/um_entity.h"
#include "tests/ran/rlc/um_auditor.h"

namespace gstack::ran {

// Stands between a UM entity and its user, as AmAuditor does for AM: it gives every call to a
// UmAuditor as well and compares the state variables, the timer, the PDUs, the SDUs and the reports
// with it. What the standard does not say it holds against ran-protocols.md 3.4 and 10.4. The
// process aborts at the first difference, so tests and fuzz targets can both use it.
//
// The entity needs 64 blocks of each size for its UE.
class CheckedUm final : public IRlcEntity, public IRlcSink {
 public:
  CheckedUm(const RlcConfig& config, IRlcSink& sink);
  // The entity was opened with this object as its sink.
  void attach(IRlcEntity* entity);

  uint32_t pending_bytes(SlotPoint slot) const noexcept override;
  std::optional<uint32_t> head_arrival_us() const noexcept override;
  size_t pull_pdu(std::span<uint8_t> out, SlotPoint slot) noexcept override;
  void on_pdu(const BufferView& pdu, SlotPoint slot) noexcept override;
  void push_sdu(const RlcSdu& sdu) noexcept override;
  void tick(SlotPoint slot) noexcept override;
  uint32_t discard_expired(uint32_t now_us) noexcept override;
  void reconfigure(const RlcConfig& config) noexcept override;
  void reestablish(uint16_t epoch) noexcept override;

  bool on_sdu(const RlcRxSdu& sdu) noexcept override;
  bool on_status(const RlcStatus& status) noexcept override;
  void on_max_retx(const BearerId& bearer) noexcept override;

  UmAuditor::State state() const { return model_->state(); }
  uint64_t checks() const noexcept { return checks_; }

 private:
  struct TxSdu {
    uint32_t pdcp_sn, arrival_us, bytes_left;
    bool begun;
  };

  int64_t now(SlotPoint slot);
  uint32_t fill() const;
  void compare(const char* after);
  void require(bool holds, const char* what) const;

  RlcConfig config_;
  IRlcSink& sink_;
  std::optional<UmAuditor> model_;
  rlc::UmEntity* entity_ = nullptr;
  uint64_t checks_ = 0;
  std::optional<SlotPoint> last_slot_;
  int64_t slot_count_ = 0;

  std::deque<TxSdu> waiting_;          // not sent completely
  std::optional<uint32_t> last_done_;  // PDCP SN; the SDUs before it are done as well
  std::optional<uint32_t> discarded_;  // behind the SDU that is begun
  bool done_unreported_ = false;
  uint32_t reported_fill_ = 0;
  bool pushed_since_report_ = false;
  bool refused_ = false;  // a report in this call

  // What the entity has delivered during the call that is being checked
  std::optional<std::vector<uint8_t>> sdu_;
};

}  // namespace gstack::ran
