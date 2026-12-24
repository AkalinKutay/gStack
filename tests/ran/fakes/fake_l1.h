#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <utility>
#include <vector>

#include "common/buffer/pool.h"
#include "common/time/slot_point.h"
#include "ran/api/interfaces.h"
#include "tests/ran/fakes/fake_ran.h"

namespace gstack::ran::fakes {

// L1, radio-rx and radio-tx for the ran-slot loop: the state machine, the timing and the error
// contract of phy.md 6. What the UEs send comes from the on_* functions. Every wait() that returns
// a Tick puts the next slot on the air, so the loop under test sets the pace.
//
// Per phy.md 6.2 every PuschPdu gives exactly one Crc and every PucchPdu and every PuschPdu with
// UCI exactly one Uci, also after a late request, HarqRelease and Stop.
//
// L1 answers a faulty request with InvalidPdu or MsgSlotErr. It is an error of L2, and the fake
// aborts if it sees it. It sees the state, slot and number of the requests; in UL: two
// transmissions of a UE in a slot, pusch_due, the TB size, and a retransmission that does not fit
// its HARQ record; in DL: a missing SsbPdu or TB, the SFN bits of the MIB, tbs_lbrm_bytes = 0, and
// an allocation that is empty, leaves the BWP or touches the SSB (this one only without VRB
// interleaving). It does not see what needs the tables of L1: the TB size and base graph for the
// MCS, DMRS on closed REs, the PDCCH, CSI-RS and PRACH PDUs, the RBs in UL.
class FakeL1 final : public IPhyPort {
 public:
  using DetState = phy::DetState;

  struct UciPart {
    DetState state = DetState::Dtx;
    std::vector<bool> bits;  // as many as requested if Present
    phy::CrcStatus crc = phy::CrcStatus::NotPresent;
  };
  struct UciOutcome {
    UciPart harq, sr, csi1, csi2;
    int32_t ticks = 2;  // the tick after the slot that finds the result
    float sinr_db = 20;
    int32_t timing_offset_ns = 0;
  };
  struct PuschOutcome {
    DetState state = DetState::Dtx;
    // The code blocks can be decoded, provided that RV 0 or RV 3 was among the transmissions that
    // L1 has combined (only these decode on their own).
    bool good = false;
    std::vector<uint8_t> tb;  // zeros follow up to the size of the TB
    bool deadline_hit = false;
    bool pool_exhausted = false;  // as if tb_ul were empty
    int32_t ticks = 4;
    float sinr_db = 20;
    int32_t timing_offset_ns = 0;
    UciOutcome uci;
  };
  // SlotMissedUnreported: ind_tx was full.
  enum class DlOutcome : uint8_t { Sent, LateRequest, SlotMissed, SlotMissedUnreported };
  struct DlSlot {
    const phy::DlSlotRequest& request;
    std::vector<std::span<const uint8_t>> tbs;  // of request.tx_data.tbs
  };

  explicit FakeL1(FakeRan& ran, uint32_t tb_ul_blocks = 768);

  // The UEs. Without a function nobody sends (Dtx) and every DL slot is sent.
  std::function<PuschOutcome(const phy::PuschPdu&, SlotPoint)> on_pusch;
  std::function<UciOutcome(const phy::PucchPdu&, SlotPoint)> on_pucch;
  std::function<std::vector<phy::RachEntry>(const phy::PrachPdu&, SlotPoint)> on_prach;
  // The slot is on the air. Every slot with DL symbols once, in order.
  std::function<DlOutcome(const DlSlot&)> on_dl;
  // true: the UlTtiRequest of this slot came too late. The UEs send all the same.
  std::function<bool(SlotPoint)> ul_late;

  // The answer to the next request; the state stays as it is. config_field: what is wrong with the
  // ConfigRequest, for InvalidConfig.
  void fail_control(phy::ErrorCode code, uint32_t config_field = 1) {
    control_faults_.push_back({code, config_field});
  }
  Faults full;  // send_*(): the ring is full
  // ran-cp wrote to l2_cmd while the cell is stopped.
  void notify_command() noexcept { command_ = true; }
  // wait() would not return.
  bool idle() const noexcept;

  // For a loop that ends: whether everything that was sent is answered.
  size_t open_results() const noexcept { return open_.size(); }
  size_t tb_ul_held() const;  // blocks in HARQ records and undelivered results
  bool running() const noexcept { return state_ == State::Running; }
  SlotPoint on_air() const noexcept { return slot_point(now_); }

  // The last requests, the newest at the end.
  std::deque<phy::UlTtiRequest> ul_requests;
  std::deque<phy::DlSlotRequest> dl_requests;  // the BufferRefs are not valid
  std::vector<phy::PhyControlRequest> control_requests;

