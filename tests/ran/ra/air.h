#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include "ran/mac/ra/random_access.h"
#include "ran/mac/sched/broadcast/broadcast.h"
#include "tests/ran/broadcast/cell.h"

// Random access over the air for tests: UEs that follow the text of TS 38.321 V17.15.0 5.1 and
// TS 38.213 V17.14.0 8, and a cell with the code under test, L1 and ran-cp around it.
namespace gstack::ran::test {

using Bytes = std::vector<uint8_t>;
constexpr int64_t count_of(SlotPoint slot) { return slot_index(slot); }

struct PuschSent {
  Rnti rnti;
  int first_rb, n_rb;
  uint8_t rv, mcs;
  Bytes tb;
  int64_t granted_in;  // slot of the DCI or RAR
};
struct AckSent {
  Rnti rnti;
  int first_prb, second_prb;  // of the two hops
  int cyclic_shift;           // m_0 + m_cs, TS 38.213 V17.14.0 9.2.3, 9.2.5
  int first_symbol;
  bool is_own;  // on a resource of its PUCCH-Config
};
struct PeriodicSent {  // SR or CSI report, or both, without HARQ-ACK
  Rnti rnti;
  bool sr;
  const PucchResource* resource;
};

class RaUe {
 public:
  enum class State : uint8_t { Idle, Preamble, Rar, Msg3, Contention, Connected, GivenUp };
  struct Options {
    std::optional<Rnti> c_rnti{};  // Msg3 has the C-RNTI MAC CE; else the CCCH SDU
    bool follows_orders = false;   // starts random access when a PDCCH order comes
    std::array<uint8_t, 6> ccch{};
    std::optional<uint8_t> preamble{};  // for the first attempt; else random
    int max_attempts = 10;              // preambleTransMax
    uint16_t delay_ta = 5;              // what the PRACH receiver measures
    // A repetition whose grant has not the size of the TB in the buffer is not sent. The standard
    // does not say what happens then; without this the UE sends the TB that it has.
    bool drops_wrong_size = false;
    // What the RRCSetup in Msg4 configures, and how many slots after it the UE has applied that. It
    // has RRCSetupComplete to send then and asks for a grant.
    const UeL2Config* config = nullptr;
    int setup_slots = 20;
  };

  RaUe(const CellConfig& cell, Options options, uint32_t seed);

  // Random access is triggered: by MAC or RRC itself, or by a PDCCH order.
  void start(int64_t slot, bool by_order = false);
  // Its timeAlignmentTimer has expired: all HARQ buffers are empty, and until the next RAR it sends
  // nothing but preambles (TS 38.321 V17.15.0 5.2).
  void lose_timing();

  // --- The slot on the air
  std::optional<uint8_t> preamble(int64_t slot);
  void on_dl(int64_t slot, const phy::DlSlotRequest& request);
  std::optional<PuschSent> pusch(int64_t slot);
  std::optional<AckSent> ack(int64_t slot);
  std::optional<PeriodicSent> periodic(int64_t slot);
  void end_slot(int64_t slot);  // the timers

  std::function<bool()> misses_dl;    // DCI or PDSCH not received
  std::function<bool()> misses_msg4;  // the PDSCH only

  State state() const { return state_; }
  bool connected() const { return state_ == State::Connected; }
  Rnti c_rnti() const { return c_rnti_; }
  int attempts() const { return attempts_; }
  int n_rars() const { return n_rars_; }
  uint16_t delay_ta() const { return options_.delay_ta; }
  const Bytes& rrc() const { return rrc_; }  // message of Msg4
  // Slots of the last attempt, -1: none
  struct Times {
    int64_t msg1 = -1, rar = -1, msg3 = -1, resolved = -1, ack = -1, ul_grant = -1;
    int64_t first_sr = -1;
  };
  const Times& times() const { return times_; }
  // Every PDCCH for the C-RNTI, also when random access is over
  std::vector<int64_t> c_rnti_pdcchs;
  std::optional<int> backoff_ms;  // PREAMBLE_BACKOFF
  std::vector<uint32_t>
      delivered;  // numbers of the DL TBs that MAC has handed on, see Cell::downlink

