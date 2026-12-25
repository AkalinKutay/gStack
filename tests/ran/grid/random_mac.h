#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "common/buffer/pool.h"
#include "ran/mac/dci/dci_sizes.h"
#include "ran/mac/harq/harq.h"
#include "ran/mac/sched/grid/cell_layout.h"
#include "ran/mac/sched/grid/dl_grid.h"
#include "ran/mac/sched/grid/ul_grid.h"
#include "ran/mac/sched/pdcch/pdcch_allocator.h"
#include "ran/mac/sched/pucch/pucch_allocator.h"
#include "tests/ran/fakes/fake_l1.h"
#include "tests/ran/grid/re_auditor.h"
#include "tests/ran/grid/ue_model.h"

namespace gstack::ran::test {

struct LoadChoice {
  CellConfig cell{};
  size_t n_ue = kMaxUe;
  uint8_t max_cb = 14;
  uint64_t seed = 1;
  AirChances air;
  double lost_slot = 0.01, unreported_slot = 0.002, late_ul = 0.001;
  // How often in a slot something happens to a UE: it leaves, comes back, loses its timing, gets a
  // new C-RNTI, a new configuration ...
  double event = 0.02;
  double broadcast = 0.1, random_access = 0.02;
  double dl_load = 0.9, ul_load = 0.8;  // a UE that is asked has data
  double fallback = 0.15;
  bool csi = true;  // the UEs have CSI reports
  // What can happen
  enum class Event : uint8_t { Leave, TimingLoss, NewRnti, ResourcesLost, Reconfigure, Fallback };
  std::vector<Event> events = {Event::Leave,         Event::TimingLoss,  Event::NewRnti,
                               Event::ResourcesLost, Event::Reconfigure, Event::Fallback};
};

// A MAC without a policy: draws UEs, RBs and aggregation levels at random and takes whatever
// src/ran/mac/sched and src/ran/mac/harq allow. FakeL1 checks the contract of L1, ReAuditor the
// resource elements, UeModel the standards on the side of the UE; this class compares what the
// gNB has made of the answers with what the UEs meant.
class RandomMac {
 public:
  explicit RandomMac(const LoadChoice& choice);
  ~RandomMac();
  RandomMac(const RandomMac&) = delete;
  RandomMac& operator=(const RandomMac&) = delete;

  void run(int64_t n_slots);

  Findings findings;
  ReAuditor auditor;

  struct Seen {
    uint64_t dl_tbs = 0, dl_delivered = 0, dl_given_up = 0, dl_dropped = 0;
    uint64_t ul_tbs = 0, ul_delivered = 0, ul_given_up = 0, ul_dropped = 0;
    uint64_t doubted_acks = 0;  // that the gNB did not trust, see AckBit::shorter_by
    uint64_t lost_slots = 0, removed_ues = 0, resets = 0, timing_losses = 0, reconfigured = 0;
    uint64_t msg3 = 0, msg4_delivered = 0, expired_accesses = 0;
    uint64_t dci_0_0 = 0, dci_0_1 = 0, dci_1_0 = 0, dci_1_1 = 0;
    uint32_t max_cb_in_slot = 0, max_dl_busy = 0, max_records = 0;
    uint64_t missed_contacts = 0, explained_misses = 0;
    uint64_t sent = 0;         // PUSCHs and PUCCHs that UEs had on the air
    uint64_t wrong_cqis = 0;   // that were marked as doubtful, see UciResult::cqi_in_doubt
    uint32_t max_dl_tx = 0;    // most PDSCHs with one TB
    uint64_t late_ul_tbs = 0;  // see unheard_ul_
    uint64_t no_ack_place = 0, no_harq = 0, no_dci_place = 0, no_rbs = 0;  // refused PDSCHs
    std::array<uint32_t, kGridSlots> dl_by_place{};                        // PDSCHs with a C-RNTI
  };
  const Seen& seen() const noexcept { return seen_; }
  const HarqCounters& harq_counters() const { return harq_->counters(); }
  UeModel::Seen ue_seen() const;

 private:
  struct Ue {
    std::array<UeL2Config, 2> configs;  // equal: a change leaves the resources as they are
    uint8_t active = 0;
    DciSizes sizes{};
    bool present = false, has_periodic = false, fallback = false;
    bool waits_for_msg4 = false;
    int64_t reconfigure_at = 0;  // without has_periodic: brings SR and CSI back
    int64_t activate_at = 0;     // != 0: the other configuration is prepared
    int64_t silent_until = 0;    // not scheduled before
    bool is_open(int64_t slot) const { return present && !waits_for_msg4 && slot >= silent_until; }
  };
  struct Access {  // random access
    enum class State : uint8_t { Free, Msg3, Msg4 } state = State::Free;
    int64_t started = 0;
  };
  struct Rar {
    Rnti tc_rnti;
    int64_t ul_slot;
    RbRange rb;
  };
  struct TbKey {
    HarqOwner owner;
    bool ul;
    uint8_t harq_id;
    friend auto operator<=>(const TbKey& a, const TbKey& b) {
      return std::tuple(a.owner.kind, a.owner.index, a.ul, a.harq_id) <=>
             std::tuple(b.owner.kind, b.owner.index, b.ul, b.harq_id);
    }
  };

