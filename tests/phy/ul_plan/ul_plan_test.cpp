#include "phy/ldpc/ul_plan.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "common/rt/guard.h"
#include "tests/common/rt_guard/require.h"
#include "tests/phy/ul_plan/time_models.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {
namespace {

using test::CpuModel;
using test::GpuModel;
using test::kMcs20Second;
using test::kTransmissions;
using test::Window;
using test::Worker;

constexpr uint8_t kMax = 8;
constexpr uint64_t kFourth = kTransmissions[3].rows;

uint64_t to_ns(double us) { return static_cast<uint64_t>(us * 1000); }

UlPlanTb tb_of(uint64_t rows, uint8_t n_cb, double ready_us, uint16_t lifting_size = 384) {
  return {.ready_ns = to_ns(ready_us),
          .active_rows = rows,
          .lifting_size = lifting_size,
          .base_graph = 1,
          .n_cb = n_cb};
}

UlPlanSlot slot_of(double deadline_us, std::initializer_list<UlPlanTb> tbs) {
  UlPlanSlot slot;
  slot.deadline_ns = to_ns(deadline_us);
  slot.accepted = 0;
  slot.limit = 0;
  for (const UlPlanTb& tb : tbs) {
    slot.tbs.push_back(tb);
  }
  return slot;
}

uint8_t all_of(const UlPlanSlot& slot) { return static_cast<uint8_t>((1U << slot.tbs.size()) - 1); }

// "8/7": limits of the slots; "-" for a slot whose only TB is not decoded.
std::string limits(std::span<const UlPlanSlot> slots) {
  std::string text;
  for (const UlPlanSlot& slot : slots) {
    text += text.empty() ? "" : "/";
    text += slot.accepted == 0 ? "-" : std::to_string(slot.limit);
  }
  return text;
}

// --- phy.md 5.4: 40 MHz, 14 blocks of the 4th transmission in slots 8 and 9 ---------------------
//
// Times after T(9), when slot 8 ends; its samples arrive 150 us later. A wake-up takes 37 us, n is
// the number of UCI results. The result is due 2000 us after the slot, and the plan must end
// 180 + 75 us before that.
constexpr double kPlanLimit = 2000 - 180 - 75;

// Rate recovery of n_cb code blocks on l1-ul, us: RM_i of phy.md 5.4 at 2.1 GHz. 14 blocks fill the
// band with 122112 LLRs; a first transmission also clears their soft buffers of 66 * Z_c each.
double rate_recovery(uint64_t rows, uint32_t n_cb, uint16_t lifting_size = 384) {
  const double llrs = 122'112.0 * n_cb / 14;
  const bool new_data = rows == kTransmissions[0].rows;
  return (500 + 0.45 * llrs + (new_data ? 0.2 * n_cb * 66 * lifting_size : 0)) / 2100;
}

struct CpuCase {
  double n = 0;
  std::array<double, 5> slowdown = {};  // CPU 0, 6, 7, 10, 11
  std::array<double, 5> free_at = {};   // end of what was submitted before

  static constexpr double kArrival = 150 + 10 + 37;

