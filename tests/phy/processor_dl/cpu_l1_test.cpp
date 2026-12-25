// CpuL1 with its threads (docs/phy.md 6.4, 6.5): opening and closing, and in realtime mode an L2
// that makes mistakes while the cell is configured, started and stopped again and again.
//
// The clock of these cells is in the hands of the test, so the speed of the machine does not
// matter: the time stands still until L1 has done what is due.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "common/metrics/metrics.h"
#include "common/time/monotonic.h"
#include "phy/api/l1.h"
#include "tests/common/rt_guard/require.h"
#include "tests/phy/backend/bench.h"
#include "tests/phy/backend/downlink_cell.h"
#include "tests/phy/backend/messages_from_vectors.h"
#include "tests/phy/processor_dl/rig.h"
#include "tests/vectors/io/vector_file.h"

namespace gstack::phy {
namespace {

using backend::dl_symbols;
using backend::DownlinkCell;
using backend::ul_symbols;
using test::Rig;
using Control = PhyControlRequest::Type;

constexpr int64_t kLead = 3;  // dl_lead_slots + 1

std::unique_ptr<L1> make(const L1Options& options) {
  Result<std::unique_ptr<L1>> l1 = make_l1("cpu", options);
  if (!l1) {
    throw std::runtime_error(l1.error().message);
  }
  return std::move(l1).value();
}

// --- open() and close() -------------------------------------------------------------------------

TEST(CpuL1Options, WrongOnesAreRefused) {
  const Rig rig(DownlinkCell("20mhz").config());
  const L1Options good = rig.options(false);
  EXPECT_TRUE(make_l1("cpu", good));
  const auto expect_refused = [&](const char* what, void (*change)(L1Options&)) {
    L1Options options = good;
    change(options);
    EXPECT_FALSE(make_l1("cpu", options)) << what;
  };
  expect_refused("no plan", [](L1Options& o) { o.threads = nullptr; });
  expect_refused("no carrier", [](L1Options& o) { o.max_carrier_n_rb = 0; });
  expect_refused("beyond 40 MHz", [](L1Options& o) { o.max_carrier_n_rb = 107; });
  expect_refused("no size of an OFDM symbol", [](L1Options& o) { o.max_fft_size = 640; });
  expect_refused("two TX antennas", [](L1Options& o) { o.max_n_tx = 2; });
  expect_refused("no RX antenna", [](L1Options& o) { o.max_n_rx = 0; });
  expect_refused("three RX antennas", [](L1Options& o) { o.max_n_rx = 3; });
}

TEST(CpuL1Open, NeedsItsThreads) {
  Rig rig(DownlinkCell("20mhz").config());
  for (const char* const missing : {"l1-dl", "l1-rx", "l1-ul"}) {
    rt::ThreadPlan plan = backend::make_test_plan();
    plan.fallback.reset();
    std::erase_if(plan.threads, [&](const rt::ThreadSpec& spec) { return spec.name == missing; });
    L1Options options = rig.options(false);
    options.threads = &plan;
    const std::unique_ptr<L1> l1 = make(options);
    const Result<void> opened = l1->open(rig.ports());
    ASSERT_FALSE(opened) << missing;
    EXPECT_EQ(opened.error().code, Errc::not_found);
  }
}

// The last thread that starts is the one with a CPU that no machine has.
TEST(CpuL1Open, EndsWhatHasStartedBeforeAnError) {
  Rig rig(DownlinkCell("20mhz").config());
  rt::ThreadPlan plan = backend::make_test_plan();
  for (rt::ThreadSpec& spec : plan.threads) {
    if (spec.name == "l1-dl") {
      spec.cpus.set(63);
    }
  }
  L1Options options = rig.options(false);
  options.threads = &plan;
  const std::unique_ptr<L1> l1 = make(options);
  EXPECT_FALSE(l1->open(rig.ports()));
  EXPECT_FALSE(l1->open(rig.ports()));  // not "open already"
  l1->close();
}

TEST(CpuL1Open, OnceUntilClose) {
  Rig rig(DownlinkCell("20mhz").config());
  const std::unique_ptr<L1> l1 = make(rig.options(false));
  EXPECT_EQ(l1->dl_budget_us(), 0U);
  l1->close();
  ASSERT_TRUE(l1->open(rig.ports()));
  const Result<void> again = l1->open(rig.ports());
  ASSERT_FALSE(again);
  EXPECT_EQ(again.error().code, Errc::invalid_state);
  l1->close();
  EXPECT_TRUE(l1->open(rig.ports()));
}

// Without a Stop, for example because the process ends after an error.
TEST(CpuL1Close, GivesBackWhatIsInTheRing) {
  Rig rig(DownlinkCell("20mhz").config());
  const std::unique_ptr<L1> l1 = make(rig.options(false));
  ASSERT_TRUE(l1->open(rig.ports()));
  PhyControlRequest request{};
  request.type = Control::Config;
  request.config = rig.cell;
  ASSERT_TRUE(rig.phy_ctl.try_push(request));
  request.type = Control::Start;
  ASSERT_TRUE(rig.phy_ctl.try_push(request));
  l1->step(slot_point(19));  // both are answered in one step
  EXPECT_EQ(rig.take_dl_indications().size(), 2U);
  EXPECT_TRUE(rig.running.load());
  rig.write(rig.message(20));
  rig.write(rig.message(21));
  EXPECT_EQ(rig.blocks_in_use(), 2U);
  l1->close();
  EXPECT_EQ(rig.blocks_in_use(), 0U);
  EXPECT_FALSE(rig.running.load());
}

// --- UL PDUs in stepped mode: Bench wants one result for each of them ---------------------------

TEST(CpuL1Uplink, EveryPduHasItsResult) {
  const vectors::VectorFile pusch = vectors::VectorFile::open("uplink/pusch.vec");
  const vectors::VectorFile with_uci = vectors::VectorFile::open("uplink/pusch_uci.vec");
  const vectors::VectorFile pucch = vectors::VectorFile::open("uplink/pucch.vec");
  const ConfigRequest cell = backend::make_cell({});
  backend::Bench bench(
      {.name = "cpu", .make = [](const L1Options& o) { return make_l1("cpu", o); }}, cell);
  bench.start(0);
  std::vector<uint32_t> handles;
  uint8_t harq = 0;
  for (const int64_t slot : {8, 9, 18}) {
    for (const vectors::Case* const c :
         {&with_uci["alpha/ack11"], &pusch["one_cdm_group_port0"], &pusch["type_a_pos1"]}) {
      PuschPdu pdu = backend::pusch_of(*c);
      pdu.new_data = true;
      pdu.harq_id = harq++;
      handles.push_back(bench.add(slot, pdu));
    }
    for (uint16_t i = 0; i < 6; ++i) {
      bench.add(slot,
                backend::pucch_of(pucch["f0/harq_11_sr1"], cell, static_cast<uint16_t>(36 + i),
                                  static_cast<uint16_t>(50 - i)));
    }
  }
  bench.run_slot(18);
  for (const uint32_t handle : handles) {
    EXPECT_FALSE(bench.crc(handle).tb_ok);
  }
}

// --- Realtime mode ------------------------------------------------------------------------------

// A minute is only for a machine that has something else to do; false means that L1 stands still.
template <class Ready>
bool wait_until(Ready ready) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(60);
  while (!ready()) {
    if (std::chrono::steady_clock::now() > end) {
      return false;
    }
    std::this_thread::yield();
  }
  return true;
}

// radio-tx: reads the samples of every slot, then takes it out of the ring.
class Radio {
 public:
  explicit Radio(Rig& rig) : rig_(rig), thread_([this] { run(); }) {}
  Radio(const Radio&) = delete;
  Radio& operator=(const Radio&) = delete;
  ~Radio() {
    is_ending_.store(true);
    rig_.radio_tx.notify();
    thread_.join();
  }

