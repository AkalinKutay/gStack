// The time budget of phy.md 5.4: LDPC decoding of two UL slots in a row, in virtual time. The
// production pool and the reference model take every decision side by side, and the results are the
// rows of the tables there.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

#include "tests/common/exec/pool_models.h"

namespace gstack {
namespace {

using test::CheckedPool;
using test::CorePool;
using test::Group;
using test::Job;
using test::kLaptop;
using test::Window;

constexpr size_t kWorkers = 5;
using Speeds = std::array<double, kWorkers>;  // factor on the cycles of CPU 0, 6, 7, 10, 11

// Thousand cycles of a code block with 4 and 8 iterations, Z_c = 384 (phy.md 5.3), and the cost
// model of 5.4: linear in between, one iteration is a quarter of the difference.
struct Cost {
  double p4, p8, e4, e8;
  bool new_data = false;  // first transmission: the soft buffer is cleared

  double p(double iterations) const { return p4 + (iterations - 4) * (p8 - p4) / 4; }
  double e(double iterations) const { return e4 + (iterations - 4) * (e8 - e4) / 4; }
};
constexpr Cost kFirst{44, 77, 82, 135, true};  // 4 rows
constexpr Cost kFourth{130, 248, 234, 438};    // 46 rows

// The plan leaves this much before the deadline of a slot (phy.md 5.4, rule 4).
constexpr double kPlanMargin = 75;

// Rate recovery of a TB that fills the band, us: RM_i of phy.md 5.4 at 2.1 GHz.
double rate_recovery(const Cost& cost, bool wide) {
  const double llrs = wide ? 122'112 : 58'752;  // G of 256QAM, phy.md 5.2
  const double soft_buffer = (wide ? 14 : 7) * 25'344.0;
  return (500 + 0.45 * llrs + (cost.new_data ? 0.2 * soft_buffer : 0)) / 2100;
}

struct Case {
  const char* name;
  bool wide;  // 40 MHz: 14 code blocks per slot; 20 MHz: 7
  Cost cost;
  double n;     // UCI results per slot
  double wake;  // every real wake-up; planned are 37 us
  Speeds slow;
  // Expected: end of the slots after their samples have arrived, limits, blocks cut off by the
  // deadline.
  std::array<double, 2> end;
  std::array<int, 2> limit;
  std::array<int, 2> cut;
};

constexpr Speeds kEven = {1, 1, 1, 1, 1};
constexpr Speeds kSlow111 = {1, 1, 1, 1.11, 1.11}, kSlow120 = {1, 1, 1, 1.2, 1.2};
constexpr Speeds kE111 = {1, 1.11, 1.11, 1.11, 1.11}, kE120 = {1, 1.2, 1.2, 1.2, 1.2},
                 kE124 = {1, 1.24, 1.24, 1.24, 1.24};
constexpr Speeds kMemcpy = {1.03, 1.49, 1.49, 2.1, 2.1};

// Two slots in a row, one TB each.
struct Load {
  bool wide = true;
  std::array<Cost, 2> cost{kFourth, kFourth};
  double n = 4;
  double wake = 37;
  Speeds known = kEven;                   // what the pool knows when the first slot is planned
  double slower = 1;                      // real cycles of all cores relative to that
  std::array<double, 2> delay{150, 150};  // from the end of a slot to its samples; 150 is the most
};

struct Outcome {
  std::array<double, 2> end{};
  std::array<int, 2> limit{};
  std::array<int, 2> cut{};
  std::array<int, 2> below_four{};  // blocks that got fewer iterations
  std::array<int, 2> runs{};
};

// Slots 8 and 9 end at T(9) and T(10); time 0 is T(9), a slot is 500 us.
template <class Pool>
class Timeline {
 public:
  explicit Timeline(const Load& load)
      : load_(load), half_(load.wide ? 1 : 0.5), blocks_(load.wide ? 14 : 7), pool_(kLaptop) {
    for (size_t w = 0; w < kWorkers; ++w) {
      pool_.set_ratio(w, load.known[w]);
      ratio_[w] = load.known[w];
      real_ratio_[w] = load.known[w] * load.slower;
    }
    // What l1-rx really does on CPU 6: the symbols of slot 9, then PRACH.
    for (int symbol = 1; symbol <= 14; ++symbol) {
      const double end = symbol * 500.0 / 14 + load.delay[1];
      real_.push_back({end, end + 10 * half_});
    }
    const double prach = 500 + load.delay[1] + 10 * half_ + load.wake;
    real_.push_back({prach, prach + 150 * half_});
    for (size_t s = 0; s < 2; ++s) {
      slot_[s].arrival = 500 * static_cast<double>(s) + load.delay[s];
      slot_[s].deadline = 2000 + 500 * static_cast<double>(s) - 180;  // T(k*) = T(u + 5)
      slot_[s].begin = slot_[s].arrival + 10 + load.wake;
      slot_[s].plan = slot_[s].begin + 10 * load.n + 80 * half_;
    }
  }