  double front_end() const { return 10 * n + 80 + rate_recovery(kFourth, 14); }
  std::vector<UlPlanSlot> slots() const {
    return {slot_of(kPlanLimit, {tb_of(kFourth, 14, kArrival + front_end())}),
            slot_of(500 + kPlanLimit, {tb_of(kFourth, 14, 500 + 10 + 37 + front_end())})};
  }
  CpuModel model(bool second_slot = true) const {
    std::vector<Worker> workers(5);
    for (size_t i = 0; i < workers.size(); ++i) {
      workers[i].performance_core = i == 0;
      workers[i].slowdown = slowdown[i];
      workers[i].free_at = free_at[i];
    }
    if (second_slot) {  // front end, OFDM symbols and PRACH of slot 9 at its latest arrival
      workers[0].busy = {{500 + kArrival, 500 + kArrival + front_end()}};
      for (int l = 1; l <= 14; ++l) {
        const double end = 500.0 * l / 14 + 150;
        workers[1].busy.push_back({end, end + 10});
      }
      workers[1].busy.push_back({500 + kArrival, 500 + kArrival + 150});
    }
    return CpuModel(workers);
  }
};

constexpr std::array<double, 5> kMemcpy{1, 1.49, 1.49, 2.1, 2.1};
constexpr std::array<double, 5> kSlowE120{1, 1.2, 1.2, 1.2, 1.2};

TEST(PlanUl, GivesTheLimitsOfTheCpuTables) {
  struct Row {
    CpuCase load;
    const char* limits = nullptr;
  };
  for (const auto& [load, expected] : std::initializer_list<Row>{
           {{4, {1, 1, 1, 1, 1}}, "8/8"},
           {{32, {1, 1, 1, 1, 1}}, "8/8"},
           {{32, {1, 1, 1, 1.11, 1.11}}, "8/7"},
           {{32, {1, 1, 1, 1.2, 1.2}}, "8/7"},
           {{32, {1, 1.11, 1.11, 1.11, 1.11}}, "8/7"},
           {{32, kSlowE120}, "7/7"},
           {{32, {1, 1.24, 1.24, 1.24, 1.24}}, "7/6"},
           {{4, kMemcpy}, "8/7"},
           {{32, kMemcpy}, "6/5"},
       }) {
    std::vector<UlPlanSlot> slots = load.slots();
    plan_ul(std::span(slots), kMax, load.model());
    EXPECT_EQ(limits(slots), expected)
        << load.n << " " << load.slowdown[1] << " " << load.slowdown[4];
  }
}

TEST(PlanUl, ReservesNothingForAMissingRequest) {  // phy.md 5.4, below the plan table
  const CpuCase load{32, kMemcpy};
  std::vector<UlPlanSlot> slots = load.slots();
  slots.pop_back();
  plan_ul(std::span(slots), kMax, load.model(false));
  EXPECT_EQ(limits(slots), "8");
}

TEST(RaiseUl, UsesTheShareOfALostSlot) {  // phy.md 5.4: E x 1.20, 7/7, then 8
  const CpuCase load{32, kSlowE120};
  std::vector<UlPlanSlot> slots = load.slots();
  plan_ul(std::span(slots), kMax, load.model());
  ASSERT_EQ(limits(slots), "7/7");
  // l1-ul learns of the loss when slot 9 has arrived. No block of slot 8 can have ended by then.
  slots[0].tbs[0].ready_ns = to_ns(500 + CpuCase::kArrival);
  raise_ul(slots[0], kMax, load.model(false));
  EXPECT_EQ(slots[0].limit, 8);
}

// --- orin-nx.md 4.7, 6.2, 7.3: the same load on the GPU ------------------------------------------

struct GpuCase {
  double t8 = 0;
  uint64_t rows = kFourth;
  uint8_t n_cb = 14;
  double late = 0;  // extra wake-up delay of l1-ul for slot 8

  // Wake-up, descriptor, launch and the graph G_UF (orin-nx.md 4.10, 6.1).
  static constexpr double kFrontEnd = 37 + 20 + 20 + 40, kUci = 43, kDl = 50;