 private:
  struct Grant {
    int first_rb = 0, n_rb = 0;
    uint8_t rv = 0, mcs = 0;
    Rnti rnti = 0;
    int64_t granted_in = 0;
    Bytes tb;  // of the HARQ process when the grant came
  };
  struct UlProcess {
    std::optional<bool> ndi;  // of the last grant for the C-RNTI
    Bytes buffer;
  };
  void read_rar(int64_t slot, const Bytes& tb);
  void read_msg4(int64_t slot, const Dci10& dci, const phy::DciPdu& pdcch, const Bytes& tb);
  void on_c_rnti(int64_t slot, const phy::DlSlotRequest& request);
  void next_attempt(int64_t slot);
  Bytes msg3() const;
  bool take_grant(int64_t slot, const Dci00& dci);
  void read_data(const Dci10& dci, const Bytes& tb);
  void plan_ack(int64_t slot, const Dci10& dci, const phy::DciPdu& pdcch, Rnti rnti);

  const CellConfig& cell_;
  FallbackDci dci_;
  Options options_;
  std::mt19937 random_;
  State state_ = State::Idle;
  int attempts_ = 0, n_rars_ = 0;
  int64_t not_before_ = 0;  // of the next preamble
  uint8_t preamble_ = 0;
  Rnti tc_rnti_ = 0, c_rnti_ = 0;
  std::map<int64_t, Grant> grants_;
  std::map<int64_t, AckSent> acks_;
  int64_t contention_end_ = 0;  // the timer has expired at the start of this slot
  bool msg4_decoded_ = false;
  bool by_order_ = false;
  std::array<UlProcess, 16> ul_;
  struct DlProcess {
    std::optional<bool> ndi;  // of the last DCI received
    bool decoded = false;     // the TB with this NDI
  };
  std::array<DlProcess, 16> dl_;
  bool has_timing_ = true;
  int64_t configured_from_ = INT64_MAX;  // slot
  bool wants_to_send_ = false;           // RRCSetupComplete
  int64_t last_pucch_ = -1, last_pusch_ = -1;
  uint32_t n_pdus_ = 0;
  Bytes rrc_;
  Times times_;
};

class Cell : public IMsg4Source {
 public:
  explicit Cell(int bandwidth_mhz);
  ~Cell() override;

  void open(uint8_t backoff_index = 0xFF);  // SetAdmission
  RaUe& add(RaUe::Options options);
  // Until the slot is over; the first one is at `now`.
  void run_to(int64_t slot);
  // Until the predicate holds, at most n slots; whether it does
  bool run_until(const std::function<bool()>& done, int n);

  // A UE that is connected, without its random access; its C-RNTI
  UeIndex connect(Rnti c_rnti);
  UeIndex index_of(Rnti c_rnti) const;

  // --- L1 and the channel
  // Tick after the PUSCH slot that has its result; at most 5 (pusch_due)
  std::function<int(int64_t)> pusch_ticks = [](int64_t) { return 2; };
  // One that is there is not decoded.
  std::function<bool(const phy::PuschPdu&, int64_t)> pusch_fails;
  std::function<bool(const phy::PuschPdu&, int64_t)> pusch_skipped;  // L1 does not look at it
  // Those with a HARQ-ACK
  std::function<bool(const phy::PucchPdu&, int64_t)> pucch_lost;
  std::function<bool(const phy::PucchPdu&, int64_t)> pucch_inverted;  // the ACK reads as NACK
  std::function<bool(int64_t)> dl_lost;  // SlotMissed: the UEs hear nothing
  bool capture = false;                  // of two UEs on the same RBs the first one is decoded
  std::vector<std::pair<int64_t, phy::RachEntry>> false_preambles;  // slot, entry

  // --- ran-cp. The default answers with an RRCSetup of 150 bytes after 2 ticks.
  enum class Reply : uint8_t { Setup, Reject, Nothing };
  std::function<Reply(Rnti, const Bytes&)> on_ccch = [](Rnti, const Bytes&) {
    return Reply::Setup;
  };
  int reply_ticks = 2;
  size_t setup_bytes = 150;
  // Of all UEs that come. nullptr: PUCCH index = UE index, without SR, CSI and SRS
  const UeL2Config* ue_config = nullptr;
  // In the tick, where ran-slot takes its commands
  std::vector<std::pair<int64_t, std::function<void()>>> commands;  // slot on the air, command
  void remove(UeIndex ue);
  void stop_cell();
  void start_cell() { stopped_ = false; }
  std::map<UeIndex, Bytes> srb1;  // waits in RLC