  Outcome run() {
    for (double now = 0; now < 3500 && !(slot_[0].reported && slot_[1].reported); now += 1) {
      const bool l1_ul_works = step_l1_ul(now);
      for (size_t w = 0; w < kWorkers; ++w) {
        const bool interrupted =
            w == 0 ? l1_ul_works
                   : w == 1 && std::any_of(real_.begin(), real_.end(), [&](const Window& window) {
                       return now >= window.first && now < window.second;
                     });
        if (!interrupted) {
          step_worker(w, now);
        }
      }
    }
    EXPECT_TRUE(slot_[0].reported && slot_[1].reported);
    return outcome_;
  }

 private:
  static constexpr double kLatest = 150, kReport = 30, kPlannedWake = 37;

  struct Slot {
    double arrival = 0, deadline = 0;
    double begin = 0, plan = 0;  // front end of l1-ul
    double submit = 0;           // 0: not planned yet
    double done = 0;             // last code block
    int limit = 0;
    int left = 0;
    bool submitted = false, reported = false;
  };
  struct Worker {
    std::optional<uint32_t> block;
    int iterations = 0;
    double left = 0;      // thousand cycles to the end of the iteration
    double began = 0;     // the iteration
    double shortest = 0;  // iteration so far; 0: none
    bool asleep = true;
    double awake_at = 0;
  };

  size_t slot_of(uint32_t block) const { return block / 100; }

  void write_calendar(size_t s) {
    // The samples of slot 9 are still to come when slot 8 is planned.
    const double front_end = 500 + (s == 0 ? kLatest : load_.delay[1]) + 10 + kPlannedWake;
    std::vector<Window> rx;
    if (s == 0) {
      for (int symbol = 1; symbol <= 14; ++symbol) {
        const double end = symbol * 500.0 / 14 + kLatest;
        rx.push_back({end, end + 10 * half_});
      }
      pool_.set_calendar(0, {{front_end, front_end + 10 * load_.n + 80 * half_ + recovery(1)}});
    } else {
      pool_.set_calendar(0, {});
    }
    rx.push_back({front_end, front_end + 150 * half_});
    pool_.set_calendar(1, rx);
  }

  double recovery(size_t s) const { return rate_recovery(load_.cost[s], load_.wide); }

  Group group(size_t s, double ready, int limit, int count) const {
    return {ready, load_.cost[s].p(limit), load_.cost[s].e(limit), static_cast<uint16_t>(count)};
  }

  // The joint plan of phy.md 4.1 with one TB per slot; returns the number of checks.
  int plan(size_t s, double now) {
    const double next_ready = 500 + 10 + 37 + 10 * load_.n + 80 * half_ + recovery(1);
    int checks = 0;
    const auto fits = [&](int first, int second) {
      ++checks;
      std::vector<Group> groups = {group(s, now + recovery(s), first, blocks_)};
      if (s == 0) {
        groups.push_back(group(1, next_ready, second, blocks_));
      }
      const std::vector<double> end = pool_.estimate(now, groups, false);
      return end[0] <= slot_[s].deadline - kPlanMargin &&
             (s == 1 || end[1] <= slot_[1].deadline - kPlanMargin);
    };
    int limit = 8;
    while (limit > 4 && !fits(limit, limit)) {
      --limit;
    }
    int second = limit;
    while (limit < 8 && fits(limit + 1, second)) {
      ++limit;
    }
    while (s == 0 && second < 8 && fits(limit, second + 1)) {
      ++second;
    }
    slot_[s].limit = limit;
    outcome_.limit[s] = limit;
    return checks;
  }