  // The model takes the running iteration off itself; what is left before the due tick is 215 us.
  std::vector<UlPlanSlot> slots() const {
    return {slot_of(2000 - 215, {tb_of(rows, n_cb, 150 + kFrontEnd + late)}),
            slot_of(2500 - 215, {tb_of(rows, n_cb, 500 + kFrontEnd)})};
  }
  GpuModel model(bool second_slot = true, double free_at = 0) const {
    std::vector<GpuModel::Graph> graphs{{150 + kFrontEnd + late - 40, 40 + kUci}};
    if (second_slot) {
      graphs.push_back({500 + kFrontEnd - 40, 40 + kUci});
    }
    for (int tick = 0; tick < 5; ++tick) {  // arrival 150, MAC 100, wake-up 37, 20, launch 20
      graphs.push_back({500.0 * tick + 327, kDl});
    }
    std::sort(graphs.begin(), graphs.end(),
              [](const auto& a, const auto& b) { return a.at < b.at; });
    return GpuModel(t8, free_at, graphs);
  }
};

TEST(PlanUl, GivesTheLimitsOfTheGpuTables) {
  struct Row {
    double t8;
    const char* limits;
  };
  // orin-nx.md 7.3, and the largest T8 of each plan in 6.2 with the next value above it.
  for (const auto& [t8, expected] : std::initializer_list<Row>{
           {380, "8/8"}, {440, "7/7"}, {510, "6/6"}, {600, "5/5"}, {664, "5/4"},
           {740, "4/4"}, {800, "5/-"}, {400, "8/8"}, {402, "8/7"}, {426, "8/7"},
           {428, "7/7"}, {455, "7/7"}, {457, "7/6"}, {489, "7/6"}, {491, "6/6"},
           {528, "6/6"}, {530, "6/5"}, {574, "6/5"}, {576, "5/5"}, {629, "5/5"},
           {631, "5/4"}, {695, "5/4"}, {697, "4/4"}, {777, "4/4"}, {779, "5/-"}}) {
    const GpuCase load{t8};
    std::vector<UlPlanSlot> slots = load.slots();
    plan_ul(std::span(slots), kMax, load.model());
    EXPECT_EQ(limits(slots), expected) << t8;
  }
  for (const auto& [t8, expected] : std::initializer_list<Row>{{380, "8/8"},
                                                               {440, "7/7"},
                                                               {510, "6/6"},
                                                               {600, "5/5"},
                                                               {664, "5/4"},
                                                               {740, "4/4"},
                                                               {800, "5/-"}}) {
    const GpuCase load{.t8 = t8, .rows = kMcs20Second.rows, .n_cb = 10};
    std::vector<UlPlanSlot> slots = load.slots();
    plan_ul(std::span(slots), kMax, load.model());
    EXPECT_EQ(limits(slots), expected) << t8;
  }
}

TEST(PlanUl, FollowsTheGpuTimeline) {  // orin-nx.md 4.7, "Planın yenilenmesi"; T8 = 664 us
  const GpuCase load{664};
  std::vector<UlPlanSlot> alone = load.slots();
  alone.pop_back();
  plan_ul(std::span(alone), kMax, load.model(false));
  EXPECT_EQ(limits(alone), "7");

  const GpuCase late{.t8 = 664, .late = 113};  // 150 us instead of 37
  std::vector<UlPlanSlot> slots = late.slots();
  plan_ul(std::span(slots), kMax, late.model());
  EXPECT_EQ(limits(slots), "4/4");
}

TEST(RaiseUl, FollowsTheGpuTimeline) {
  const GpuCase load{664};
  std::vector<UlPlanSlot> planned = load.slots();
  plan_ul(std::span(planned), kMax, load.model());
  ASSERT_EQ(limits(planned), "5/4");

  UlPlanSlot first = planned[0];  // the samples of slot 9 are lost
  raise_ul(first, kMax, load.model(false));
  EXPECT_EQ(first.limit, 7);

  // Slot 8 stops after its 3rd or 2nd iteration: 267 us, two waves, G_UC, front end of slot 9 and
  // the G_DL graphs at 327 and 827 us, by hand.
  UlPlanSlot second = planned[1];
  raise_ul(second, kMax, load.model(true, 267 + 2 * (3 * 83 + 10) + 43 + 83 + 2 * 50));
  EXPECT_EQ(second.limit, 6);
  second = planned[1];
  raise_ul(second, kMax, load.model(true, 267 + 2 * (2 * 83 + 10) + 43 + 83 + 50));
  EXPECT_EQ(second.limit, 7);
}

// --- Random loads against an exhaustive search ---------------------------------------------------

template <class Fits>
bool fits_with(std::vector<UlPlanSlot> slots, uint8_t first, uint8_t second, const Fits& fits) {
  // at(): for g++ 13 the copy may be empty, and it warns about a null pointer.
  slots.at(0).limit = first;
  slots.at(1).limit = second;
  return fits(std::span<const UlPlanSlot>(slots));
}

// Largest value of the smaller limit over all pairs that fit; 0: none fits.
template <class Fits>
uint8_t best_common(const std::vector<UlPlanSlot>& slots, const Fits& fits) {
  uint8_t best = 0;
  for (uint8_t a = 4; a <= 8; ++a) {
    for (uint8_t b = 4; b <= 8; ++b) {
      if (std::min(a, b) > best && fits_with(slots, a, b, fits)) {
        best = std::min(a, b);
      }
    }
  }
  return best;
}

struct Statistics {
  int all_fit = 0;     // both slots fit with 4 iterations
  int overload = 0;    // some TB had to go
  int below_best = 0;  // smaller limit below that of the search, or a TB lost that it keeps
};

template <class Fits>
void check_plan(const std::vector<UlPlanSlot>& load, const Fits& fits, bool monotonic,
                Statistics& statistics) {
  int calls = 0;
  const auto counted = [&](std::span<const UlPlanSlot> slots) {
    ++calls;
    return fits(slots);
  };
  std::vector<UlPlanSlot> plan = load;
  plan_ul(std::span(plan), kMax, counted);

  std::vector<UlPlanSlot> everything = load;
  for (UlPlanSlot& slot : everything) {
    slot.accepted = all_of(slot);
  }
  EXPECT_LE(calls, 31);
  EXPECT_TRUE(fits(std::span<const UlPlanSlot>(plan)));
  for (const UlPlanSlot& slot : plan) {
    EXPECT_TRUE(slot.limit >= 4 && slot.limit <= 8);
  }

  if (fits_with(everything, 4, 4, fits)) {
    ++statistics.all_fit;
    for (size_t s = 0; s < 2; ++s) {
      EXPECT_EQ(plan[s].accepted, everything[s].accepted);
    }
    if (fits_with(everything, 8, 8, fits)) {
      EXPECT_EQ(calls, 1);
      EXPECT_EQ(plan[0].limit + plan[1].limit, 16);
    }
  } else {
    ++statistics.overload;
    // Longer blocks can lead to a better assignment, so that only a higher limit fits.
    if (best_common(everything, fits) != 0) {
      ++statistics.below_best;
      EXPECT_FALSE(monotonic);
    }
    // Every TB that was refused breaks the plan of those taken before it, at 4 iterations.
    std::vector<UlPlanSlot> taken = load;
    taken[0].accepted = taken[1].accepted = 0;
    int refused = 0;
    for (size_t s = 0; s < 2; ++s) {
      for (size_t i = 0; i < load[s].tbs.size(); ++i) {
        const auto bit = static_cast<uint8_t>(1U << i);
        std::vector<UlPlanSlot> with = taken;
        with[s].accepted = static_cast<uint8_t>(with[s].accepted | bit);
        const bool accepted = (plan[s].accepted & bit) != 0;
        EXPECT_EQ(fits_with(with, 4, 4, fits), accepted);
        if (accepted) {
          taken = with;
        } else {
          ++refused;
        }
      }
    }
    EXPECT_GT(refused, 0);
  }

  std::vector<UlPlanSlot> accepted = load;
  accepted[0].accepted = plan[0].accepted;
  accepted[1].accepted = plan[1].accepted;
  const uint8_t best = best_common(accepted, fits);
  const uint8_t least = std::min(plan[0].limit, plan[1].limit);
  EXPECT_LE(least, best);
  if (least < best) {
    ++statistics.below_best;
  }
  if (monotonic) {
    EXPECT_EQ(least, best);
    // The first slot takes all the slack it can use, then the second one.
    EXPECT_TRUE(plan[0].limit == 8 ||
                !fits_with(accepted, static_cast<uint8_t>(plan[0].limit + 1), best, fits));
  }
  for (size_t s = 0; s < 2; ++s) {
    std::vector<UlPlanSlot> more = plan;
    ++more[s].limit;
    // Not for the first slot of the CPU: the rise of the second one can change the assignment.
    if (more[s].limit <= 8 && (monotonic || s == 1)) {
      EXPECT_FALSE(fits(std::span<const UlPlanSlot>(more)));
    }
  }
}

template <class Fits>
void check_raise(UlPlanSlot running, const Fits& fits) {
  for (uint8_t limit = 4; limit <= 8; ++limit) {
    running.limit = limit;
    UlPlanSlot raised = running;
    raise_ul(raised, kMax, fits);
    EXPECT_GE(raised.limit, limit);
    EXPECT_LE(raised.limit, 8);
    EXPECT_EQ(raised.accepted, running.accepted);
    if (raised.limit > limit) {
      EXPECT_TRUE(fits(std::span<const UlPlanSlot>(&raised, 1)));
    }
    if (raised.limit < 8) {
      ++raised.limit;
      EXPECT_FALSE(fits(std::span<const UlPlanSlot>(&raised, 1)));
    }
  }
}

class RandomLoad {
 public:
  explicit RandomLoad(uint32_t seed) : random_(seed) {}