  size_t count() const noexcept { return count_.load(std::memory_order_acquire); }
  bool wait_for(size_t n) const {
    return wait_until([&] { return count() >= n; });
  }
  // The number of slots when it has taken all that were in the ring before the call.
  size_t settled_count() {
    const uint32_t asked = asked_.fetch_add(1) + 1;
    rig_.radio_tx.notify();
    EXPECT_TRUE(wait_until([&] { return settled_.load() == asked; }));
    return count();
  }
  struct Sent {
    int64_t slot;
    int64_t seen_ns;  // CLOCK_MONOTONIC
    bool has_signal;
  };
  // The first n of them; count() is at least n.
  const Sent& operator[](size_t i) const { return sent_.at(i); }

 private:
  void run() {
    for (;;) {
      const uint32_t seen = rig_.radio_tx.prepare();
      const uint32_t asked = asked_.load();
      TxSlot slot{};
      if (rig_.tx_slot.try_peek(slot)) {
        take(slot);
        static_cast<void>(rig_.tx_slot.try_pop(slot));
      } else if (is_ending_.load()) {
        return;
      } else {
        settled_.store(asked);
        rig_.radio_tx.wait(seen);
      }
    }
  }
  void take(const TxSlot& slot) {
    const size_t length = rig_.slot_samples();
    const auto samples = std::span<const cs16>(rig_.tx_samples)
                             .subspan(slot_index(slot.slot) % Rig::kRingSlots * length, length);
    const bool has_signal = std::ranges::any_of(samples, [](cs16 sample) {
      return sample != cs16{0, 0};
    });
    EXPECT_EQ(has_signal, slot.tx_active_mask != 0);
    const size_t n = count();
    ASSERT_LT(n, sent_.size());
    sent_[n] = {slot_count_at(slot.time, rig_.slot_samples()), monotonic_ns(), has_signal};
    count_.store(n + 1, std::memory_order_release);
  }