  void raise(size_t s, double now) {
    Slot& slot = slot_[s];
    while (slot.limit < 8 && pool_.estimate(now, {group(s, now, slot.limit + 1, slot.left)},
                                            true)[0] <= slot.deadline - kPlanMargin) {
      ++slot.limit;
    }
  }

  // Front end, plan, rate recovery and the report of a finished slot. true: CPU 0 is taken.
  bool step_l1_ul(double now) {
    bool front_end = false;
    for (size_t s = 0; s < 2; ++s) {
      Slot& slot = slot_[s];
      if (slot.submitted || (s == 1 && !slot_[0].submitted)) {
        continue;
      }
      if (slot.submit == 0 && now >= slot.plan) {
        write_calendar(s);
        slot.submit = now + 1.3 * plan(s, now) + recovery(s);
      }
      if (slot.submit != 0 && now >= slot.submit) {
        submit(s, now);
      }
      front_end = front_end || (now >= slot.begin && !slot.submitted);
    }
    for (size_t s = 0; s < 2 && !front_end && now >= report_until_; ++s) {
      Slot& slot = slot_[s];
      if (slot.submitted && !slot.reported && slot.left == 0 && now >= slot.done + load_.wake) {
        slot.reported = true;
        report_until_ = now + kReport;
        outcome_.end[s] = report_until_ - slot.arrival;
        if (s == 0 && slot_[1].submitted) {
          raise(1, now);
        }
      }
    }
    return front_end || now < report_until_;
  }

  void submit(size_t s, double now) {
    Slot& slot = slot_[s];
    std::vector<Job> jobs;
    jobs.reserve(static_cast<size_t>(blocks_));
    for (int b = 0; b < blocks_; ++b) {
      jobs.push_back({static_cast<uint32_t>(100 * s) + static_cast<uint32_t>(b),
                      load_.cost[s].p(slot.limit), load_.cost[s].e(slot.limit), load_.cost[s].p(4),
                      load_.cost[s].e(4), slot.deadline});
    }
    ASSERT_TRUE(pool_.submit(now, jobs));
    slot.left = blocks_;
    slot.submitted = true;
    for (size_t w = 0; w < kWorkers; ++w) {
      if (worker_[w].asleep) {
        worker_[w].asleep = false;
        worker_[w].awake_at = now + (w == 0 ? 0 : load_.wake);
      }
    }
  }

  double thousand_per_us(size_t w) const { return kLaptop[w].speed / real_ratio_[w]; }
  double iterations(size_t w, size_t s, int count) const {
    return w == 0 ? load_.cost[s].p(count) : load_.cost[s].e(count);
  }
  double iteration(size_t w, size_t s) const { return iterations(w, s, 5) - iterations(w, s, 4); }

  // What the worker does between now and now + 1.
  void step_worker(size_t w, double now) {
    Worker& worker = worker_[w];
    if (worker.asleep || now < worker.awake_at) {
      return;
    }
    double time = now;
    while (time < now + 1 - 1e-9) {
      if (!worker.block && !start_block(w, time)) {
        return;
      }
      if (!worker.block) {
        continue;  // too late for this one
      }
      const double need = worker.left / thousand_per_us(w);
      if (time + need > now + 1) {
        worker.left -= (now + 1 - time) * thousand_per_us(w);
        return;
      }
      time += need;
      end_iteration(w, time);
    }
  }

  // false: nothing to do. Rule 5 of phy.md 5.4: a block that cannot get 4 iterations is given up.
  bool start_block(size_t w, double time) {
    Worker& worker = worker_[w];
    const std::optional<uint32_t> block = pool_.take(w, time);
    if (!block) {
      if (pool_.pending() == 0) {
        pool_.fall_asleep(w);
        worker.asleep = true;
      }
      return false;
    }
    const size_t s = slot_of(*block);
    ++outcome_.runs[s];
    if (time + iterations(w, s, 4) * ratio_[w] / kLaptop[w].speed > slot_[s].deadline) {
      ++outcome_.cut[s];
      ++outcome_.below_four[s];
      finish_block(s, time);
      return true;
    }
    worker = {.block = block,
              .iterations = 0,
              .left = iterations(w, s, 1),  // with the work before the first iteration
              .began = time,
              .shortest = 0,
              .asleep = false,
              .awake_at = 0};
    return true;
  }