  double real(double low, double high) {
    return std::uniform_real_distribution<double>(low, high)(random_);
  }
  uint32_t integer(uint32_t low, uint32_t high) {
    return std::uniform_int_distribution<uint32_t>(low, high)(random_);
  }

  enum class RateRecovery : uint8_t { one_by_one, together };

  // 1 to 8 TBs with at most max_cb code blocks together. l1-ul recovers their rate one by one, from
  // ready_us on; on the GPU all of them are ready with G_UF, at ready_us (orin-nx.md 4.7).
  UlPlanSlot slot(double deadline_us, double ready_us, uint32_t max_cb, RateRecovery recovery) {
    static constexpr std::array<uint16_t, 4> kLifting{384, 384, 256, 96};
    UlPlanSlot result = slot_of(deadline_us, {});
    const uint32_t tbs = integer(1, 8);
    uint32_t left = max_cb;
    for (uint32_t t = 0; t < tbs && left > 0; ++t) {
      const uint32_t n_cb = integer(1, std::min(left, 14U));
      left -= n_cb;
      const uint64_t rows = kTransmissions[integer(0, 3)].rows;
      const uint16_t lifting_size = kLifting[integer(0, 3)];
      if (recovery == RateRecovery::one_by_one) {
        ready_us += rate_recovery(rows, n_cb, lifting_size);
      }
      result.tbs.push_back(tb_of(rows, static_cast<uint8_t>(n_cb), ready_us, lifting_size));
    }
    return result;
  }

