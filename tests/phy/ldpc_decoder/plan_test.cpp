// fits() as the measure of the joint plan (phy.md 5.4), with the cycles printed there and in
// virtual time: the pool has its workers, but its clock only moves when the test says so.

#include <gtest/gtest.h>
#include <pthread.h>
#include <sched.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "common/exec/worker_pool.h"
#include "common/rt/guard.h"
#include "common/time/slot_clock.h"
#include "phy/ldpc/cpu/cpu_decoder.h"
#include "phy/ldpc/ul_plan.h"

namespace gstack::phy {
namespace {

constexpr uint8_t kMax = 8;
constexpr uint64_t kFourthRows = (uint64_t{1} << 46) - 1;

uint64_t to_ns(double us) { return static_cast<uint64_t>(us * 1000); }

// The 4th transmission: 46 rows, Z_c = 384, thousand cycles with 4 and 8 iterations; phy.md 5.3.
LdpcCosts costs_of_the_document() {
  const auto model = [](float it4, float it8) {
    LdpcCostModel result{};
    result.cost[0].fill({.it4 = {.core = 1000 * it4, .per_row = 0, .per_edge = 0},
                         .it8 = {.core = 1000 * it8, .per_row = 0, .per_edge = 0}});
    return result;
  };
  return {.p = model(130, 248), .e = model(234, 438)};
}

// 40 MHz, 14 code blocks of the 4th transmission in slots 8 and 9. Times in us after T(9), when
// slot 8 ends. n: number of UCI results; wake: of every real wake-up, the plan counts 37.
struct Load {
  double n, wake;
  std::array<double, 5> slowdown;  // CPU 0, 6, 7, 10, 11
};

class Planner {
 public:
  explicit Planner(const Load& load) : load_(load) {
    // l1-ul has the CPU of the first worker.
    const auto here = static_cast<uint8_t>(sched_getcpu());
    EXPECT_EQ(pthread_getaffinity_np(pthread_self(), sizeof(before_), &before_), 0);
    cpu_set_t only;
    CPU_ZERO(&only);
    CPU_SET(here, &only);
    EXPECT_EQ(pthread_setaffinity_np(pthread_self(), sizeof(only), &only), 0);
    std::vector<rt::ThreadSpec> threads(5);
    for (size_t i = 0; i < threads.size(); ++i) {
      threads[i].name = "test-plan/" + std::to_string(i);
      specs_.push_back({.cpu = i == 0 ? here : static_cast<uint8_t>(240 + i),
                        .core = i == 0 ? CoreClass::P : CoreClass::E,
                        .khz = i == 0 ? 2'100'000U : 1'500'000U});
    }
    pool_ = std::move(WorkerPool::create(specs_, threads, clock_).value());
    decoder_ = std::make_unique<CpuLdpcDecoder>(*pool_, specs_, clock_, costs_of_the_document());
    for (size_t i = 0; i < specs_.size(); ++i) {
      pool_->report_ratio(i, static_cast<uint32_t>(load.slowdown.at(i) * 65536));
    }
  }

  Planner(const Planner&) = delete;
  Planner& operator=(const Planner&) = delete;
  ~Planner() { pthread_setaffinity_np(pthread_self(), sizeof(before_), &before_); }

  // Margin of the plan, and inverse rate matching of the TB, which is a retransmission.
  static constexpr double kPlanMargin = 75, kRateMatching = 27;

  // When the front end of slot 8 has ended: the time of the plan.
  double front_end() const { return 150 + 10 + load_.wake + 10 * load_.n + 80; }

  std::vector<UlPlanSlot> slots() const {
    const auto slot_of = [](double deadline_us, double ready_us) {
      UlPlanSlot slot{};
      slot.deadline_ns = to_ns(deadline_us);
      slot.tbs.push_back({.ready_ns = to_ns(ready_us),
                          .active_rows = kFourthRows,
                          .lifting_size = 384,
                          .base_graph = 1,
                          .n_cb = 14});
      return slot;
    };
    // The due tick is 2000 us after the slot, the deadline 180 us before that.
    const double limit = 2000 - 180 - kPlanMargin;
    return {slot_of(limit, front_end() + kRateMatching),
            slot_of(500 + limit, 500 + 10 + 37 + 10 * load_.n + 80 + kRateMatching)};
  }

  // What slot 9 takes away from the workers on CPU 0 and 6 if its samples come at the latest time.
  void block_for_slot_9() {
    const double at = 500 + 150 + 10 + 37;
    const std::array<BusyWindow, 1> l1_ul = {
        {{to_ns(at), to_ns(at + 10 * load_.n + 80 + kRateMatching)}}};
    std::vector<BusyWindow> l1_rx;
    for (int symbol = 1; symbol <= 14; ++symbol) {
      const double end = 500.0 * symbol / 14 + 150;
      l1_rx.push_back({to_ns(end), to_ns(end + 10)});
    }
    l1_rx.push_back({to_ns(at), to_ns(at + 150)});
    pool_->set_calendar(0, l1_ul);
    pool_->set_calendar(1, l1_rx);
  }

  // The samples of slot 9 are lost: nobody has anything to do with them.
  void unblock() {
    pool_->set_calendar(0, {});
    pool_->set_calendar(1, {});
  }

  void advance_to(double us) { clock_.observe(static_cast<SampleTime>(to_ns(us))); }