  void end_iteration(size_t w, double time) {
    Worker& worker = worker_[w];
    const size_t s = slot_of(*worker.block);
    const Slot& slot = slot_[s];
    const double modelled = iteration(w, s) / kLaptop[w].speed;
    double took = time - worker.began;
    if (++worker.iterations == 1) {  // take out the work before it
      took *= iteration(w, s) / iterations(w, s, 1);
    }
    worker.shortest = worker.shortest == 0 ? took : std::min(worker.shortest, took);
    worker.began = time;
    worker.left = iteration(w, s);
    const double next = std::max(modelled * ratio_[w], worker.shortest);
    const bool cut = worker.iterations < slot.limit && time + next > slot.deadline;
    if (worker.iterations < slot.limit && !cut) {
      return;
    }
    outcome_.cut[s] += cut ? 1 : 0;
    outcome_.below_four[s] += worker.iterations < 4 ? 1 : 0;
    const double x = worker.shortest / modelled;
    ratio_[w] = std::max({1.0, x, ratio_[w] - (ratio_[w] - x) / 16});
    pool_.set_ratio(w, ratio_[w]);
    worker.block.reset();
    finish_block(s, time);
  }

  void finish_block(size_t s, double time) {
    if (--slot_[s].left == 0) {
      slot_[s].done = time;
    }
  }