  bool send_control(const phy::PhyControlRequest& request) noexcept override;
  bool send_dl(const phy::DlSlotRequest& request) noexcept override;
  bool send_ul(const phy::UlTtiRequest& request) noexcept override;
  Wake wait(phy::SlotIndication& tick) noexcept override;
  bool poll(phy::PhyIndication& indication) noexcept override;
  void yield() noexcept override;

  // Slot on the air at the first tick after the first Start; the SFN wraps soon after it. A later
  // Start goes on after the last slot, since the clock never runs backwards.
  int64_t first_slot = kSlotsPerFrame * kFrames - 30;
  // Ticks between Stop and its ControlResponse, at most 4. What is decoded by the tick after them
  // is reported as usual, the rest is cancelled (phy.md 6.4).
  int32_t stop_ticks = 1;

 private:
  enum class State : uint8_t { Idle, Configured, Running, Stopping };
  // Stopped: the slot never came, so no UE has sent.
  enum class Reception : uint8_t { InTime, Late, Stopped };
  using Process = std::pair<Rnti, uint8_t>;
  struct Decoding {
    int64_t due = 0;  // tick
    SlotPoint slot{};
    phy::CrcEntry crc{};
    std::optional<Process> process;  // nullopt: detached from its record, or there was none
    BufferPtr tb;                    // goes with RxData
    bool pool_exhausted = false;
  };
  struct Record {  // UL HARQ (phy.md 6.1)
    uint32_t tb_size_bytes = 0;
    uint8_t ldpc_base_graph = 0;
    uint8_t rvs = 0;  // bit = RV that was combined
    BufferPtr tb;
    bool decoding = false, decoded = false;
  };
  struct DlSent {
    phy::DlSlotRequest request;
    std::vector<BufferPtr> tbs;
    std::vector<uint64_t> hashes;
  };
  struct Result {
    int64_t due = 0;
    phy::PhyIndication indication{};
  };

  bool has_dl(SlotPoint slot) const noexcept;
  bool has_ul(SlotPoint slot) const noexcept;
  bool has_ssb(SlotPoint slot) const noexcept;
  void check_dl(const phy::DlSlotRequest& request) const;
  void check_pdsch(const phy::PdschPdu& pdu) const;
  void check_ul(const phy::UlTtiRequest& request) const;
  void expect(uint32_t handle, bool crc, bool uci);

  void answer(phy::MessageId message, phy::ErrorCode code);
  void start_tick(phy::SlotIndication& tick);
  void transmit(SlotPoint slot);
  void receive(const phy::UlTtiRequest& request, Reception reception);
  void receive_pusch(const phy::PuschPdu& pdu, SlotPoint slot, Reception reception);
  void receive_uci(uint32_t handle, uint16_t rnti, phy::UciEntry::Source source,
                   const std::array<uint16_t, 4>& bits, const UciOutcome& outcome, SlotPoint slot);
  void release(Rnti rnti, uint16_t harq_mask);
  void release_all();
  void detach(Process process);
  void finish(Decoding& decoding, std::deque<phy::PhyIndication>& to);
  void emit_uci(const phy::PhyIndication& indication, std::deque<phy::PhyIndication>& to);
  void deliver_due();
  void finish_stop();

  FakeRan& ran_;
  AlignedVector<std::byte> tb_ul_memory_;
  std::unique_ptr<BufferPool> tb_ul_;

  State state_ = State::Idle;
  phy::ConfigRequest config_{};
  std::deque<std::pair<phy::ErrorCode, uint32_t>> control_faults_;
  uint32_t config_field_ = 0;
  std::optional<phy::ControlResponse> response_;
  int32_t ticks_left_ = 0;
  bool command_ = false;
  bool started_ = false;  // once

  int64_t now_ = 0;  // slot on the air
  SlotPoint target_{};
  bool in_tick_ = false, yielded_ = false, dl_sent_ = false, ul_sent_ = false;

  std::map<int64_t, DlSent> dl_;             // by slot count
  std::map<int64_t, phy::UlTtiRequest> ul_;  // by slot count
  std::map<Process, Record> harq_;
  std::vector<Decoding> decoding_;
  std::vector<Result> results_;                     // Uci, Rach and Error that are not due yet
  std::map<uint32_t, std::pair<bool, bool>> open_;  // handle -> Crc, Uci still to come
  std::deque<phy::PhyIndication> ind_ul_, ind_dl_, ind_tx_, ind_rx_, after_control_;
};

}  // namespace gstack::ran::fakes