  Rig& rig_;
  std::vector<Sent> sent_ = std::vector<Sent>(20'000);  // written once, so it can be read meanwhile
  std::atomic<size_t> count_{0};
  std::atomic<uint32_t> asked_{0}, settled_{0};
  std::atomic<bool> is_ending_{false};
  std::thread thread_;
};

struct Seen {
  int64_t slot;
  MessageId message;
  ErrorCode code;
  friend auto operator<=>(const Seen&, const Seen&) = default;
};
std::ostream& operator<<(std::ostream& out, const Seen& seen) {
  return out << "{slot " << seen.slot << ", message " << static_cast<int>(seen.message) << ", code "
             << static_cast<int>(seen.code) << '}';
}

// ran-slot, the ticks and the clock. Knows what has to come of everything it does.
class Player {
 public:
  explicit Player(uint32_t seed)
      : rig_(DownlinkCell("20mhz").config()),
        l1_(make(rig_.options(true))),
        radio_(rig_),
        random_(seed) {
    if (const Result<void> opened = l1_->open(rig_.ports()); !opened) {
      throw std::runtime_error(opened.error().message);
    }
  }
  ~Player() { l1_->close(); }
  Player(const Player&) = delete;
  Player& operator=(const Player&) = delete;

  ErrorCode control(Control type, const ConfigRequest& config = {}) {
    PhyControlRequest request{};
    request.type = type;
    request.config = config;
    EXPECT_TRUE(rig_.phy_ctl.try_push(request));
    l1_->dl_notifier().notify();
    const bool is_answered = wait_until([&] {
      take_indications();
      return answer_.has_value();
    });
    if (!is_answered || answer_->message != static_cast<MessageId>(type)) {
      ADD_FAILURE() << "no answer to the request";
      return ErrorCode::MsgSlotErr;
    }
    return std::exchange(answer_, std::nullopt)->code;
  }

