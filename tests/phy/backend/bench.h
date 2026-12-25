#pragma once

// A cell around one L1 back end: the L2, the radio and the clock of docs/phy.md 6.5 in stepped
// mode. It keeps the rules that hold for every back end and every slot (docs/phy.md 6.1, 6.2, 6.4)
// under watch by itself; a test adds what is on the air and looks at the results.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "common/buffer/buffer_ptr.h"
#include "common/buffer/notifier.h"
#include "common/buffer/pool.h"
#include "common/buffer/region.h"
#include "common/rt/thread_plan.h"
#include "common/time/slot_clock.h"
#include "phy/api/l1.h"
#include "tests/phy/backend/signal.h"

namespace gstack::phy::backend {

// Makes the back end under test.
struct L1Factory {
  std::string name;
  std::function<Result<std::unique_ptr<L1>>(const L1Options&)> make;
  uint32_t max_dl_budget_us = 220;  // docs/phy.md 6.4: the upper limit of this back end
};

// An event that L1 has put into one of its rings, with the bytes of the TB.
struct Event {
  enum class Ring : uint8_t { Rx, Ul, Dl } ring;
  int64_t tick;  // the last one before the step that brought it
  PhyIndication indication;
  std::vector<uint8_t> tb;
};

struct SentSlot {
  int64_t tick = 0;
  uint16_t symbols = 0;
  std::vector<cs16> samples;
};

struct ExpectedError {
  int64_t slot = 0;
  MessageId message;
  ErrorCode code;
  PduType pdu_type = PduType::None;
  uint16_t rnti = 0;
  uint32_t pdu = 0;
  std::optional<SlotPoint> undefined_slot = std::nullopt;  // instead of slot
};

struct BenchOptions {
  uint32_t tb_ul_blocks = 64;
  uint32_t rx_packets = 1;      // RxChunks per slot
  uint32_t ticks_per_step = 1;  // several: the messages and samples pile up before step()
  bool keep_rx_data = false;    // like an RLC that does not take the TBs
  std::optional<L1Options> limits = std::nullopt;  // of open(); without: those of the cell
  uint32_t pause_us = 0;                           // between the last message and step()
  bool is_downlink_only = false;                   // no UL messages and no samples
};

// Slots count from SFN 0 of hyperframe 0 without wrapping. Tick k comes when slot k - 1 has been
// received. The messages for slot n are written in tick n - dl_lead_slots - 1.
class Bench {
 public:
  Bench(const L1Factory& factory, const ConfigRequest& cell, const BenchOptions& options = {});
  Bench(const Bench&) = delete;
  Bench& operator=(const Bench&) = delete;
  // Ends the cell if the test has not done so, and checks that nothing is left open.
  ~Bench();

  static L1Options limits_of(const ConfigRequest& cell);

  const ConfigRequest& cell() const noexcept { return cell_; }
  const Carrier& carrier() const noexcept { return carrier_; }
  L1& l1() noexcept { return *l1_; }

  // --- Control ---

  // Sends the request with the next step and waits for the answer.
  ErrorCode control(PhyControlRequest::Type type, const ConfigRequest& config = {});
  // Config, unless the test has sent one, and Start; first_slot is the first DL slot of the cell.
  void start(int64_t first_slot, bool configure = true);
  void stop();

  // --- Messages of L2; every DL and UL slot has one, without a PDU unless the test adds some ---