 private:
  std::mt19937 random_;
};

void print(const char* name, const Statistics& s) {
  std::printf("%s: fit %d, overload %d, limit below the search %d\n", name, s.all_fit, s.overload,
              s.below_best);
}

TEST(PlanUl, MatchesTheSearchWithTheCpuModel) {
  constexpr int kCases = 20'000;
  RandomLoad random(1);
  Statistics statistics;
  for (int i = 0; i < kCases && !HasFailure(); ++i) {
    SCOPED_TRACE(i);
    CpuCase load{};
    load.n = random.integer(0, 32);
    load.slowdown[0] = 1;
    const double slow = random.real(1, 2.1);  // half of the cores share it, as with a loaded L2
    for (size_t w = 1; w < 5; ++w) {
      load.slowdown[w] = random.integer(0, 1) != 0 ? slow : random.real(1, 2.1);
    }
    if (random.integer(0, 2) == 0) {
      for (double& end : load.free_at) {
        end = random.real(0, 1500);
      }
    }
    const uint32_t max_cb = random.integer(1, 112);
    const double first = CpuCase::kArrival + 10 * load.n + 80;
    constexpr auto kOneByOne = RandomLoad::RateRecovery::one_by_one;
    std::vector<UlPlanSlot> slots{
        random.slot(kPlanLimit, first, max_cb, kOneByOne),
        random.slot(500 + kPlanLimit, 500 + 10 + 37 + 10 * load.n + 80, max_cb, kOneByOne)};
    const CpuModel model = load.model();
    check_plan(slots, model, false, statistics);
    slots[0].accepted = all_of(slots[0]);
    check_raise(slots[0], load.model(false));
  }
  print("cpu", statistics);
  // phy.md 8.2: at most 0.1 % below the search. Both kinds of load must be there in numbers.
  EXPECT_LE(statistics.below_best, kCases / 1000);
  EXPECT_GT(statistics.all_fit, kCases / 4);
  EXPECT_GT(statistics.overload, kCases / 10);
}

TEST(PlanUl, MatchesTheSearchWithTheGpuModel) {
  constexpr int kCases = 20'000;
  RandomLoad random(2);
  Statistics statistics;
  for (int i = 0; i < kCases && !HasFailure(); ++i) {
    SCOPED_TRACE(i);
    const GpuCase load{.t8 = random.real(300, 1600), .late = random.real(0, 113)};
    const uint32_t max_cb = random.integer(1, 40);
    std::vector<UlPlanSlot> slots = load.slots();
    for (UlPlanSlot& slot : slots) {
      const double ready = static_cast<double>(slot.tbs[0].ready_ns) / 1000;
      slot = random.slot(static_cast<double>(slot.deadline_ns) / 1000, ready, max_cb,
                         RandomLoad::RateRecovery::together);
    }
    const GpuModel model = load.model(true, random.integer(0, 3) == 0 ? random.real(0, 900) : 0);
    check_plan(slots, model, true, statistics);
    slots[0].accepted = all_of(slots[0]);
    check_raise(slots[0], load.model(false));
  }
  print("gpu", statistics);
  EXPECT_EQ(statistics.below_best, 0);
  EXPECT_GT(statistics.all_fit, kCases / 4);
  EXPECT_GT(statistics.overload, kCases / 10);
}

// --- Corner cases -------------------------------------------------------------------------------

TEST(PlanUl, TakesTbsInOrderOfPriority) {
  // One unit of time per block and iteration, one queue: slot 0 may use 40 units, slot 1 100.
  const auto fits = [](std::span<const UlPlanSlot> slots) noexcept {
    double end = 0;
    for (const UlPlanSlot& slot : slots) {
      for (size_t t = 0; t < slot.tbs.size(); ++t) {
        end += (slot.accepted >> t & 1) != 0 ? slot.tbs[t].n_cb * slot.limit : 0;
      }
      if (slot.accepted != 0 && end > static_cast<double>(slot.deadline_ns)) {
        return false;
      }
    }
    return true;
  };
  // Slot 0 at 4 iterations: 24, then 24 more is too much, then 16 fits. Slot 1: 40 + 56 fits, 8
  // more does not. No slack is left for a fifth iteration anywhere.
  std::vector<UlPlanSlot> slots{slot_of(0, {tb_of(0xF, 6, 0), tb_of(0xF, 6, 0), tb_of(0xF, 4, 0)}),
                                slot_of(0, {tb_of(0xF, 14, 0), tb_of(0xF, 2, 0)})};
  slots[0].deadline_ns = 40;
  slots[1].deadline_ns = 100;
  {
    const rt::RtScope real_time;
    plan_ul(std::span(slots), kMax, fits);
  }
  EXPECT_EQ(slots[0].accepted, 0b101);
  EXPECT_EQ(slots[1].accepted, 0b01);
  EXPECT_EQ(limits(slots), "4/4");

  // A larger budget of slot 1 goes to slot 1: slot 0 is still full.
  slots[1].deadline_ns = 152;
  plan_ul(std::span(slots), kMax, fits);
  EXPECT_EQ(slots[1].accepted, 0b11);
  EXPECT_EQ(limits(slots), "4/7");

  // Slot 1 alone: 16 blocks, 152 units.
  {
    const rt::RtScope real_time;
    raise_ul(slots[1], kMax, fits);
  }
  EXPECT_EQ(slots[1].limit, 8);
}

TEST(PlanUl, AcceptsEightTbsAndEmptySlots) {
  const auto always = [](std::span<const UlPlanSlot>) noexcept { return true; };
  std::vector<UlPlanSlot> slots{slot_of(0, {}), slot_of(0, {})};
  while (!slots[1].tbs.full()) {
    slots[1].tbs.push_back(tb_of(0xF, 1, 0));
  }
  plan_ul(std::span(slots), kMax, always);
  EXPECT_EQ(slots[0].accepted, 0);
  EXPECT_EQ(slots[1].accepted, 0xFF);
  EXPECT_EQ(slots[1].limit, 8);

  // Nothing fits: every TB is refused, and the limits are still in range.
  const auto never = [](std::span<const UlPlanSlot> plan) noexcept {
    return std::all_of(plan.begin(), plan.end(), [](const auto& s) { return s.accepted == 0; });
  };
  plan_ul(std::span(slots), kMax, never);
  EXPECT_EQ(slots[1].accepted, 0);
  EXPECT_EQ(slots[1].limit, 8);

  plan_ul(std::span(slots), 4, always);  // ldpc_max_iterations at its lower end
  EXPECT_EQ(slots[1].accepted, 0xFF);
  EXPECT_EQ(slots[1].limit, 4);
  plan_ul(std::span<UlPlanSlot>{}, kMax, always);
}

TEST(PlanUlDeathTest, NeedsFourIterations) {
  std::vector<UlPlanSlot> slots{slot_of(0, {})};
  const auto always = [](std::span<const UlPlanSlot>) noexcept { return true; };
  EXPECT_DEATH(plan_ul(std::span(slots), 3, always), "fatal");
}

}  // namespace
}  // namespace gstack::phy