  // One life of the cell. Everything that L1 does in it is known in advance, but for the messages
  // on their way when Stop comes.
  void run_cell(int64_t ticks) {
    ++tick_;
    set_time();
    first_sent_ = radio_.count();
    expected_slots_.clear();
    expected_errors_.clear();
    errors_.clear();
    errors_settled_ = 0;
    ASSERT_EQ(control(Control::Start), ErrorCode::Ok);
    EXPECT_TRUE(rig_.running.load());
    next_ = passed_ = -1;
    for (int64_t i = 0; i < ticks; ++i) {
      run_tick();
      ASSERT_NO_FATAL_FAILURE(finish_tick());
    }
    if (pick(4) == 0) {
      EXPECT_EQ(control(Control::Start), ErrorCode::InvalidState);
      EXPECT_EQ(control(Control::Config, rig_.cell), ErrorCode::InvalidState);
    }
    const size_t slots_before = expected_slots_.size();
    const size_t errors_before = expected_errors_.size();
    errors_settled_ = 0;  // std::ranges::includes() below wants all of them in order
    run_tick();
    if (held_back_) {
      drop(*std::exchange(held_back_, std::nullopt));
    }
    ASSERT_EQ(control(Control::Stop), ErrorCode::Ok);
    EXPECT_FALSE(rig_.running.load());
    EXPECT_EQ(rig_.blocks_in_use(), 0U);
    take_indications();
    expect_sent(slots_before);
    ASSERT_GE(errors_.size(), errors_before);
    sort_errors_of_tick();
    EXPECT_TRUE(std::ranges::includes(expected_errors_, errors_))
        << testing::PrintToString(errors_) << " out of "
        << testing::PrintToString(expected_errors_);
    EXPECT_TRUE(open_pdus_.empty()) << open_pdus_.size() << " UL PDUs without a result";
    open_pdus_.clear();
    EXPECT_EQ(control(Control::Stop), ErrorCode::InvalidState);
  }

  uint32_t pick(uint32_t n) { return std::uniform_int_distribution<uint32_t>(0, n - 1)(random_); }
  const ConfigRequest& cell() const noexcept { return rig_.cell; }
  uint32_t dl_budget_us() const { return l1_->dl_budget_us(); }

 private:
  void set_time() {
    rig_.set_time(tick_, 200);
    l1_->dl_notifier().notify();
  }

  // --- What L1 has to do with a message, in the order in which it does it
  void expect_error(int64_t slot, MessageId message, ErrorCode code) {
    expected_errors_.push_back({slot, message, code});
  }
  int64_t dl_from(int64_t slot) const {
    while (dl_symbols(rig_.cell.tdd, slot) == 0) {
      ++slot;
    }
    return slot;
  }
  void expect_slot(int64_t slot) {
    expected_slots_.push_back(slot);
    next_ = dl_from(slot + 1);
  }
  // Those before this slot have no message.
  void expect_slots_without_message(int64_t slot) {
    while (next_ >= 0 && next_ < slot) {
      expect_error(next_, MessageId::DlTti, ErrorCode::LateRequest);
      expect_slot(next_);
    }
  }

  void write(const DlSlotRequest& message) {
    rig_.write(message);
    l1_->dl_notifier().notify();
  }

  // The tick of slot tick_, whose messages are for the slot 3 further on.
  void run_tick() {
    ++tick_;
    set_time();
    const int64_t slot = tick_ + kLead;
    // It is 200 us after T(k): T(n) - 370 us is over for n = k + 1, but not for k + 2.
    expect_slots_without_message(tick_ + 2);
    if (ul_symbols(rig_.cell.tdd, tick_ - 1) != 0) {
      lose_samples(tick_ - 1);
    }
    if (dl_symbols(rig_.cell.tdd, slot) != 0) {
      write_dl(slot);
    }
    if (ul_symbols(rig_.cell.tdd, slot) != 0) {
      write_ul(slot);
    }
  }