  // --- One tick ---
  void take_results();
  void take_crc(const phy::CrcEntry& crc, SlotPoint slot);
  void take_uci(const phy::UciEntry& uci, SlotPoint slot);
  void take_data(const phy::RxDataEntry& data);
  void draw_events();
  // Then no PDSCH for SI-, RA- or P-RNTI: the UE expects data on the REs of the CSI-RS (2.4).
  bool has_csi_rs() const { return !layout_->csi_rs_in(target_).empty(); }
  void schedule_dl(phy::DlSlotRequest& request);
  void schedule_broadcast(phy::DlSlotRequest& request);
  void schedule_access(phy::DlSlotRequest& request);
  bool schedule_pdsch(phy::DlSlotRequest& request, size_t ue);
  void schedule_ul(phy::DlSlotRequest& request);
  bool schedule_pusch(phy::DlSlotRequest& request, size_t ue);
  void check_ul(const phy::UlTtiRequest& request);
  void check_air(int64_t slot);

  // --- Tools ---
  Rnti next_rnti();
  void add_ue(size_t ue, Rnti rnti);
  void remove_ue(size_t ue);
  void reconfigure_ue(size_t ue);
  void activate_config(size_t ue);
  bool schedule_msg4(phy::DlSlotRequest& request, HarqEntity& entity);
  void on_msg3(size_t access);
  void end_access(size_t access);
  void on_msg4(HarqEntity& entity, bool delivered);
  void apply_releases(SlotPoint slot);
  void drop_tbs(const HarqEntity& entity, bool only_ul = false);
  uint64_t new_tb(const HarqEntity& entity, bool ul, uint8_t harq_id);
  void finish_tb(const HarqEntity& entity, bool ul, uint8_t harq_id);
  BufferPtr tb_block(uint64_t serial, uint32_t size);
  std::optional<PdschRbs> draw_rbs(SlotPoint slot, const TimeAlloc& time, uint8_t vrb_context,
                                   bool may_interleave);
  phy::PdschPdu& add_pdsch_pdu(phy::DlSlotRequest& request, Rnti rnti, const PdschRbs& rbs,
                               const TimeAlloc& time, uint8_t additional_dmrs);
  UeModel* model(Rnti rnti);
  template <class Call>
  static auto rt_call(Call call);

  LoadChoice choice_;
  Random random_;
  AlignedVector<std::byte> tb_memory_;
  std::unique_ptr<BufferPool> tb_pool_;
  fakes::FakeRan ran_;
  fakes::FakeL1 l1_;

  std::unique_ptr<CellLayout> layout_;
  std::unique_ptr<Harq> harq_;
  std::unique_ptr<DlGrid> dl_;
  std::unique_ptr<UlGrid> ul_;
  std::unique_ptr<PdcchAllocator> pdcch_;
  std::unique_ptr<PucchAllocator> pucch_;
  FallbackDci css_{};

  std::array<Ue, kMaxUe> ues_{};
  std::array<Access, kMaxRaHarq> accesses_{};
  std::map<Rnti, std::unique_ptr<UeModel>> models_;
  Rnti last_rnti_ = kFirstTcRnti;
  uint64_t last_serial_ = 0;
  // UL TBs that the gNB has heard, and those that it has released without. The UE may still have
  // one of these in its buffer and take the grant after the next for a repetition of it, because
  // the NDI has one bit (2.3). It is a TB as good as another, but it must not come twice.
  std::set<uint64_t> heard_ul_, unheard_ul_;
  std::map<uint64_t, uint32_t> n_dl_tx_;                       // by serial
  std::map<TbKey, uint64_t> tbs_;                              // in HARQ: serial by process
  std::map<int64_t, std::vector<phy::HarqRelease>> releases_;  // by slot of the request
  std::map<int64_t, std::vector<Rar>> rars_;                   // by DL slot
  std::map<int64_t, bool> reported_lost_;                      // DL slots
  std::map<uint32_t, int64_t> granted_in_;                     // DL slot by handle of the PUSCH
  SlotPoint target_{};
  Seen seen_;
};

}  // namespace gstack::ran::test
