#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "common/buffer/spsc_ring.h"
#include "ran/api/interfaces.h"
#include "ran/api/rings.h"
#include "ran/pdcp/pdcp.h"
#include "tests/ran/fakes/fake_ran.h"
#include "tests/ran/up/support.h"

// What is around ran-up, for tests with the real PDCP: ran-cp, ran-slot with the UEs behind it, and
// the UPF. Each of the three belongs to one thread and talks to the others through rings only, so
// they run in one thread, in any order, as well as in three.
//
// ran-cp and ran-slot follow the tables of ran-protocols.md 9.5. The UEs run the PDCP of the other
// side of the link with the keys of their epoch: an SDU under a wrong key fails its integrity check
// and stops the test. All SDUs carry a number, so that loss and duplicates show.
namespace gstack::ran::test {

// The bearers of the test. The DRB identity decides what kind it is.
struct Kind {
  bool rlc_am, integrity, status_report;
};
Kind kind_of(DrbId drb);
UpCommand sim_drb(UeKey ue, PduSessionId session, DrbId drb, Qfi qfi, bool default_drb,
                  uint16_t epoch);
SecurityConfig sim_keys(UeKey ue, uint16_t epoch, bool integrity);

// An SDU: who sent it, its number, and as many octets as the number says.
Bytes numbered(uint32_t flow, uint32_t number);
std::pair<uint32_t, uint32_t> read_number(std::span<const uint8_t> sdu);  // checks the rest
uint32_t dl_flow(UeKey ue, Qfi qfi);

// --- Between the threads
// ---------------------------------------------------------------------------

struct SlotCommand {
  enum class Type : uint8_t { AddDrb, Quiesce, Resume, RemoveDrb, RemoveUe } type;
  UeKey ue;
  DrbId drb;  // 0: all, in Quiesce and Resume
  Qfi qfi;
  uint16_t epoch;
  bool on_arrival;
  PdcpConfig pdcp;
};
struct SlotEvent {  // the barrier in ul_srb: the UE has changed over
  UeKey ue;
  uint16_t epoch;
};
struct FlowCommand {  // to the UPF
  UeKey ue;
  PduSessionId session;
  Qfi qfi;
  bool on;
};
struct SimRings {
  SpscRing<SlotCommand, 1024> slot_cmd;
  SpscRing<SlotEvent, 1024> slot_evt;
  SpscRing<FlowCommand, 1024> flow_cmd;
};

uint64_t message_id(const RlcRxSdu& sdu);
uint64_t message_id(const RlcStatus& status);

// Hears of everything that ran-slot and ran-cp write and of what PDCP gets, in tests with one
// thread. See Auditor.
class Witness {
 public:
  virtual ~Witness() = default;
  virtual void commanded(const UpCommand& command) = 0;
  // id tells the messages of a bearer apart.
  virtual void written(const BearerId& bearer, bool ul, bool barrier, uint64_t id) = 0;
  virtual void applied(const UpEvent& event) = 0;
};

// --- ran-cp
// ----------------------------------------------------------------------------------------

struct SimEvents {  // how often each of them is tried, relative to the others
  uint32_t add_ue = 4, remove_ue = 1, add_drb = 6, remove_drb = 4, replace_drb = 2;
  uint32_t reestablish = 6, refresh = 6, modify_session = 1;
  // AM. RLC loses nothing, so with infinity nothing is ever given up, however slow the machine.
  uint16_t t_reordering_ms = 80;
};

class SimCp {
 public:
  SimCp(fakes::Rings& rings, SimRings& sim, FdNotifier& ran_up, uint32_t seed, size_t ues,
        const SimEvents& events, Witness* witness = nullptr);

  // Reads the events, finishes procedures and, with `more`, may begin one.
  void step(bool more);
  // No procedure runs, and ran-up has applied every key.
  bool idle() const;

  std::map<std::string, size_t> count;  // of what happened

 private:
  struct Drb {
    PduSessionId session = 0;
    Qfi qfi = 0;
    bool default_drb = false;
    std::optional<DrbId> replaces;
    int complete_in = 0;  // steps until the UE has answered; 0: done
    bool removing = false;
    std::vector<uint16_t> waiting;  // ReestablishDrb without Applied
  };
  struct Ue {
    UeKey key = kNoUe;
    uint16_t epoch = 0;
    std::map<DrbId, Drb> drbs{};
    std::set<DrbId> used{};  // under this key
    std::set<PduSessionId> sessions{};
    std::optional<uint16_t> refresh{};  // waits for the UE
    int resume_in = 0;                  // after a re-establishment
  };

  void write(UpCommand command);
  void write(const SlotCommand& command);
  void flow(const Ue& ue, const Drb& drb, bool on);
  void read_events();
  void progress(Ue& ue);
  void begin(size_t index);
  void add_ue(size_t index);
  void remove_ue(Ue& ue);
  void add_drb(Ue& ue, DrbId id, PduSessionId session, Qfi qfi, bool default_drb,
               std::optional<DrbId> replaces);
  void remove_drb(Ue& ue, DrbId id);
  void change_keys(Ue& ue, bool on_arrival);
  // Of the kind of another one, if there is one to be like
  static std::optional<DrbId> unused_id(const Ue& ue, std::optional<DrbId> like = std::nullopt);
  uint32_t below(uint32_t n) { return static_cast<uint32_t>(random_() % n); }

