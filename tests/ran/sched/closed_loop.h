#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "common/buffer/pool.h"
#include "ran/mac/dci/dci.h"
#include "ran/mac/harq/harq.h"
#include "ran/mac/ra/random_access.h"
#include "ran/mac/sched/broadcast/common_pdsch.h"
#include "ran/mac/sched/grid/cell_layout.h"
#include "ran/mac/sched/grid/dl_grid.h"
#include "ran/mac/sched/grid/ul_grid.h"
#include "ran/mac/sched/pdcch/pdcch_allocator.h"
#include "ran/mac/sched/policy/priority_policy.h"
#include "ran/mac/sched/policy/scheduler.h"
#include "ran/mac/sched/pucch/pucch_allocator.h"
#include "tests/ran/grid/re_auditor.h"

namespace gstack::ran::test {

// --- What a test sets up -------------------------------------------------------------------------

enum class Traffic : uint8_t { None, Full, Periodic };
struct Flow {
  LogicalChannelConfig channel{};
  Traffic dl = Traffic::None, ul = Traffic::None;
  uint32_t packet_bytes = 0, period_slots = 0;  // Periodic
};
Flow signalling(Lcid srb);                                       // no traffic
Flow voice(DrbId drb, uint32_t packet_bytes, bool dl, bool ul);  // 5QI 1, a packet in 20 ms
Flow best_effort(DrbId drb, Traffic dl, Traffic ul, uint8_t five_qi = 9,
                 uint8_t priority_level = 90);

struct UeSetup {
  double dl_snr_db = 25;
  double cqi_bias_db = 0;  // the UE reports the CQI for an SNR that is off by so much
  // SNR in every PRB of the UL with the open loop power, and with all power of the UE in one PRB
  double ul_open_db = 15.4, ul_max_db = 70;
  double fading_db = 0;       // standard deviation of a slow change of both
  double drift_ns_per_s = 0;  // of the UL timing
  uint8_t dl_processes = 16;
  bool dl_qam256 = true;
  uint8_t dl_additional_pos = 1;  // dmrs-AdditionalPosition
  bool ul_qam256 = false;
  bool ul_one_dmrs = false;  // dmrs-AdditionalPosition pos0 instead of pos1
  bool delta_mcs = false;
  uint64_t ambr_dl = 10'000'000'000, ambr_ul = 10'000'000'000;
  std::vector<Flow> flows;
};
struct LoopSetup {
  uint16_t n_rb = 106;
  uint16_t phys_cell_id = 1;
  uint8_t max_cb = 14;
  bool proactive = true;
  uint64_t seed = 1;
  double lost_dl_slots = 0;       // LateRequest, SlotMissed
  double not_processed = 0;       // of PUSCH and PUCCH
  bool pusch_at_deadline = true;  // else some results come earlier
  // Detected in every PRACH occasion, but no random access ever succeeds: either nobody has sent
  // them and no Msg3 comes, or several UEs have sent each, and their Msg3 cannot be decoded in any
  // of its transmissions.
  uint32_t ghost_preambles = 0;
  bool ghosts_collide = false;
  bool connections = false;  // for ClosedLoop::connect(), without ghosts
  std::vector<UeSetup> ues;
};

// --- What it finds -------------------------------------------------------------------------------

struct LinkSeen {
  uint64_t first = 0, first_lost = 0;  // initial transmissions that the receiver looked at
  uint64_t repeats = 0;
  uint64_t bytes = 0;                            // delivered
  std::map<Lcid, std::vector<double>> delay_ms;  // of whole packets
  std::map<Lcid, uint64_t> flow_bytes;
  double bler() const { return static_cast<double>(first_lost) / static_cast<double>(first); }
};
struct UeSeen {
  LinkSeen dl, ul;
  std::array<uint64_t, 4> levels{};  // DCIs by aggregation level 1, 2, 4, 8
  uint64_t missed_dcis = 0;
  uint64_t pusch = 0;  // granted UL slots
  uint64_t rb_dl = 0, rb_ul = 0;
  double worst_offset_ns = 0;
  uint64_t t_a_commands = 0;
};

// The scheduler with the rest of the MAC core, UEs and a channel: DCIs are decoded by the UEs, TBs
// are lost by the SNR and what the UEs answer comes back when L1 would report it. The UEs know the
// standards and nothing of the scheduler; every request goes through ReAuditor.
//
// The error rate of the channel is not that of ran/mac/sched/link: the SNR for an error rate of 0.1
// is Shannon's plus a gap for each modulation, off by up to 0.6 dB from MCS to MCS.
class ClosedLoop {
 public:
  explicit ClosedLoop(const LoopSetup& setup);
  ~ClosedLoop();
  ClosedLoop(const ClosedLoop&) = delete;
  ClosedLoop& operator=(const ClosedLoop&) = delete;