  void write_dl(int64_t slot) {
    if (held_back_ && passed_ > held_slot_) {  // the slot has been sent without it
      write(*std::exchange(held_back_, std::nullopt));
    }
    DlSlotRequest message = rig_.message(slot);
    // The first message of a cell is a good one: it tells which slot is the first.
    switch (next_ < 0 ? 100 : pick(16)) {
      case 0:  // missing
        drop(message);
        return;
      case 1:  // late
        if (!held_back_) {
          held_back_ = message;
          held_slot_ = slot;
          return;
        }
        break;
      case 2:  // twice
        accept(message, slot);
        write(rig_.message(slot));
        expect_error(slot, MessageId::DlTti, ErrorCode::SfnOutOfSync);
        return;
      case 3:  // the number of an UL slot
        message.dl_tti.slot = slot_point(slot / 10 * 10 + 8);
        write(message);
        expect_error(slot / 10 * 10 + 8, MessageId::DlTti, ErrorCode::SfnOutOfSync);
        return;
      case 4:  // a PDSCH behind the slot's DL symbols or a CORESET that does not exist
        message.dl_tti.pdcch[0].n_symbols = 9;
        accept(message, slot);
        expect_error(slot, MessageId::DlTti,
                     dl_symbols(rig_.cell.tdd, slot) == 0x3FFF ? ErrorCode::InvalidPdu
                                                               : ErrorCode::MsgSlotErr);
        return;
      case 5:
        message.tx_data.slot = slot_point(slot + 1);
        accept(message, slot);
        expect_error(slot, MessageId::TxData, ErrorCode::InvalidSfn);
        return;
      case 6:
        message.tx_data.tbs[0].pdu_index = 9;
        accept(message, slot);
        expect_error(slot, MessageId::TxData, ErrorCode::TxErr);
        return;
      case 7:
        message.ul_dci.slot = slot_point(slot + 1);
        accept(message, slot);
        expect_error(slot, MessageId::UlDci, ErrorCode::InvalidSfn);
        return;
      default:
        break;
    }
    accept(message, slot);
  }
  // A message that is used, at least in parts.
  void accept(const DlSlotRequest& message, int64_t slot) {
    expect_slots_without_message(slot);
    expect_slot(slot);
    write(message);
  }
  static void drop(const DlSlotRequest& message) {
    for (const TxTb& tb : message.tx_data.tbs) {
      BufferPtr::adopt(tb.tb).reset();
    }
  }

  void write_ul(int64_t slot) {
    UlTtiRequest request{};
    request.slot = slot_point(slot);
    request.pusch_due = slot_point(slot + 5);
    for (uint32_t i = 0; i < 3; ++i) {
      PucchPdu pdu{};
      pdu.handle = ++handle_;
      pdu.harq_bits = 1;
      request.pucch.push_back(pdu);
      open_pdus_[pdu.handle] = 1;
      PuschPdu pusch{};
      pusch.handle = ++handle_;
      pusch.uci.harq_bits = static_cast<uint16_t>(i);
      request.pusch.push_back(pusch);
      open_pdus_[pusch.handle] = i == 0 ? 1 : 2;  // Crc, and Uci
    }
    EXPECT_TRUE(wait_until([&] { return rig_.phy_ul.try_push(request); }));
    l1_->ul_notifier().notify();
  }
  // As radio-rx after a gap in the stream.
  void lose_samples(int64_t slot) {
    const uint32_t count = rig_.slot_samples();
    EXPECT_TRUE(wait_until([&] {
      return rig_.rx_chunk.try_push({.slot = slot_point(slot),
                                     .time = slot_start_sample(slot, count) - 300,
                                     .first_sample = 0,
                                     .count = count,
                                     .lost = count});
    }));
    l1_->ul_notifier().notify();
  }

  // --- What it has done

  void take_indications() {
    for (const PhyIndication& indication : rig_.take_dl_indications()) {
      if (indication.type == PhyIndication::Type::Control) {
        EXPECT_FALSE(answer_.has_value());
        answer_ = indication.control;
      } else if (indication.error.message != MessageId::Config) {
        errors_.push_back({tick_ + slot_distance(indication.slot, slot_point(tick_)),
                           indication.error.message, indication.error.code});
      }
    }
    for (PhyIndication indication{}; rig_.ind_ul.try_pop(indication);) {
      if (indication.type == PhyIndication::Type::Crc) {
        close_pdu(indication.crc.handle);
      } else if (indication.type == PhyIndication::Type::Uci) {
        close_pdu(indication.uci.handle);
      }
    }
    for (PhyIndication indication{}; rig_.ind_rx.try_pop(indication);) {
    }
  }
  void close_pdu(uint32_t handle) {
    const auto found = open_pdus_.find(handle);
    ASSERT_NE(found, open_pdus_.end()) << "one result too many for PDU " << handle;
    if (--found->second == 0) {
      open_pdus_.erase(found);
    }
  }