  DlSlotRequest& dl(int64_t slot);
  UlTtiRequest& ul(int64_t slot);
  // The TB of a PdschPdu; L2 keeps its own right to the block until the end of the test.
  void add_tb(int64_t slot, uint16_t pdu_index, std::span<const uint8_t> bytes);
  // These give the PDU its handle and expect the results of docs/phy.md 6.2 for it.
  uint32_t add(int64_t slot, PuschPdu pdu);
  uint32_t add(int64_t slot, PucchPdu pdu);
  // The MIB of the SsbPdus from the next message on.
  void set_mib(uint32_t mib) { mib_ = mib; }
  // In which tick the message is written; kNever: not at all.
  static constexpr int64_t kNever = INT64_MAX;
  void send_dl_in(int64_t slot, int64_t tick);
  void send_ul_in(int64_t slot, int64_t tick);
  // One more message, behind those of the tick, whatever the state of the cell is. With a TB: one
  // TxTb per pdu_index, all with a right to the same block.
  void send_extra_dl(int64_t tick, const DlSlotRequest& message, std::span<const uint8_t> tb = {},
                     std::span<const uint16_t> pdu_indices = {});

  // --- Air ---

  // Samples of an UL slot, antenna after antenna; the ring holds them in the same order. Without
  // them there is some noise.
  void receive(int64_t slot, std::vector<cs16> samples) { air_[slot].samples = std::move(samples); }
  void lose(int64_t slot, uint32_t samples) { air_[slot].lost = samples; }
  // From the next tick on the clock is this many slots ahead of the samples; it never goes back.
  void run_clock_ahead(int64_t slots) { clock_lead_ = slots; }

  // --- Time ---

  // Runs the ticks up to this one.
  void run_until(int64_t tick);
  // Until the results of an UL slot and all DL slots up to this one are there.
  void run_slot(int64_t slot) { run_until(slot + 1); }
  int64_t next_tick() const noexcept { return next_tick_; }

  // --- Results ---

  // The errors that the test provokes. Late and missing messages are known without this.
  void expect(const ExpectedError& error) { expected_errors_.push_back(error); }
  // May come as well, any number of times.
  void tolerate(const ExpectedError& error) { tolerated_errors_.push_back(error); }

  // They throw if L1 owes the result.
  const CrcEntry& crc(uint32_t handle);
  const UciEntry* uci(uint32_t handle);  // null for a PUSCH without UCI
  // Empty if there was no RxData.
  const std::vector<uint8_t>& tb(uint32_t handle);
  std::vector<RachEntry> rach(int64_t slot) const;
  // Bits of one part of a UciEntry.
  static std::vector<uint8_t> bits(const UciEntry& entry, const UciPart& part);

  const std::map<int64_t, SentSlot>& sent() const noexcept { return sent_; }  // the last ones
  const std::vector<Event>& events() const noexcept { return events_; }

  // Blocks of tb_ul that L1 has a right to. Between two steps these are the HARQ records.
  size_t tb_ul_held() const;
  // Hands the TBs back that keep_rx_data has kept.
  void drop_rx_data();

 private:
  template <class Message>
  struct Planned {
    Message message;
    std::optional<int64_t> tick;  // instead of the usual one
    bool handled = false;
  };
  struct Air {
    std::vector<cs16> samples;
    uint32_t lost = 0;
  };
  struct UciShape {
    UciEntry::Source source;
    uint16_t harq, sr, csi1, csi2;  // bits
    bool is_empty() const noexcept { return harq + sr + csi1 + csi2 == 0; }
  };
  struct PduRecord {
    int64_t slot = 0;
    PduType type = PduType::None;  // Pusch, Pucch
    uint16_t rnti = 0;
    uint8_t harq_id = 0;
    uint32_t tb_size_bytes = 0;
    UciShape shape{};
    int64_t written = kNever;  // tick
    std::optional<CrcEntry> crc;
    std::optional<UciEntry> uci;
    std::vector<uint8_t> tb;
    size_t rx_data = 0;
  };