  void run(int64_t n_slots);
  // Forgets what was counted so far.
  void restart_counters();
  double seconds() const { return static_cast<double>(counted_slots_) * 0.5e-3; }
  double dl_mbps(size_t ue) const { return mbps(seen_[ue].dl.bytes); }
  double ul_mbps(size_t ue) const { return mbps(seen_[ue].ul.bytes); }

  const UeSeen& seen(size_t ue) const { return seen_[ue]; }
  const std::vector<std::string>& findings() const { return findings_; }
  ReAuditor& auditor() { return auditor_; }
  Scheduler& scheduler() { return *scheduler_; }
  const CellLayout& layout() const { return *layout_; }
  uint32_t max_cb_in_slot() const { return max_cb_; }
  // PRBs that a tick has kept for the DCIs of grants with no later chance
  size_t most_held_rbs() const { return most_held_rbs_; }
  // Time of every tick from DlGrid::advance() to PucchAllocator::build(), in ns
  std::vector<uint32_t> tick_ns;
  bool measure = false;

  // For tests of single steps
  void set_dl_snr(size_t ue, double snr_db) { ues_[ue].setup.dl_snr_db = snr_db; }
  void add_dl_packet(size_t ue, Lcid lcid, uint32_t bytes);
  void add_ul_packet(size_t ue, Lcid lcid, uint32_t bytes);
  // Of all flows of the UE
  void set_traffic(size_t ue, Traffic dl, Traffic ul);
  void set_fallback(size_t ue, bool fallback_only);
  void release_periodic(size_t ue);  // SR, CSI and SRS are gone (2.6)
  // The UE leaves, and connects again by a random access: the real RandomAccess has the answer of
  // RRC reply_slots after Msg3. The UE applies the RRCSetup 10 ms after Msg4 (TS 38.331 V17.18.0
  // 12), and then has an RRCSetupComplete to send.
  void connect(size_t ue, int64_t reply_slots);
  // The UE has re-established: another C-RNTI, no spCellConfig, only what SIB1 tells. Then the
  // Complete of the RRCReconfiguration that gives it back
  void reestablish(size_t ue);
  void complete_reconfiguration(size_t ue);
  // The timeAlignmentTimer has expired at the gNB (2.10), and at the UE as well or a little later.
  void lose_timing(size_t ue, bool ue_too = true);
  // The timer of the UE has expired and nobody has noticed: its buffers are empty, and it has
  // timing again.
  void empty_buffers(size_t ue) { flush(ues_[ue]); }
  // Msg3 of the UE with the C-RNTI MAC CE has come, after a random access that its MAC has started.
  // Its process 0 has Msg3 now, and it waits for a grant for a new transmission.
  // is_aligned = false: the timeAlignmentTimer of the UE was running when the RAR came, and has
  // expired since. It sends nothing before a Timing Advance Command (TS 38.321 V17.15.0 5.2).
  void return_by_random_access(size_t ue, bool is_aligned = true);
  bool is_aligned(size_t ue) const { return ues_[ue].is_aligned; }
  // Slots from then to the DCI that has ended the random access; -1: none yet
  int64_t slots_to_new_grant(size_t ue) const { return ues_[ue].answered_after; }
  // Grants for repetitions that came before it
  int unhelpful_grants(size_t ue) const { return ues_[ue].unhelpful_grants; }
  // DL TBs whose first DCI at the UE had no code rate, which leaves their size open
  int sizeless_tbs() const { return sizeless_tbs_; }
  // PUSCHs with DCI 0_0 on which L1 has read ACKs for TBs that the UE does not have. The UE sends
  // as many bits as it has received DCIs for (TS 38.213 V17.14.0 9.1.3.2); L1 looks for the number
  // in the request and here reads ACK whenever the two differ.
  int false_acks() const { return false_acks_; }
  const RandomAccessCounters* random_access() const { return ra_ ? &ra_->counters() : nullptr; }
  UeL2Config& config(size_t ue) { return ues_[ue].config; }
  const HarqEntity& harq(size_t ue) { return harq_->ue(UeIndex{static_cast<uint16_t>(ue)}); }
  void drop_dcis(size_t ue, double probability) { ues_[ue].extra_loss = probability; }
  struct Requests {
    std::vector<phy::DlSlotRequest> dl;
    std::vector<phy::UlTtiRequest> ul;
  };
  std::optional<Requests> recorded;  // if set, all requests are added
  // May change what L1 reports; pool_exhausted: an ErrorIndication comes before the CrcEntry.
  std::function<void(size_t ue, phy::CrcEntry& crc, bool& pool_exhausted)> on_crc;
  std::function<void(size_t ue, phy::UciEntry& uci)> on_uci;