  // The time goes on when L1 has done everything that the tick has brought.
  void finish_tick() {
    ASSERT_TRUE(radio_.wait_for(first_sent_ + expected_slots_.size())) << "L1 stands still";
    EXPECT_TRUE(wait_until([&] {
      take_indications();
      return errors_.size() >= expected_errors_.size();
    }));
    sort_errors_of_tick();
    ASSERT_EQ(errors_, expected_errors_);
    errors_settled_ = errors_.size();
    expect_sent(expected_slots_.size());
    // Nothing else tells that a message was dropped.
    EXPECT_TRUE(wait_until([&] { return rig_.blocks_in_use() == (held_back_ ? 1U : 0U); }));
    passed_ = next_;
  }
  // The deadline of one slot and the message for another one come in the same tick, in either
  // order.
  void sort_errors_of_tick() {
    for (std::vector<Seen>* const list : {&errors_, &expected_errors_}) {
      std::sort(list->begin() + static_cast<ptrdiff_t>(errors_settled_), list->end());
    }
  }
  // The slots of this cell so far: at least the first n of the expected ones and no others.
  void expect_sent(size_t n) {
    const size_t sent = radio_.settled_count() - first_sent_;
    ASSERT_GE(sent, n);
    ASSERT_LE(sent, expected_slots_.size());
    for (size_t i = 0; i < sent; ++i) {
      ASSERT_EQ(radio_[first_sent_ + i].slot, expected_slots_[i]);
    }
  }

  Rig rig_;
  std::unique_ptr<L1> l1_;
  Radio radio_;
  std::mt19937 random_;

  int64_t tick_ = 100;
  int64_t next_ = -1;    // slot that L1 sends next; -1: the first message decides
  int64_t passed_ = -1;  // the same at the end of the last tick
  std::optional<DlSlotRequest> held_back_;
  int64_t held_slot_ = 0;

