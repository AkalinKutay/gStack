#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "common/rt/rt_path.h"
#include "common/time/slot_point.h"
#include "common/types.h"
#include "phy/api/messages.h"
#include "ran/api/types.h"
#include "ran/mac/harq/harq_entity.h"
#include "ran/mac/harq/harq_release.h"
#include "ran/mac/tables/slot_timing.h"

// All HARQ entities of the cell and the results that L1 owes for the PDUs it was sent
// (ran-protocols.md 2.3). A result is matched by its handle only.
namespace gstack::ran {

inline constexpr size_t kMaxRaHarq = 16;  // random accesses at a time
inline constexpr uint8_t kMaxAcks = 8;    // of a UE in one UL slot; K1 is at most 8

// UlTtiRequest.pusch_due of a UL slot with PUSCH: the tick that decides on the repetitions.
GSTACK_RT inline SlotPoint pusch_due(const SlotTiming& timing, SlotPoint ul_slot) noexcept {
  return ul_slot + timing.ul_at(ul_slot).pusch_due_lead;
}

struct AckBit {
  uint8_t harq_id = 0;
  uint8_t bit = 0;  // in the HARQ-ACK part
  uint32_t seq = 0;
  bool proves_dci = false;  // see HarqEntity::on_ack()
  // != 0: if the UE has missed the DCI, it sends the same UCI without this many bits, and the CSI,
  // which is the last part, ends in as many 0s. An ACK that comes with them may be another bit.
  uint8_t shorter_by = 0;
};
struct UlExpectation {  // what is due for one PuschPdu or PucchPdu
  HarqEntity* entity = nullptr;
  SlotPoint slot{};
  bool pusch = false;
  uint8_t harq_id = 0;  // PUSCH
  bool sr = false, csi = false;
  bool sr_in_doubt = false;  // the UE may send without the bit of the SR, see UciResult
  uint16_t harq_bits = 0;    // more than acks if some of them have become void
  StaticVector<AckBit, kMaxAcks> acks;
};

struct CrcResult {
  // nullptr: nothing to do; the handle is unknown, or the process was released or has a new TB.
  HarqEntity* entity;
  uint8_t harq_id;
  SlotPoint slot;  // of the PUSCH
  bool tb_ok;
  bool given_up;    // L1 gets the HarqRelease
  bool grant_lost;  // the UE cannot have seen the grant
  LinkEffect effect;
};
struct UciResult {
  struct Ack {
    uint8_t harq_id;
    bool ok;        // the TB is delivered
    bool given_up;  // HARQ has dropped the TB. Neither: it waits for a repetition.
    Olla olla;
  };
  enum class Sr : uint8_t { NotExpected, Negative, Positive, Unknown };
  HarqEntity* entity = nullptr;  // nothing to do
  SlotPoint slot{};
  StaticVector<Ack, kMaxAcks> acks;
  Sr sr = Sr::NotExpected;
  std::optional<uint8_t> cqi;
  // The UE may have missed a DCI, or have no SR in the slot; then the CSI bits have moved, and the
  // CQI is another one.
  bool cqi_in_doubt = false;
  LinkEffect effect{};  // olla is None: every Ack has its own
};
struct RxDataResult {
  HarqEntity*
      entity;  // nullptr: nobody wants the TB; its buffer right is the caller's all the same
  SlotPoint slot;
};

struct HarqCounters {
  uint64_t no_record = 0;       // PDUs that were not sent because the table was full
  uint64_t unknown_handle = 0;  // results for no open record
  uint64_t stale = 0;           // results of processes that were released
  uint64_t dl_given_up = 0, ul_given_up = 0;
  uint64_t not_processed = 0;  // L1 did not look at a TB 4 times in a row; UL: given up as well
};

class Harq {
 public:
  Harq();
  Harq(const Harq&) = delete;
  Harq& operator=(const Harq&) = delete;

  GSTACK_RT HarqEntity& ue(UeIndex index) noexcept;
  GSTACK_RT HarqEntity& ra(size_t index) noexcept;
  HarqReleaseQueue& releases() noexcept { return releases_; }
  const HarqCounters& counters() const noexcept { return counters_; }
  size_t open_records() const noexcept { return kRecords - free_.size(); }

  // --- L1 -> L2, in the order of the rings -----------------------------------------------------

  GSTACK_RT CrcResult on_crc(const phy::CrcEntry& crc) noexcept;
  GSTACK_RT UciResult on_uci(const phy::UciEntry& uci) noexcept;
  GSTACK_RT RxDataResult on_rx_data(const phy::RxDataEntry& data) noexcept;
  // slot: PhyIndication.slot. PoolExhausted of a PUSCH; LateRequest or SlotMissed of a DL slot: its
  // TBs go to the repetitions at once. Other errors change nothing here.
  GSTACK_RT void on_error(const phy::ErrorIndication& error, SlotPoint slot) noexcept;
  // After the ControlResponse to Stop and the results that came before it: L1 has no HARQ records
  // any more. Frees all processes; NDIs stay.
  GSTACK_RT void on_stopped() noexcept;

  // --- For PucchAllocator ----------------------------------------------------------------------

  // The handle of a PDU. nullopt: the table is full. The PDU must not be sent then, and its
  // processes have gone on as after NotProcessed.
  GSTACK_RT std::optional<uint32_t> expect(const UlExpectation& expectation) noexcept;
  // The UE sends this HARQ-ACK where L1 is not asked to look: as after NotProcessed.
  GSTACK_RT void skip(HarqEntity& entity, std::span<const AckBit> acks) noexcept;

 private:
  static constexpr size_t kIndexBits = 9, kRecords = size_t{1} << kIndexBits;
  struct Record {
    UlExpectation expected{};
    uint32_t life = 0, ul_seq = 0;
    uint32_t handle = 0;
    bool crc_due = false, uci_due = false, data_due = false;
    bool pool_exhausted = false, grant_lost = false;
    bool data_wanted = false;
  };

  Record* find(uint32_t handle) noexcept;
  void close_if_done(Record& record) noexcept;
  bool is_current(const Record& record) const noexcept;
  void count(const HarqEntity::Step& step, bool ul) noexcept;

  HarqReleaseQueue releases_;
  std::array<std::optional<HarqEntity>, kMaxUe + kMaxRaHarq> entities_;
  std::array<Record, kRecords> records_{};
  StaticVector<uint16_t, kRecords> free_;
  HarqCounters counters_;
};

}  // namespace gstack::ran