  auto fits(bool alone = false) const {
    return [this, alone](std::span<const UlPlanSlot> slots) noexcept {
      const rt::RtScope scope;
      return decoder_->fits(slots, alone);
    };
  }

 private:
  Load load_;
  cpu_set_t before_{};
  SlotClock clock_{SlotClock::Mode::stepped, 1'000'000'000, 500'000, 0};  // one sample is one ns
  std::vector<WorkerSpec> specs_;
  std::unique_ptr<WorkerPool> pool_;
  std::unique_ptr<CpuLdpcDecoder> decoder_;
};

std::string limits(std::span<const UlPlanSlot> slots) {
  std::string text;
  for (const UlPlanSlot& slot : slots) {
    text += (text.empty() ? "" : "/") + (slot.accepted == 0 ? "-" : std::to_string(slot.limit));
  }
  return text;
}

std::string plan(const Load& load) {
  Planner planner(load);
  planner.advance_to(planner.front_end());
  planner.block_for_slot_9();
  std::vector<UlPlanSlot> slots = planner.slots();
  plan_ul(std::span(slots), kMax, planner.fits());
  return limits(slots);
}

constexpr std::array<double, 5> slow_e_cores(double factor) {
  return {1, factor, factor, factor, factor};
}
constexpr std::array<double, 5> kMemcpy = {1, 1.49, 1.49, 2.1, 2.1};

// phy.md 5.4, "Dört E işçisi birden yavaşlarsa".
TEST(LdpcPlan, GivesTheLimitsOfTheDocument) {
  struct Row {
    Load load;
    const char* limits;
  };
  for (const auto& [load, expected] : std::initializer_list<Row>{
           {{32, 37, slow_e_cores(1.11)}, "8/7"},
           {{32, 37, slow_e_cores(1.20)}, "7/7"},
           {{32, 150, slow_e_cores(1.20)}, "7/6"},
           {{32, 37, slow_e_cores(1.24)}, "7/6"},
           {{4, 37, kMemcpy}, "8/7"},
           {{32, 37, kMemcpy}, "6/5"},
           {{4, 150, kMemcpy}, "7/7"},
           {{32, 150, kMemcpy}, "5/5"},
       }) {
    EXPECT_EQ(plan(load), expected)
        << "n " << load.n << ", wake " << load.wake << ", CPU 6 x " << load.slowdown[1];
  }
}

TEST(LdpcPlan, FitsEverythingAtFullSpeed) {
  for (const double wake : {37.0, 150.0}) {
    for (const double n : {4.0, 32.0}) {
      EXPECT_EQ(plan({n, wake, slow_e_cores(1)}), "8/8") << n << " " << wake;
    }
  }
}

// phy.md 5.4: without a request for slot 9 slot 8 gets 8 iterations; if its samples are lost, the
// limit rises from 7 to 8 while slot 8 is decoded.
TEST(LdpcPlan, LeavesNothingToASlotThatDoesNotCome) {
  {
    Planner planner({32, 37, kMemcpy});
    planner.advance_to(planner.front_end());
    std::vector<UlPlanSlot> slots = planner.slots();
    slots.pop_back();
    plan_ul(std::span(slots), kMax, planner.fits());
    EXPECT_EQ(limits(slots), "8");
  }
  {
    Planner planner({32, 37, slow_e_cores(1.2)});
    planner.advance_to(planner.front_end());
    planner.block_for_slot_9();
    std::vector<UlPlanSlot> slots = planner.slots();
    plan_ul(std::span(slots), kMax, planner.fits());
    ASSERT_EQ(limits(slots), "7/7");
    planner.advance_to(500 + 150 + 10 + 37);
    planner.unblock();
    raise_ul(slots[0], kMax, planner.fits(true));
    EXPECT_EQ(slots[0].limit, 8);
  }
}

// Only accepted TBs count, each slot with its own deadline.
TEST(LdpcPlan, CountsTheAcceptedTbsOnly) {
  Planner planner({4, 37, slow_e_cores(1)});
  UlPlanSlot slot{};
  slot.limit = 8;
  for (int i = 0; i < 2; ++i) {
    slot.tbs.push_back({.ready_ns = 0,
                        .active_rows = kFourthRows,
                        .lifting_size = 384,
                        .base_graph = 1,
                        .n_cb = 1});
  }
  // One block on CPU 0: 248 thousand cycles at 2.1 GHz are 118.1 us. The second one follows there,
  // because the E cores need 37 + 292 us.
  const auto fits = planner.fits();
  slot.accepted = 0b01;
  slot.deadline_ns = to_ns(118.2);
  EXPECT_TRUE(fits({&slot, 1}));
  slot.accepted = 0b10;
  EXPECT_TRUE(fits({&slot, 1}));
  slot.accepted = 0b11;
  EXPECT_FALSE(fits({&slot, 1}));
  slot.deadline_ns = to_ns(236.3);
  EXPECT_TRUE(fits({&slot, 1}));
  slot.accepted = 0;
  slot.deadline_ns = 0;
  EXPECT_TRUE(fits({&slot, 1}));

  slot.accepted = 0b01;
  slot.deadline_ns = to_ns(118.0);
  EXPECT_FALSE(fits({&slot, 1}));
}

}  // namespace
}  // namespace gstack::phy