  fakes::Rings& rings_;
  SimRings& sim_;
  FdNotifier& ran_up_;
  std::mt19937 random_;
  const SimEvents events_;
  Witness* const witness_;
  std::vector<Ue> ues_;
  std::vector<uint16_t> generations_;
  uint32_t seq_ = 0;
};

// --- ran-slot and the UEs
// ----------------------------------------------------------------------------

class SimSlot {
 public:
  struct Options {
    size_t dl_sdus = 12;  // of a bearer in a slot
    size_t ul_sdus = 6;
    size_t ul_new = 3;  // SDUs that the UE makes for a bearer in a slot
  };
  SimSlot(fakes::Rings& rings, SimRings& sim, FdNotifier& ran_up, uint32_t seed,
          const Options& options, Witness* witness = nullptr);
  ~SimSlot();
  SimSlot(const SimSlot&) = delete;
  SimSlot& operator=(const SimSlot&) = delete;

  // One slot. data: the UEs make new SDUs; order: some SDUs overtake others.
  void step(uint64_t now_us, bool data);
  // Nothing is on its way in either direction, as far as this thread knows.
  bool idle() const;

  struct Record {  // of one DRB from AddDrb to RemoveDrb
    UeKey ue;
    DrbId drb;
    Qfi qfi;
    bool rlc_am;
    bool open;
    std::map<uint32_t, std::vector<uint32_t>> dl;  // numbers that the UE got, by flow
    uint32_t ul_flow;
    uint32_t ul_sent;  // SDUs of the UE
  };
  const std::vector<std::unique_ptr<Record>>& records() const { return records_; }
  size_t retried() const { return retried_; }  // messages that found their ring full

 private:
  struct Bearer final : public IDrbSink {
    void on_drb_sdu(const BearerId& bearer, uint32_t count, BufferPtr sdu) noexcept override;
    void on_drb_integrity_failure(const BearerId& bearer, uint32_t count) noexcept override;
    void on_count_threshold(const BearerId& bearer, uint32_t count) noexcept override;

    struct Item {
      BufferPtr sdu;
      uint32_t sn;
      bool received;
    };
    Record* record = nullptr;
    UeKey ue{};
    DrbId drb = 0;
    uint16_t epoch = 0;
    bool rlc_am = false;
    bool dl_open = false;
    bool ue_ready = false;  // the UE has set it up
    bool ul_barrier_due = false, status_barrier_due = false;
    std::deque<Item> dl, ul;            // not confirmed yet
    std::optional<uint32_t> delivered;  // not reported yet
    uint32_t reported_fill = 0;
    size_t ul_queued = 0;  // SDUs without SN in the PDCP of the UE
    uint32_t next_ul_sn = 0;
    uint32_t ul_lost = 0;  // in a row
    DrbPdcp pdcp{};        // of the UE
  };
  struct Ue {
    UeKey key = kNoUe;
    std::map<DrbId, std::unique_ptr<Bearer>> bearers;
    std::optional<uint16_t> refresh;  // waits for Msg3
  };

  void take_commands();
  void apply(const SlotCommand& command);
  Bearer* find(const BearerId& bearer);
  void change_over(Ue& ue, uint16_t epoch, bool dl_open);
  void write_barriers(Bearer& bearer);
  void take_dl_sdus();
  void send_dl(Bearer& bearer);
  void report(Bearer& bearer);
  void run_ue(Bearer& bearer, uint64_t now_us, bool data);
  void send_ul(Bearer& bearer);
  bool push(const RlcStatus& status);
  bool push_ul(const Bearer& bearer, std::span<const uint8_t> pdu);
  uint32_t below(uint32_t n) { return static_cast<uint32_t>(random_() % n); }

  fakes::Rings& rings_;
  SimRings& sim_;
  FdNotifier& ran_up_;
  std::mt19937 random_;
  const Options options_;
  Witness* const witness_;
  Pool tb_{16384, 768};
  Pool ue_packets_{2304, 16'384}, ue_large_{9344, 1536};
  std::unique_ptr<DlSduRing> ue_out_ = std::make_unique<DlSduRing>();
  std::unique_ptr<IDrbPdcpFactory> ue_pdcp_;
  std::map<UeIndex, Ue> ues_;
  std::vector<std::unique_ptr<Record>> records_;
  BufferPtr block_;  // a transport block with several SDUs
  uint32_t block_used_ = 0;
  size_t retried_ = 0;
  bool wrote_ = false;
};

// --- UPF
// ---------------------------------------------------------------------------------------------

// Numbers the SDUs of its flows. Whoever owns it brings them to N3.
class SimUpf {
 public:
  struct Flow {
    UeKey ue;
    PduSessionId session;
    Qfi qfi;
    bool on;
    uint32_t next;  // number
  };
  explicit SimUpf(SimRings& sim) : sim_(sim) {}

  void take_commands();
  std::map<uint32_t, Flow>& flows() { return flows_; }  // by dl_flow()

  void receive(std::span<const uint8_t> sdu);    // from N3
  std::map<uint32_t, std::vector<uint32_t>> ul;  // the numbers, by flow

 private:
  SimRings& sim_;
  std::map<uint32_t, Flow> flows_;
};

}  // namespace gstack::ran::test