  const Load load_;
  const double half_;  // 20 MHz: half the samples
  const int blocks_;
  Pool pool_;
  std::vector<Window> real_;
  std::array<Slot, 2> slot_;
  std::array<Worker, kWorkers> worker_;
  Speeds ratio_{};  // as the workers measure it
  Speeds real_ratio_{};
  double report_until_ = 0;
  Outcome outcome_;
};

const std::vector<Case>& cases() {
  // "Sonuç: 8 tam yineleme sığar" and "Dört E işçisi birden yavaşlarsa" in phy.md 5.4; the ends of
  // the second table follow from its margins: 1850 - margin is the later one.
  static const std::vector<Case> all = {
      {"20 MHz, first", false, kFirst, 4, 37, kEven, {368, 353}, {8, 8}, {0, 0}},
      {"40 MHz, first", true, kFirst, 4, 37, kEven, {759, 546}, {8, 8}, {0, 0}},
      {"20 MHz, 4th", false, kFourth, 4, 37, kEven, {672, 594}, {8, 8}, {0, 0}},
      {"40 MHz, 4th", true, kFourth, 4, 37, kEven, {1119, 1259}, {8, 8}, {0, 0}},
      {"20 MHz, heavy", false, kFourth, 32, 37, kEven, {1110, 985}, {8, 8}, {0, 0}},
      {"40 MHz, heavy", true, kFourth, 32, 37, kEven, {1455, 1563}, {8, 8}, {0, 0}},
      {"20 MHz, heavy, 1.11", false, kFourth, 32, 37, kSlow111, {1110, 985}, {8, 8}, {0, 0}},
      {"40 MHz, heavy, 1.11", true, kFourth, 32, 37, kSlow111, {1556, 1604}, {8, 7}, {0, 0}},
      {"20 MHz, heavy, 1.20", false, kFourth, 32, 37, kSlow120, {1110, 985}, {8, 8}, {0, 0}},
      {"40 MHz, heavy, 1.20", true, kFourth, 32, 37, kSlow120, {1568, 1618}, {8, 7}, {0, 0}},
      {"20 MHz, 4th, late", false, kFourth, 4, 150, kEven, {967, 877}, {8, 8}, {0, 0}},
      {"40 MHz, 4th, late", true, kFourth, 4, 150, kEven, {1392, 1598}, {8, 8}, {0, 0}},
      {"20 MHz, heavy, late", false, kFourth, 32, 150, kEven, {1449, 1241}, {8, 8}, {0, 0}},
      {"40 MHz, heavy, late", true, kFourth, 32, 150, kEven, {1794, 1844}, {8, 8}, {0, 3}},
      {"E 1.11, heavy", true, kFourth, 32, 37, kE111, {0, 1629}, {8, 7}, {0, 0}},
      {"E 1.20, heavy", true, kFourth, 32, 37, kE120, {0, 1652}, {7, 7}, {0, 0}},
      {"E 1.20, heavy, late", true, kFourth, 32, 150, kE120, {1813, 0}, {7, 6}, {1, 1}},
      {"E 1.24, heavy", true, kFourth, 32, 37, kE124, {0, 1572}, {7, 6}, {0, 0}},
      {"memcpy", true, kFourth, 4, 37, kMemcpy, {0, 1671}, {8, 7}, {0, 0}},
      {"memcpy, heavy", true, kFourth, 32, 37, kMemcpy, {0, 1617}, {6, 5}, {0, 0}},
      {"memcpy, late", true, kFourth, 4, 150, kMemcpy, {0, 1781}, {7, 7}, {0, 0}},
      {"memcpy, heavy, late", true, kFourth, 32, 150, kMemcpy, {0, 1841}, {5, 5}, {0, 0}},
  };
  return all;
}

TEST(Timeline, ReproducesTheTablesOfTheDesign) {
  for (const Case& c : cases()) {
    SCOPED_TRACE(c.name);
    const Outcome outcome =
        Timeline<CheckedPool>(
            {.wide = c.wide, .cost = {c.cost, c.cost}, .n = c.n, .wake = c.wake, .known = c.slow})
            .run();
    std::printf("%-22s %6.0f / %6.0f  limits %d / %d  cut %d / %d  below 4: %d\n", c.name,
                outcome.end[0], outcome.end[1], outcome.limit[0], outcome.limit[1], outcome.cut[0],
                outcome.cut[1], outcome.below_four[0] + outcome.below_four[1]);
    for (size_t s = 0; s < 2; ++s) {
      if (c.end[s] != 0) {
        EXPECT_NEAR(outcome.end[s], c.end[s], 1.5) << "slot " << 8 + s;
      }
      EXPECT_EQ(outcome.runs[s], c.wide ? 14 : 7) << "slot " << 8 + s;
    }
    EXPECT_EQ(outcome.limit, c.limit);
    EXPECT_EQ(outcome.cut, c.cut);
    EXPECT_EQ(outcome.below_four, (std::array<int, 2>{0, 0}));
  }
}

// Workers that are slower than the pool knows, over the loads of phy.md 5.4: blocks do not reach
// their 4 iterations, but every result is there for its decision tick T(k*). It would be missed if
// a block that its owner cannot finish waited out of the others' sight.
TEST(Timeline, SlowerCoresThanKnownDoNotMissTheDecision) {
  int cases = 0;
  int below_four = 0;
  double least_margin = 1e9;
  for (const double slower : {1.1, 1.2}) {
    for (const Speeds& known : {kEven, kE111, kE120, kE124, kMemcpy}) {
      for (const Cost& second : {kFirst, kFourth}) {
        for (int i = 0; i < 128; ++i) {
          const Load load{.wide = (i & 1) != 0,
                          .cost = {kFourth, second},
                          .n = (i & 2) != 0 ? 32.0 : 4.0,
                          .wake = (i & 4) != 0 ? 150.0 : 37.0,
                          .known = known,
                          .slower = slower,
                          .delay = {50.0 * (i >> 3 & 3), 50.0 * (i >> 5 & 3)}};
          const Outcome outcome = Timeline<CorePool>(load).run();
          for (size_t s = 0; s < 2; ++s) {
            least_margin = std::min(least_margin, 2000 - load.delay[s] - outcome.end[s]);
          }
          below_four += outcome.below_four[0] + outcome.below_four[1];
          ++cases;
        }
      }
    }
  }
  std::printf("%d cases, %d blocks below 4 iterations, least margin %.0f us\n", cases, below_four,
              least_margin);
  EXPECT_GE(least_margin, 0);
  EXPECT_GT(below_four, 50) << "too easy to show anything";
}

}  // namespace
}  // namespace gstack