  int64_t tick_of(int64_t slot) const noexcept { return slot - cell_.dl_lead_slots - 1; }
  size_t slot_samples() const noexcept { return carrier_.slot_samples(); }
  bool has_ssb(int64_t slot) const noexcept;
  UlTtiRequest& open_request(int64_t slot);  // that has not been written yet
  void run_tick(int64_t tick, bool stepping);
  void write_dl(int64_t slot, Planned<DlSlotRequest>& planned);
  void write_extra_dl(int64_t tick);
  void write_ul(int64_t slot, Planned<UlTtiRequest>& planned, int64_t tick);
  void write_messages(int64_t tick);
  SampleTime rx_start(int64_t slot) const noexcept;
  void write_samples(int64_t slot);
  void step(int64_t tick);
  void expect_late_messages();
  void collect(int64_t tick);
  void collect_sent(int64_t tick);
  void check_open_pdus(int64_t tick);
  void finish();
  void take(const Event& event);
  void take_crc(const Event& event, const CrcEntry& entry);
  void take_rx_data(const Event& event, const RxDataEntry& entry);
  void take_uci(const Event& event, const UciEntry& entry);
  void take_error(const Event& event, const ErrorIndication& error);
  PduRecord* find(const Event& event, uint32_t handle, uint16_t rnti);
  void check_dl_blocks() const;

  ConfigRequest cell_;
  Carrier carrier_;
  BenchOptions options_;
  rt::ThreadPlan plan_;
  SlotClock clock_;
  Notifier ran_slot_{0}, radio_tx_{0};
  std::atomic<bool> running_{false};
  MappedRegion rx_memory_, tx_memory_, tb_dl_memory_, tb_ul_memory_;
  std::span<cs16> rx_samples_, tx_samples_;
  std::unique_ptr<BufferPool> tb_dl_, tb_ul_;
  PhyCtlRing phy_ctl_;
  PhyDlRing phy_dl_;
  PhyUlRing phy_ul_;
  IndRxRing ind_rx_;
  IndUlRing ind_ul_;
  IndDlRing ind_dl_;
  RxChunkRing rx_chunk_;
  TxSlotRing tx_slot_;
  std::unique_ptr<L1> l1_;

  bool on_air_ = false;  // between the answers to Start and Stop
  int64_t next_tick_ = 0;
  int64_t next_dl_ = 0;  // first DL slot that has not been sent yet
  int64_t dl_due_ = 0;   // of the last step
  int64_t clock_lead_ = 0;
  uint32_t mib_ = 0;
  SampleTime clock_end_ = 0;
  std::optional<PhyControlRequest::Type> asked_;
  std::optional<ErrorCode> answer_;

  std::map<int64_t, Planned<DlSlotRequest>> dl_;
  std::map<int64_t, Planned<UlTtiRequest>> ul_;
  std::map<int64_t, Air> air_;
  std::vector<cs16> silence_;
  struct SentTb {
    int64_t slot;
    BufferPtr block;
    std::vector<uint8_t> bytes;
    bool is_extra = false;  // slot: the last one that is due in the step of the message
  };
  std::vector<SentTb> tbs_;
  struct ExtraDl {
    int64_t tick = 0;
    DlSlotRequest message;
  };
  std::vector<ExtraDl> extra_dl_;
  struct KeptTb {
    BufferPtr block;
    std::vector<uint8_t> bytes;
  };
  std::vector<KeptTb> kept_;

  std::map<uint32_t, PduRecord> pdus_;
  std::vector<uint32_t> open_;  // handles without all of their results
  uint32_t next_handle_ = 1000;
  std::vector<ExpectedError> expected_errors_, tolerated_errors_;
  std::vector<ExpectedError> late_;  // of the current step
  std::vector<int64_t> received_;    // UL slots of the current step
  int64_t last_wanted_ = -1;         // the newest UL slot whose request L1 has looked for
  std::vector<int64_t> late_slots_;  // whose request was not there one slot ahead
  std::vector<Event> events_;
  std::map<int64_t, SentSlot> sent_;
};

// The thread plan of L1Options in all tests: any thread may run, as a normal one without a CPU of
// its own.
rt::ThreadPlan make_test_plan();

}  // namespace gstack::phy::backend