 private:
  struct Packet {
    int64_t arrival;
    uint32_t bytes, left;
  };
  struct Queue {
    std::deque<Packet> packets;
    uint64_t bytes = 0;
  };
  struct Part {  // of an SDU in a TB
    Lcid lcid = 0;
    uint32_t bytes = 0;
    int64_t completes = -1;  // arrival of the packet that ends with it
  };
  struct Tb {
    uint32_t size = 0;
    std::vector<Part> parts;
    std::optional<uint8_t> t_a;
    std::optional<UlControl> control;
  };
  struct DlProcess {  // at the UE
    bool ndi = false, decoded = true, known = false;
    bool sizeless = false;  // all its DCIs so far were without a code rate
    double snr = 0;         // sum of all receptions
    uint8_t qam_order = 0;
    double code_rate = 0;
    uint32_t size = 0;
    bool is_msg4 = false;
  };
  struct UlProcess {
    bool ndi = false, full = false;
    Tb tb;
    double snr = 0;  // in the soft buffer of L1
    uint8_t qam_order = 0;
    double code_rate = 0;
    bool unseen = false;     // L1 has not looked at the last PUSCH
    bool delivered = false;  // L1 has decoded the TB
    bool emptied = false;    // since the last TB
  };
  struct Answer {
    uint8_t dai, harq_id;
    bool ack;
    bool is_common;            // for a UE without PUCCH-Config
    uint32_t common_resource;  // then r_PUCCH
  };
  struct Grant {
    Dci01 dci;  // DCI 0_0 as well
    bool fallback;
    int64_t granted_in;
  };
  struct Ue {
    UeSetup setup;
    UeL2Config config{};
    DciSizes sizes{};
    Rnti rnti = 0;
    std::map<Lcid, Queue> dl, ul;
    std::array<Tb, kMaxHarq> dl_tbs;  // in HARQ at the gNB
    std::array<DlProcess, kMaxHarq> dl_harq;
    std::array<UlProcess, kMaxHarq> ul_harq;
    std::map<int64_t, std::vector<Answer>> answers;  // by UL slot
    std::map<int64_t, Grant> grants;                 // by UL slot
    int64_t last_grant_slot = -1, last_pusch_slot = -1, last_ack_slot = -1;
    bool wants_grant = false;
    int64_t last_report = 0, last_phr = -1000;
    int pusch_f = 0, pucch_g = 0;  // accumulated TPC commands
    double fade = 0;
    double offset_ns = 0;
    std::map<int64_t, uint8_t> timing_changes;
    double extra_loss = 0;
    int64_t bare_until = 0;         // DL slot from which it has a spCellConfig
    bool by_random_access = false;  // RandomAccess has its C-RNTI
    bool is_away = false;           // before the RRCSetup, the gNB does not know it
    bool awaits_msg4 = false;
    bool is_aligned = true;                     // its timeAlignmentTimer runs
    int64_t configured_at = 0;                  // slot from which it obeys the RRCSetup
    std::optional<int64_t> awaits_grant_since;  // in a random access
    int64_t answered_after = -1;
    int unhelpful_grants = 0;
  };
  struct Result {
    int64_t ready = 0;  // tick
    int64_t slot = 0;
    std::optional<phy::CrcEntry> crc;
    std::optional<phy::UciEntry> uci;
    Tb tb;  // of a decoded PUSCH
    size_t ue = 0;
    bool first = false;  // an initial transmission that was there
    bool pool_exhausted = false;
  };

