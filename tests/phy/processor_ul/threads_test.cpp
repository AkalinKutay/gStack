// CpuL1 with all of its threads, LDPC workers included, in realtime mode (docs/phy.md 5.4, 6.4).
// The clock is in the hands of the test and the due ticks are far away, so that the speed of the
// machine does not matter: what is sent has to be decoded, and every PDU has one result, whenever
// the cell is stopped.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include "common/buffer/buffer_ptr.h"
#include "common/exec/worker_pool.h"
#include "phy/api/l1.h"
#include "phy/ldpc/cpu/cpu_decoder.h"
#include "phy/processor/ul_uplink.h"
#include "tests/phy/backend/messages_from_vectors.h"
#include "tests/phy/processor_ul/uplink_rig.h"
#include "tests/phy/pusch/pusch_pdus.h"
#include "tests/phy/pusch/pusch_transmitter.h"

namespace gstack::phy {
namespace {

using test::kCell;
using test::SlotSignal;
using test::UlSurroundings;
using Control = PhyControlRequest::Type;

// A minute is only for a machine that has something else to do.
template <class Ready>
[[nodiscard]] bool wait_until(Ready ready) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(60);
  while (!ready()) {
    if (std::chrono::steady_clock::now() > end) {
      return false;
    }
    std::this_thread::sleep_for(std::chrono::microseconds(20));
  }
  return true;
}

ConfigRequest config() {
  ConfigRequest cell = backend::make_cell({.n_rb = 51, .offset_to_carrier = 5});
  cell.max_ue = 8;
  return cell;
}
// In every UL slot: five small PUSCHs, each a process of its own, and one with 3 code blocks above
// them.
const std::vector<PuschPdu>& pdus() {
  static const std::vector<PuschPdu> all = [] {
    std::vector<PuschPdu> list;
    for (uint16_t i = 0; i < 5; ++i) {
      list.push_back(test::make_pdu({.start_vrb = static_cast<uint16_t>(3 * i),
                                     .n_rb = 3,
                                     .qam_order = 2,
                                     .code_rate_x10240 = 3'080}));
    }
    list.push_back(
        test::make_pdu({.start_vrb = 15, .n_rb = 36, .qam_order = 4, .code_rate_x10240 = 6'580}));
    for (size_t i = 0; i < list.size(); ++i) {
      list[i].rnti = static_cast<uint16_t>(0x4601 + i);
    }
    return list;
  }();
  return all;
}
std::vector<uint8_t> tb_of(const PuschPdu& pdu) {
  std::mt19937_64 random(pdu.tb_size_bytes);
  return test::random_tb(random, pdu);
}
// Handles count on from the given one. The due tick is far away.
UlTtiRequest make_request(int64_t slot, uint32_t& handle) {
  UlTtiRequest request = UlSurroundings::request(slot);
  request.pusch_due = slot_point(slot + 5'000);
  for (PuschPdu pdu : pdus()) {
    pdu.handle = ++handle;
    pdu.harq_id = static_cast<uint8_t>(slot % 16);
    request.pusch.push_back(pdu);
  }
  return request;
}
// slot: of the frame.
std::vector<cs16> samples_of(int64_t slot) {
  SlotSignal signal(config());
  for (const PuschPdu& pdu : pdus()) {
    signal.add(signal.modulate(
        slot, test::transmit(kCell, static_cast<uint8_t>(slot), pdu, tb_of(pdu), {}).grid));
  }
  return signal.receive(25, static_cast<uint64_t>(slot));
}

// L2, the radio and the UEs.
class LiveCell : public UlSurroundings {
 public:
  explicit LiveCell(uint32_t workers)
      : UlSurroundings(config(), {.tb_ul_blocks = 256, .workers = workers}) {
    for (size_t i = 0; i < kSlots.size(); ++i) {
      samples_[i] = samples_of(kSlots[i]);
    }
    Result<std::unique_ptr<L1>> made = make_l1("cpu", options());
    if (!made) {
      throw std::runtime_error(made.error().message);
    }
    l1_ = std::move(made).value();
    if (const Result<void> opened = l1_->open(ports()); !opened) {
      throw std::runtime_error(opened.error().message);
    }
  }

  L1& l1() { return *l1_; }

  ErrorCode control(Control type) {
    PhyControlRequest request{};
    request.type = type;
    request.config = cell();
    EXPECT_TRUE(phy_ctl.try_push(request));
    l1_->dl_notifier().notify();
    std::optional<ControlResponse> answer;
    EXPECT_TRUE(wait_until([&] {
      take();
      for (PhyIndication x{}; ind_dl.try_pop(x);) {
        if (x.type == PhyIndication::Type::Control) {
          answer = x.control;
        }
      }
      return answer.has_value();
    })) << "no answer to the request";
    // docs/phy.md 6.4: once more after the answer.
    take();
    return answer ? answer->code : ErrorCode::MsgSlotErr;
  }

  ErrorCode start() {
    period_ += 20;
    set_time(period_, 0);
    return control(Control::Start);
  }
  // The end of a slot that has begun will not come any more.
  void give_up_slot() {
    set_time(period_ + 10, 300);
    l1_->ul_notifier().notify();
  }

  // A period with two UL slots. packets: of a slot; the last one of the second slot may be missing.
  void run_period(uint32_t packets, bool is_complete = true) {
    period_ += 10;
    set_time(period_ + 6, 200);
    for (const int64_t slot : {period_ + 8, period_ + 9}) {
      ask(slot);
    }
    for (const int64_t slot : {period_ + 8, period_ + 9}) {
      const auto n = static_cast<size_t>(std::ranges::find(kSlots, slot % 20) - kSlots.begin());
      put_samples(slot, samples_.at(n));
      const uint32_t packet = slot_samples() / packets;
      for (uint32_t i = 0; i < packets; ++i) {
        if (!is_complete && slot % 10 == 9 && i + 1 == packets) {
          break;
        }
        set_time(slot, 500 * (i + 1) / packets);
        tell(slot, i * packet, packet);
        l1_->ul_notifier().notify();
      }
    }
  }
  void ask(int64_t slot) {
    const UlTtiRequest request = make_request(slot, handle_);
    for (const PuschPdu& pdu : request.pusch) {
      open_.insert(pdu.handle);
    }
    EXPECT_TRUE(wait_until([&] { return phy_ul.try_push(request); }));
    l1_->ul_notifier().notify();
  }

  void ask_again() { ask(period_ + 8); }  // much too late

  void take() {
    for (PhyIndication x{}; ind_ul.try_pop(x);) {
      if (x.type == PhyIndication::Type::RxData) {
        const BufferPtr tb = BufferPtr::adopt(x.rx_data.tb);
        PuschPdu pdu{};
        pdu.tb_size_bytes = x.rx_data.tb.len;
        const std::vector<uint8_t> sent = tb_of(pdu);
        EXPECT_TRUE(std::equal(tb.bytes().begin(), tb.bytes().end(), sent.begin(), sent.end()));
        ++n_data_;
        continue;
      }
      ASSERT_EQ(x.type, PhyIndication::Type::Crc);
      ASSERT_EQ(open_.erase(x.crc.handle), 1U) << "one result too many";
      if (x.crc.pusch.state == DetState::NotProcessed) {
        ++n_not_processed_;
      } else {
        EXPECT_TRUE(x.crc.tb_ok);
        ++n_right_;
      }
    }
    for (PhyIndication x{}; ind_rx.try_pop(x);) {
    }
    for (TxSlot slot{}; tx_slot.try_pop(slot);) {
    }
  }
  size_t n_open() const { return open_.size(); }
  size_t n_right() const { return n_right_; }
  size_t n_data() const { return n_data_; }
  size_t n_not_processed() const { return n_not_processed_; }
  [[nodiscard]] bool wait_for_results(size_t open = 0) {
    return wait_until([&] {
      take();
      return n_open() <= open;
    });
  }

 private:
  static constexpr std::array<int64_t, 4> kSlots = {8, 9, 18, 19};

  std::array<std::vector<cs16>, 4> samples_;
  std::unique_ptr<L1> l1_;
  int64_t period_ = 100;
  uint32_t handle_ = 0;
  std::set<uint32_t> open_;  // PUSCHs without a Crc
  size_t n_right_ = 0, n_data_ = 0, n_not_processed_ = 0;
};

// Slots in packets, as fast as L1 takes them; stopped at any moment.
TEST(CpuL1UplinkThreads, DecodesUntilItIsStopped) {
  LiveCell cell(3);
  std::mt19937 random(1);
  const auto pick = [&](uint32_t n) {
    return std::uniform_int_distribution<uint32_t>(0, n - 1)(random);
  };
  ASSERT_EQ(cell.control(Control::Config), ErrorCode::Ok);
  for (int life = 0; life < 12; ++life) {
    ASSERT_EQ(cell.start(), ErrorCode::Ok);
    const uint32_t periods = 1 + pick(8);
    const size_t right_before = cell.n_right();
    for (uint32_t i = 0; i < periods; ++i) {
      cell.run_period(1 + 4 * pick(3));
      // Two or three slots overlap in the decoder.
      ASSERT_TRUE(cell.wait_for_results(12));
    }
    const bool is_waited_for = pick(2) == 0;
    if (is_waited_for) {
      ASSERT_TRUE(cell.wait_for_results());
      EXPECT_EQ(cell.n_right() - right_before, size_t{12} * periods);
    }
    if (pick(3) == 0) {
      cell.run_period(5, false);
      cell.give_up_slot();
    }
    ASSERT_EQ(cell.control(Control::Stop), ErrorCode::Ok);
    EXPECT_EQ(cell.n_open(), 0U);
    EXPECT_EQ(cell.used_blocks(), 0U);
    if (pick(3) == 0) {
      ASSERT_EQ(cell.control(Control::Config), ErrorCode::Ok);
    }
  }
  EXPECT_EQ(cell.n_data(), cell.n_right());
  std::printf("%zu TBs right, %zu not processed\n", cell.n_right(), cell.n_not_processed());
  cell.l1().close();
}

// More late requests at once than ul_job holds: l1-rx waits for l1-ul.
TEST(CpuL1UplinkThreads, ClosesManyLateRequests) {
  LiveCell cell(1);
  ASSERT_EQ(cell.control(Control::Config), ErrorCode::Ok);
  ASSERT_EQ(cell.start(), ErrorCode::Ok);
  cell.run_period(1);
  ASSERT_TRUE(cell.wait_for_results());
  for (int i = 0; i < 200; ++i) {
    cell.ask_again();
    if (i % 16 == 0) {
      cell.take();
    }
  }
  ASSERT_TRUE(cell.wait_for_results());
  EXPECT_EQ(cell.n_not_processed(), 200U * 6);
  EXPECT_EQ(cell.n_right(), 12U);
  ASSERT_EQ(cell.control(Control::Stop), ErrorCode::Ok);
  cell.l1().close();
}

// Without a Stop, for example because the process ends after an error: the workers and the blocks
// of tb_ul come back all the same.
TEST(CpuL1UplinkThreads, ClosesWhileTbsAreDecoded) {
  LiveCell cell(2);
  for (int life = 0; life < 2; ++life) {
    ASSERT_EQ(cell.control(Control::Config), ErrorCode::Ok);
    ASSERT_EQ(cell.start(), ErrorCode::Ok);
    cell.run_period(1);
    if (life == 1) {
      break;
    }
    ASSERT_EQ(cell.control(Control::Stop), ErrorCode::Ok);
  }
  cell.l1().close();
  cell.take();
  EXPECT_EQ(cell.used_blocks(), 0U);
}

// The real decoder on two workers, without the time that open() needs to measure its costs.
class QuickBackEnd final : public UlLdpcBackEnd {
 public:
  explicit QuickBackEnd(const SlotClock& clock) {
    std::vector<rt::ThreadSpec> threads(2);
    threads[0].name = "l1-worker/0";
    threads[1].name = "l1-worker/1";
    const std::vector<WorkerSpec> workers(2, {.cpu = 255, .core = CoreClass::P, .khz = 2'100'000});
    pool_ = std::move(WorkerPool::create(workers, threads, clock).value());
    LdpcCosts costs{};
    for (auto& graph : costs.p.cost) {
      graph.fill({.it4 = {.core = 40'000, .per_row = 1'000, .per_edge = 200},
                  .it8 = {.core = 80'000, .per_row = 2'000, .per_edge = 400}});
    }
    decoder_ = std::make_unique<CpuLdpcDecoder>(*pool_, workers, clock, costs);
  }
  LdpcDecoder& decoder() noexcept override { return *decoder_; }
  void set_busy(const UlBusyWindows&) noexcept override {}
  void report() noexcept override {}

 private:
  std::unique_ptr<WorkerPool> pool_;  // outlives the decoder
  std::unique_ptr<CpuLdpcDecoder> decoder_;
};

// The two loops of CpuUplink in threads that the test starts and ends one by one. The cell is on.
class Loops {
 public:
  explicit Loops(UlSurroundings& around)
      : around_(around),
        uplink_(std::move(CpuUplink::open(around.options(), around.ports(), around.rings,
                                          std::make_unique<QuickBackEnd>(around.clock))
                              .value())) {
    start_rx();
    start_ul();
    around_.control(L1Control::Type::Config);
    around_.control(L1Control::Type::Start);
    around_.rings.rx.notify();
    size_t n_answers = 0;
    EXPECT_TRUE(wait_until([&] {
      n_answers += around_.take_answers().size();
      return n_answers == 2;
    }));
  }
  Loops(const Loops&) = delete;
  Loops& operator=(const Loops&) = delete;
  ~Loops() {
    end_rx();
    end_ul();
  }

  void start_rx() {
    rx_ = std::thread([this] { uplink_->run_rx(stop_rx_); });
  }
  void start_ul() {
    ul_ = std::thread([this] { uplink_->run_ul(stop_ul_); });
  }
  void end_rx() { end(rx_, stop_rx_, around_.rings.rx); }
  void end_ul() { end(ul_, stop_ul_, around_.rings.ul); }

 private:
  static void end(std::thread& thread, std::atomic<bool>& stop, Notifier& notifier) {
    if (thread.joinable()) {
      stop.store(true, std::memory_order_release);
      notifier.notify();
      thread.join();
      stop.store(false, std::memory_order_release);
    }
  }

  UlSurroundings& around_;
  std::unique_ptr<CpuUplink> uplink_;
  std::atomic<bool> stop_rx_{false}, stop_ul_{false};
  std::thread rx_, ul_;
};

// ul_job is full and nobody but l1-ul can wake l1-rx: no samples, no requests, no control.
TEST(CpuL1UplinkThreads, MakesRoomForAWaitingIntake) {
  UlSurroundings around(config());
  around.set_time(30, 0);
  Loops loops(around);
  loops.end_ul();
  // 8 in ul_job, one that l1-rx holds, and 8 in phy_ul. All are late.
  constexpr uint32_t kRequests = 17;
  UlTtiRequest request = UlSurroundings::request(28);
  request.pusch.push_back(pdus().front());
  for (uint32_t i = 0; i < kRequests; ++i) {
    request.pusch[0].handle = i;
    ASSERT_TRUE(wait_until([&] { return around.phy_ul.try_push(request); }));
    around.rings.rx.notify();
  }
  // Time to fall asleep. If l1-rx is slower, the test sees less, but does not fail.
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  loops.start_ul();
  uint32_t n_closed = 0;
  EXPECT_TRUE(wait_until([&] {
    for (const PhyIndication& x : around.take_ul()) {
      EXPECT_EQ(x.type, PhyIndication::Type::Crc);
      EXPECT_EQ(x.crc.handle, n_closed);
      ++n_closed;
    }
    return n_closed == kRequests;
  })) << n_closed
      << " requests are closed";
}

// l1-rx does not run for a whole ring of slots: when it comes to the samples of a slot, radio-rx
// writes those of a later one to the same place. The slots have the same scrambling, so without a
// look at the time the TBs of the later slot would be right for the PUSCHs of the first one.
TEST(CpuL1UplinkThreads, LosesTheSlotsForWhichItIsTooLate) {
  const std::vector<cs16> samples = samples_of(8);
  UlSurroundings around(config());
  around.set_time(20, 0);
  Loops loops(around);
  uint32_t handle = 0;
  for (int64_t slot = 28; slot < 28 + 10 * 40; slot += 40) {
    loops.end_rx();
    around.set_time(slot - 2, 0);
    const uint32_t first = handle;
    around.write(make_request(slot, handle));
    around.put_samples(slot, samples);
    around.tell_slot(slot);
    const uint32_t first_of_later = handle;
    around.set_time(slot + UlSurroundings::kRingSlots, 100);
    around.write(make_request(slot + UlSurroundings::kRingSlots, handle));
    loops.start_rx();
    around.put_samples(slot + UlSurroundings::kRingSlots, samples);
    around.tell_slot(slot + UlSurroundings::kRingSlots);
    around.rings.rx.notify();
    std::set<uint32_t> lost;
    std::set<uint32_t> right;
    ASSERT_TRUE(wait_until([&] {
      for (const PhyIndication& x : around.take_ul()) {
        if (x.type == PhyIndication::Type::RxData) {
          BufferPtr::adopt(x.rx_data.tb).reset();
        } else if (x.crc.pusch.state == DetState::NotProcessed) {
          EXPECT_TRUE(lost.insert(x.crc.handle).second);
        } else {
          EXPECT_TRUE(x.crc.tb_ok);
          EXPECT_TRUE(right.insert(x.crc.handle).second);
        }
      }
      return lost.size() + right.size() == handle - first;
    }));
    ASSERT_EQ(lost.size(), pdus().size());
    EXPECT_EQ(*lost.begin(), first + 1);
    EXPECT_EQ(*lost.rbegin(), first_of_later);
    ASSERT_EQ(right.size(), pdus().size());
    EXPECT_EQ(*right.begin(), first_of_later + 1);
    static_cast<void>(around.take_rx());
  }
}

// The threads end in the order of L1::close() at any moment, without a Stop: l1-ul leaves no job
// behind, and the workers end with the object while the last of them may still be in l1-ul's
// executor.
TEST(CpuL1UplinkThreads, OpensAndClosesAgainAndAgain) {
  std::mt19937 random(5);
  const std::vector<cs16> samples = samples_of(8);
  for (int life = 0; life < 60; ++life) {
    UlSurroundings around(config());
    std::unique_ptr<CpuUplink> uplink =
        std::move(CpuUplink::open(around.options(), around.ports(), around.rings,
                                  std::make_unique<QuickBackEnd>(around.clock))
                      .value());
    std::atomic<bool> stop_rx{false};
    std::atomic<bool> stop_ul{false};
    std::thread ul([&] { uplink->run_ul(stop_ul); });
    std::thread rx([&] { uplink->run_rx(stop_rx); });
    around.set_time(26, 0);
    around.control(L1Control::Type::Config);
    around.control(L1Control::Type::Start);
    around.rings.rx.notify();
    size_t n_answers = 0;
    EXPECT_TRUE(wait_until([&] {
      n_answers += around.take_answers().size();
      return n_answers == 2;
    }));
    uint32_t handle = 0;
    around.write(make_request(28, handle));
    around.put_samples(28, samples);
    around.tell_slot(28);
    around.rings.rx.notify();
    // From before the first sample is looked at until the last TB is right.
    std::this_thread::sleep_for(
        std::chrono::microseconds(std::uniform_int_distribution<int>(0, 3'000)(random)));
    stop_rx.store(true, std::memory_order_release);
    around.rings.rx.notify();
    rx.join();
    stop_ul.store(true, std::memory_order_release);
    around.rings.ul.notify();
    ul.join();
    uplink.reset();
    for (const PhyIndication& x : around.take_ul()) {
      if (x.type == PhyIndication::Type::RxData) {
        BufferPtr::adopt(x.rx_data.tb).reset();
      }
    }
    ASSERT_EQ(around.used_blocks(), 0U) << "life " << life;
  }
}

}  // namespace
}  // namespace gstack::phy