  size_t first_sent_ = 0;
  std::vector<int64_t> expected_slots_;
  std::vector<Seen> expected_errors_, errors_;
  size_t errors_settled_ = 0;  // at the end of the last tick
  std::optional<ControlResponse> answer_;
  uint32_t handle_ = 0;
  std::map<uint32_t, int> open_pdus_;  // results still to come
};

TEST(CpuL1Realtime, SurvivesAnL2ThatMakesMistakes) {
  for (const uint32_t seed : {1U, 2U, 3U}) {
    SCOPED_TRACE(testing::Message() << "seed " << seed);
    Player player(seed);
    EXPECT_EQ(player.control(Control::Start), ErrorCode::InvalidState);
    ConfigRequest cell = player.cell();
    ASSERT_EQ(player.control(Control::Config, cell), ErrorCode::Ok);
    for (int i = 0; i < 40; ++i) {
      ASSERT_NO_FATAL_FAILURE(player.run_cell(player.pick(30)));
      if (player.pick(4) == 0) {
        ConfigRequest invalid = cell;
        invalid.scs_mu = 0;
        EXPECT_EQ(player.control(Control::Config, invalid), ErrorCode::InvalidConfig);
      }
      if (player.pick(2) == 0) {
        cell.dl_rms_dbfs = cell.dl_rms_dbfs == -14 ? -20 : -14;
        ASSERT_EQ(player.control(Control::Config, cell), ErrorCode::Ok);
      }
    }
  }
}

TEST(CpuL1Realtime, FastConfigStartStop) {
  Player player(4);
  for (int i = 0; i < 200; ++i) {
    ASSERT_EQ(player.control(Control::Config, player.cell()), ErrorCode::Ok);
    ASSERT_NO_FATAL_FAILURE(player.run_cell(0));
  }
  EXPECT_EQ(player.dl_budget_us(), 120U);
}

// What L2 has written before a Stop is sent, because l1-dl looks at the messages first. It has to
// sleep when the two come: between its looks at the two rings, the message may still be dropped
// (docs/phy.md 6.4). So the slots of the test lie an hour ahead of the clock of the machine: l1-dl
// does not wake up for them by itself.
TEST(CpuL1Realtime, SendsTheMessageBeforeAStop) {
  Rig rig(DownlinkCell("20mhz").config());
  const std::unique_ptr<L1> l1 = make(rig.options(true));
  Radio radio(rig);
  ASSERT_TRUE(l1->open(rig.ports()));
  const auto control = [&](Control type) {
    PhyControlRequest request{};
    request.type = type;
    request.config = rig.cell;
    EXPECT_TRUE(rig.phy_ctl.try_push(request));
    l1->dl_notifier().notify();
    return wait_until([&] {
      return std::ranges::any_of(rig.take_dl_indications(), [](const PhyIndication& indication) {
        return indication.type == PhyIndication::Type::Control &&
               indication.control.code == ErrorCode::Ok;
      });
    });
  };
  ASSERT_TRUE(control(Control::Config));
  constexpr int64_t kHourNs = 3'600'000'000'000;
  constexpr int64_t kSlotNs = 500'000;
  const int64_t first = (monotonic_ns() + kHourNs) / kSlotNs / 100 * 100;
  constexpr int kAttempts = 20;
  size_t n_sent = 0;
  for (int i = 0; i < kAttempts; ++i) {
    const int64_t slot = first + 100 * int64_t{i};
    rig.set_time(slot - kLead, 200);
    ASSERT_TRUE(control(Control::Start));
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    rig.write(rig.message(slot));
    ASSERT_TRUE(control(Control::Stop));
    EXPECT_EQ(rig.blocks_in_use(), 0U);
    // All these slots have the same place in tx_samples: L1 would leave the next one out if the
    // radio were not done with this one.
    n_sent = radio.settled_count();
  }
  EXPECT_GT(n_sent, static_cast<size_t>(kAttempts) / 2);
  l1->close();
}

// With the clock of the machine: l1-dl wakes up by itself for every slot, and not too early.
TEST(CpuL1Realtime, GoesOnWithoutL2) {
  Rig rig(DownlinkCell("20mhz").config(), SlotClock::Mode::realtime);
  const std::unique_ptr<L1> l1 = make(rig.options(true));
  Radio radio(rig);
  ASSERT_TRUE(l1->open(rig.ports()));
  const metrics::Counter& dropped = metrics::counter("ind_dl_dropped");
  const uint64_t dropped_before = dropped.value();
  std::vector<int64_t> without_message;
  // L1 wakes ran-slot for its answer.
  const auto request = [&](Control type) {
    PhyControlRequest message{};
    message.type = type;
    message.config = rig.cell;
    EXPECT_TRUE(rig.phy_ctl.try_push(message));
    l1->dl_notifier().notify();
  };
  const auto take_until = [&](auto is_done) {
    return wait_until([&] {
      const uint32_t seen = rig.ran_slot.prepare();
      bool has_answer = false;  // errors may stand behind it
      for (const PhyIndication& indication : rig.take_dl_indications()) {
        if (indication.type == PhyIndication::Type::Control) {
          EXPECT_EQ(indication.control.code, ErrorCode::Ok);
          has_answer = true;
          continue;
        }
        EXPECT_EQ(indication.error.code, ErrorCode::LateRequest);
        without_message.push_back(slot_index(indication.slot));
      }
      if (!has_answer) {
        static_cast<void>(rig.ran_slot.wait_until(seen, monotonic_ns() + 5'000'000));
      }
      return is_done(has_answer);
    });
  };
  const auto is_answered = [](bool has_answer) { return has_answer; };
  request(Control::Config);
  ASSERT_TRUE(take_until(is_answered));
  request(Control::Start);
  ASSERT_TRUE(take_until(is_answered));
  EXPECT_TRUE(take_until([&](bool) { return radio.count() >= 20; }));
  request(Control::Stop);
  ASSERT_TRUE(take_until(is_answered));

  const size_t n = radio.settled_count();
  for (size_t i = 0; i < n; ++i) {
    // T(n) - 370 us, docs/phy.md 6.4.
    EXPECT_GE(radio[i].seen_ns, rig.clock.slot_start_ns(radio[i].slot) - 370'000);
    EXPECT_TRUE(i == 0 || radio[i].slot > radio[i - 1].slot);
  }
  if (dropped.value() != dropped_before) {
    return;  // the test did not run for so long that ind_dl was full
  }
  // Every DL slot has its LateRequest, whether there was still time to send it or not.
  for (size_t i = 0; i < n; ++i) {
    EXPECT_TRUE(std::ranges::binary_search(without_message, radio[i].slot)) << radio[i].slot;
  }
  for (size_t i = 1; i < without_message.size(); ++i) {
    int64_t next = without_message[i - 1] + 1;
    while (dl_symbols(rig.cell.tdd, next) == 0) {
      ++next;
    }
    EXPECT_EQ(without_message[i], next);
  }
}

}  // namespace
}  // namespace gstack::phy