  double mbps(uint64_t bytes) const { return static_cast<double>(bytes) * 8e-6 / seconds(); }
  bool chance(double p) { return p > 0 && std::uniform_real_distribution<>(0, 1)(engine_) < p; }
  static constexpr size_t kNobody = SIZE_MAX;
  struct Connection {  // of the one UE that connects
    size_t ue;
    int64_t reply_slots;
    bool preamble_sent = false;
    uint32_t msg3_bytes = 0;  // 0: no grant yet
    std::optional<int64_t> reply_at = std::nullopt;
  };
  class NoMsg4 final : public IMsg4Source {
   public:
    size_t srb1_bytes(UeIndex, SlotPoint) const noexcept override { return 0; }
    void write_srb1(UeIndex, SlotPoint, DlPduWriter&) noexcept override {}
  };

  void complain(int64_t slot, size_t ue, const std::string& text);
  double dl_snr(const Ue& ue) const { return ue.setup.dl_snr_db + ue.fade; }

  void arrive(Ue& ue, int64_t slot);
  static Tb fill(std::map<Lcid, Queue>& queues, const UeL2Config& config, uint32_t size,
                 uint32_t used);
  void deliver(LinkSeen& seen, const Tb& tb, int64_t slot);

  void air(int64_t slot);
  void receive_dl(size_t index, const phy::DlSlotRequest& request, int64_t slot);
  void take_assignment(size_t index, const phy::DlSlotRequest& request, int64_t slot,
                       const Dci11& dci, bool fallback, uint8_t first_cce);
  void take_grant(size_t index, int64_t slot, const Dci01& dci, bool fallback);
  void send_ul(const phy::UlTtiRequest& request, int64_t slot);
  void send_pusch(size_t index, const phy::PuschPdu& pdu, const phy::UlTtiRequest& request,
                  int64_t slot);
  void send_pucch(size_t index, const phy::PucchPdu& pdu, int64_t slot);
  struct AckBits {
    std::vector<bool> bits;
  };
  static AckBits codebook(const std::vector<Answer>& answers, std::optional<uint8_t> ul_dai);
  phy::UciEntry uci_entry(const Ue& ue, uint32_t handle, uint16_t harq_bits, uint16_t sr_bits,
                          uint16_t csi_bits, const std::vector<bool>& acks, bool sr,
                          bool sent) const;
  uint8_t cqi_of(const Ue& ue) const;

  void tick(int64_t tick);
  void take_results(int64_t tick);
  static void flush(Ue& ue);
  void take_msg3(const phy::CrcEntry& entry, const CrcResult& crc, int64_t tick);
  void send_rrc_setup();
  void fill_dl_tbs(const DlTbs& tbs);

  LoopSetup setup_;
  std::mt19937_64 engine_;
  MacConfig mac_{};
  std::unique_ptr<CellLayout> layout_;
  std::unique_ptr<TbsTable> tbs_;
  // Before harq_, which has the TBs of Msg4
  AlignedVector<std::byte> block_memory_;
  std::unique_ptr<BufferPool> blocks_;
  std::unique_ptr<Harq> harq_;
  std::unique_ptr<DlGrid> dl_grid_;
  std::unique_ptr<UlGrid> ul_grid_;
  std::unique_ptr<PdcchAllocator> pdcch_;
  std::unique_ptr<PucchAllocator> pucch_;
  PriorityPolicy policy_;
  std::unique_ptr<Scheduler> scheduler_;
  // Only with ghost_preambles or connections
  std::unique_ptr<CommonPdsch> common_pdsch_;
  std::unique_ptr<RandomAccess> ra_;
  NoMsg4 no_msg4_;
  std::optional<Connection> connection_;
  ReAuditor auditor_;

  std::vector<Ue> ues_;
  std::vector<UeSeen> seen_;
  std::vector<std::string> findings_;
  int sizeless_tbs_ = 0;
  int false_acks_ = 0;
  int64_t tick_ = 0;
  int64_t counted_slots_ = 0;
  std::map<int64_t, std::unique_ptr<phy::DlSlotRequest>> dl_requests_;
  std::map<int64_t, std::unique_ptr<phy::UlTtiRequest>> ul_requests_;
  std::deque<Result> results_;
  std::vector<std::pair<int64_t, int64_t>> lost_;  // tick of the report, DL slot
  uint32_t max_cb_ = 0;
  size_t most_held_rbs_ = 0;
};

}  // namespace gstack::ran::test