  // --- What happened, by slot on the air
  struct Event {
    int64_t slot;
    std::string what;  // UlCcch, ContentionResolved, RadioLinkFailure, RadioLinkRecovered, ...
    Rnti rnti;
  };
  std::vector<Event> events;
  size_t n_events(const std::string& what) const;
  struct Pdcch {
    int64_t slot;
    Rnti rnti;
    bool ul, order;
    uint8_t aggregation_level;
  };
  std::vector<Pdcch> pdcchs;
  std::vector<int64_t> orders(Rnti rnti) const;
  std::vector<std::pair<int64_t, phy::PuschPdu>> puschs;
  struct RarSent {
    int64_t slot = 0;
    std::optional<int> backoff_ms;
    size_t n_rars = 0;
  };
  std::vector<RarSent> rar_pdus;
  // PDCCH orders that were scheduled while the gNB waited for a Msg3: from the tick with the
  // RachEntry to that with the last result (2.10)
  size_t orders_during_ra() const;

  // Received TBs that are not the ones that L1 decodes: another size, or a repetition with another
  // content than the transmissions before. Slot of the grant, HARQ process
  std::vector<std::pair<int64_t, int>> wrong_tbs;
  std::vector<std::pair<int64_t, phy::HarqRelease>> releases;
  // TBs of connected UEs: tick, HARQ process
  std::vector<std::pair<int64_t, int>> received;

  // --- What the scheduler does
  std::vector<UeIndex> uplink;  // UEs with UL data all the time: DCI 0_0, repetitions first
  // UEs with DL data: DCI 1_0, repetitions first, one HARQ-ACK in a UL slot. Every TB has a number,
  // from dl_sent on.
  std::vector<UeIndex> downlink;
  bool dl_is_new = true;  // false: only repetitions
  uint32_t dl_sent = 0;
  // PRBs for the DCIs of the last UL grants, between broadcast and random access; and what follows
  std::function<RbMask(SlotPoint)> hold_places;
  std::function<void(SlotPoint)> grant_held;

  int64_t now = int64_t{20} * 100;  // slot on the air next
  uint32_t listening = 0xFFFFFFFF;
  std::function<void(SlotPoint)> occupy;  // what is in the slot before random access is scheduled
  std::unique_ptr<CellConfig> config;
  Pool cp{2304, 64};
  Scheduler sched;
  Broadcast broadcast;
  RandomAccess ra;
  std::vector<std::unique_ptr<RaUe>> ues;

  size_t srb1_bytes(UeIndex ue, SlotPoint) const noexcept override;
  void write_srb1(UeIndex ue, SlotPoint, DlPduWriter& writer) noexcept override;

 private:
  struct Air {
    phy::DlSlotRequest dl{};
    std::optional<phy::UlTtiRequest> ul;
  };
  struct Result {
    int64_t tick;
    phy::PhyIndication indication;
    Bytes tb;  // RxData
  };

  void step();
  void take_results();
  void take_msg3(const RxDataResult& result, const Bytes& tb);
  void schedule(int64_t slot);
  void grant(SlotPoint slot, phy::DlSlotRequest& request);
  void send_data(SlotPoint slot, phy::DlSlotRequest& request);
  void transmit(int64_t slot, Air& air);
  void receive(int64_t slot, const phy::UlTtiRequest& request);
  void receive_pusch(int64_t slot, const phy::UlTtiRequest& request);
  void receive_pucch(int64_t slot, const phy::UlTtiRequest& request);
  void event(const std::string& what, Rnti rnti) { events.push_back({now, what, rnti}); }

  std::map<int64_t, std::unique_ptr<Air>> air_;
  std::vector<Result> results_;
  std::map<UeIndex, Rnti> connected_;
  std::map<UeIndex, UeL2Config> configs_;
  std::map<UeIndex, SlotPoint> last_ack_;  // of data
  std::vector<UeIndex> wait_for_grant_;    // Msg3::answered; the business of the scheduler
  struct Access {
    int64_t rach_tick;
    uint8_t preamble;
    Rnti tc_rnti;         // 0: no RAR yet
    int64_t last_result;  // tick
    int n_results;
    bool heard, decoded;
  };
  std::vector<Access> accesses_;
  std::map<std::pair<Rnti, int>, Bytes> soft_;  // what L1 has of a TB, by HARQ process
  bool stopped_ = false;
};

}  // namespace gstack::ran::test
