// Which worker gets a task, and which task a worker takes (phy.md 5.4), in virtual time.

#include <gtest/gtest.h>
#include <sys/time.h>

#include <algorithm>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <span>
#include <utility>
#include <vector>

#include "tests/common/exec/pool_models.h"

namespace gstack {
namespace {

using test::CheckedPool;
using test::Core;
using test::CorePool;
using test::Group;
using test::Job;
using test::kNever;
using test::Window;

constexpr Core kFast{true, 2.1}, kSlow{false, 1.5};

// A job of p_us on a P core and e_us on an E core; min: the part of it that is always needed.
Job job(uint32_t id, double p_us, double e_us, double min = 1, double deadline = kNever) {
  return {id, 2.1 * p_us, 1.5 * e_us, 2.1 * p_us * min, 1.5 * e_us * min, deadline};
}
Group group(double ready, double p_us, double e_us, uint16_t count) {
  return {ready, 2.1 * p_us, 1.5 * e_us, count};
}
double end_of(const CorePool& pool, double now, double p_us, double e_us, uint16_t count = 1) {
  return pool.estimate(now, {group(now, p_us, e_us, count)}, false)[0];
}

// --- Rules one by one; the expected values are worked out by hand ---

TEST(Assignment, GoesToTheWorkerThatEndsFirst) {
  CorePool pool({kFast, kSlow, kSlow});
  // Worker 0 shares the CPU of the caller and is awake; the others need 37 us.
  EXPECT_DOUBLE_EQ(end_of(pool, 1000, 100, 200), 1100);
  EXPECT_DOUBLE_EQ(end_of(pool, 1000, 100, 200, 2), 1200);  // twice worker 0
  EXPECT_DOUBLE_EQ(end_of(pool, 1000, 100, 200, 3), 1237);
  EXPECT_DOUBLE_EQ(end_of(pool, 1000, 100, 200, 4), 1237);
  EXPECT_DOUBLE_EQ(end_of(pool, 1000, 100, 200, 5), 1300);
  ASSERT_TRUE(pool.submit(1000, {job(0, 100, 200), job(1, 100, 200), job(2, 100, 200)}));
  EXPECT_EQ(pool.take(0, 1000), 0U);
  EXPECT_EQ(pool.take(1, 1037), 2U);
}

TEST(Assignment, EqualEndsGoToTheLowerNumber) {
  CorePool pool({kSlow, kSlow, kSlow});
  ASSERT_TRUE(pool.submit(0, {job(0, 0, 100), job(1, 0, 100), job(2, 0, 100)}));
  // Ends 100, 137, 137. Each one starts its own job.
  EXPECT_EQ(pool.take(2, 37), 2U);
  EXPECT_EQ(pool.take(1, 37), 1U);
  EXPECT_EQ(pool.take(0, 37), 0U);
  EXPECT_EQ(pool.steals(), 0U);
}

TEST(Assignment, StopsInTheBusyWindows) {
  CorePool pool({kFast});
  pool.set_calendar(0, {{1050, 1080}, {1100, 1200}});
  EXPECT_DOUBLE_EQ(end_of(pool, 1000, 40, 0), 1040);
  EXPECT_DOUBLE_EQ(end_of(pool, 1000, 50, 0), 1050) << "ends when the window begins";
  EXPECT_DOUBLE_EQ(end_of(pool, 1000, 60, 0), 1090);
  EXPECT_DOUBLE_EQ(end_of(pool, 1000, 70, 0), 1100);
  EXPECT_DOUBLE_EQ(end_of(pool, 1000, 71, 0), 1201);
  EXPECT_DOUBLE_EQ(end_of(pool, 1060, 10, 0), 1090) << "starts inside a window";
  EXPECT_DOUBLE_EQ(end_of(pool, 1300, 10, 0), 1310) << "windows are over";
  EXPECT_DOUBLE_EQ(end_of(pool, 1000, 30, 0, 3), 1220) << "30, 20 + 10, 10 + 20";
  pool.set_calendar(0, {});
  EXPECT_DOUBLE_EQ(end_of(pool, 1000, 71, 0), 1071) << "the new calendar replaces the old one";
}

TEST(Assignment, UsesTheMeasuredSpeed) {
  CorePool pool({kSlow, kSlow});
  pool.set_ratio(0, 1.5);
  EXPECT_DOUBLE_EQ(end_of(pool, 0, 0, 100), 137);  // 150 on worker 0
  pool.set_ratio(0, 1.25);
  EXPECT_DOUBLE_EQ(end_of(pool, 0, 0, 100), 125);
}

TEST(Assignment, FreeTaskGoesToTheWorkerThatIsFreeFirst) {
  CorePool pool({kFast, kSlow});
  ASSERT_TRUE(pool.submit(0, {job(0, 100, 900)}));
  ASSERT_EQ(pool.take(0, 0), 0U);
  ASSERT_TRUE(pool.submit(10, {job(1, 0, 0)}));  // worker 0: 100, worker 1: 10 + 37
  EXPECT_EQ(pool.take(1, 47), 1U);
  EXPECT_EQ(pool.steals(), 0U);
}

// Early termination and stealing leave the expected end of a queue in the future.
TEST(Assignment, WorkerWithoutWorkIsFreeNow) {
  CorePool pool({kFast});
  ASSERT_TRUE(pool.submit(0, {job(0, 1000, 0)}));
  ASSERT_EQ(pool.take(0, 0), 0U);
  EXPECT_DOUBLE_EQ(end_of(pool, 100, 10, 0), 1010) << "still running";
  ASSERT_EQ(pool.take(0, 100), std::nullopt);
  EXPECT_DOUBLE_EQ(end_of(pool, 100, 10, 0), 110);
  // But a worker that has not seen its new job yet is not idle, whatever it said before.
  ASSERT_TRUE(pool.submit(100, {job(1, 500, 0)}));
  EXPECT_DOUBLE_EQ(end_of(pool, 105, 10, 0), 610);
}

// l1-ul runs on the CPU of worker 0 and interrupts it at any instruction; a timer signal does so
// here. From the submission of a task to its end the worker must not pass for idle.
struct Interruption {
  static inline const detail::PoolCore* core = nullptr;
  static inline volatile std::sig_atomic_t has_task = 0;
  static inline volatile std::sig_atomic_t samples = 0;
  static inline volatile std::sig_atomic_t wrong = 0;

  static void estimate(int) noexcept {
    if (has_task == 0) {
      return;
    }
    const PoolGroup next{0, 1'500'000, 1'500'000, 1};
    uint64_t end = 0;
    core->estimate({&next, 1}, {&end, 1}, false);
    samples = samples + 1;
    wrong = wrong + (end == 2'000'000 ? 0 : 1);
  }
};

TEST(Assignment, AnInterruptedWorkerIsNotTakenForIdle) {
  const SlotClock clock(SlotClock::Mode::stepped, 1'000'000'000, 500'000, 0);
  const WorkerSpec spec{240, CoreClass::E, 1'500'000};
  const auto core = std::make_unique<detail::PoolCore>(std::span(&spec, 1), clock);
  const PoolTask task{.fn = [](uint32_t) noexcept {}, .cycles_p = 1'500'000, .cycles_e = 1'500'000};
  Task taken;
  ASSERT_FALSE(core->next_task(0, taken));  // awake from now on
  Interruption::core = core.get();
  struct sigaction action {};
  struct sigaction before {};
  action.sa_handler = &Interruption::estimate;
  ASSERT_EQ(sigaction(SIGALRM, &action, &before), 0);
  const itimerval period{{0, 100}, {0, 100}};
  ASSERT_EQ(setitimer(ITIMER_REAL, &period, nullptr), 0);
  int failed = 0;
  while (Interruption::samples < 5000) {
    failed += core->submit({&task, 1}) ? 0 : 1;
    Interruption::has_task = 1;
    failed += core->next_task(0, taken) ? 0 : 1;
    Interruption::has_task = 0;
    failed += core->next_task(0, taken) ? 1 : 0;
  }
  const itimerval off{};
  setitimer(ITIMER_REAL, &off, nullptr);
  sigaction(SIGALRM, &before, nullptr);
  EXPECT_EQ(failed, 0);
  EXPECT_EQ(Interruption::wrong, 0);
}

TEST(Assignment, EstimateSkipsTheQueuesOnRequest) {
  CorePool pool({kFast});
  ASSERT_TRUE(pool.submit(0, {job(0, 1000, 0), job(1, 1000, 0)}));
  const std::vector<Group> groups = {group(100, 10, 0, 3)};
  EXPECT_DOUBLE_EQ(pool.estimate(100, groups, false)[0], 2030);
  EXPECT_DOUBLE_EQ(pool.estimate(100, groups, true)[0], 130);
}

TEST(Assignment, EmptyGroupEndsNow) {
  CorePool pool({kFast});
  EXPECT_EQ(pool.estimate(50, {group(70, 10, 0, 0), group(70, 10, 0, 1)}, false),
            (std::vector<double>{50, 80}));
}

TEST(Assignment, FullQueueTakesNothing) {
  constexpr uint32_t kDepth = WorkerPool::kQueueDepth;
  CorePool pool({kFast});
  std::vector<Job> jobs;
  for (uint32_t id = 0; id < kDepth - 1; ++id) {
    jobs.push_back(job(id, 10, 0));
  }
  ASSERT_TRUE(pool.submit(0, jobs));
  EXPECT_FALSE(pool.submit(0, {job(900, 10, 0), job(901, 10, 0)})) << "room for one only";
  EXPECT_EQ(pool.pending(), kDepth - 1);
  EXPECT_DOUBLE_EQ(end_of(pool, 0, 10, 0), kDepth * 10) << "the refused jobs count for nothing";
  ASSERT_TRUE(pool.submit(0, {job(kDepth - 1, 10, 0)}));
  EXPECT_FALSE(pool.submit(0, {job(902, 10, 0)}));
  for (uint32_t id = 0; id < kDepth; ++id) {  // the cells are used again behind the first round
    ASSERT_EQ(pool.take(0, 0), id);
    ASSERT_TRUE(pool.submit(0, {job(kDepth + id, 10, 0)}));
    ASSERT_FALSE(pool.submit(0, {job(903, 10, 0)}));
  }
  for (uint32_t id = 0; id < kDepth; ++id) {
    ASSERT_EQ(pool.take(0, 0), kDepth + id);
  }
  EXPECT_EQ(pool.take(0, 0), std::nullopt);
  EXPECT_EQ(pool.pending(), 0U);
}

// --- Worker loop, step 1: does the first job of the own queue fit? ---

// Worker 0 is busy for 10 ms by the plan, so job 1 waits for worker 1. It takes 100 us on the P
// core and 200 on the E core, half of that at the least, and ends at 1000 or fails.
struct Declined : testing::Test {
  Declined() {
    EXPECT_TRUE(pool.submit(0, {job(0, 10'000, 90'000)}));
    EXPECT_EQ(pool.take(0, 0), 0U);
    EXPECT_TRUE(pool.submit(0, {job(1, 100, 200, 0.5, 1000)}));
  }
  CorePool pool{{kFast, kSlow}};
};

TEST_F(Declined, OwnerTakesAJobThatFitsWithItsLeast) {
  EXPECT_EQ(pool.take(1, 900), 1U);  // 100 of 200 us are enough
}
TEST_F(Declined, OwnerLeavesAJobToAFasterWorker) {
  EXPECT_EQ(pool.take(1, 901), std::nullopt);  // worker 0 needs 50 us
  EXPECT_EQ(pool.pending(), 1U);
  EXPECT_EQ(pool.take(1, 940), std::nullopt);
  EXPECT_EQ(pool.take(0, 950), 1U) << "the full 100 us end too late, the least 50 us do not";
  EXPECT_EQ(pool.steals(), 1U);
  EXPECT_EQ(pool.pending(), 0U);
}
TEST_F(Declined, OwnerTakesAJobThatFitsNowhere) {
  EXPECT_EQ(pool.take(1, 950), std::nullopt);
  EXPECT_EQ(pool.take(1, 951), 1U);
  EXPECT_EQ(pool.pending(), 0U);
}
TEST_F(Declined, AnybodyTakesAJobThatFitsNowhere) {
  EXPECT_EQ(pool.take(0, 951), 1U);  // it fails at once: no reason to wait for its owner
  EXPECT_EQ(pool.steals(), 1U);
  EXPECT_EQ(pool.pending(), 0U);
}

// Worker 1 cannot finish job 1 in time. Behind it waits a job that worker 1 can do well, and
// worker 0 has one of its own.
TEST(Rescue, AJobThatItsOwnerCannotFinishComesFirst) {
  CorePool pool({kFast, kSlow});
  pool.set_calendar(0, {{0, 700}});
  ASSERT_TRUE(pool.submit(0, {job(1, 100, 200, 0.5, 1000), job(2, 100, 200, 0.5, 5000)}));
  pool.set_calendar(0, {});
  ASSERT_TRUE(pool.submit(0, {job(3, 100, 900, 0.5, 5000)}));
  // Ends: 237 and 437 on worker 1, which starts late; 100 on worker 0.
  EXPECT_EQ(pool.take(0, 901), 1U) << "before the own job, and past the last one of the queue";
  EXPECT_EQ(pool.take(1, 901), 2U);
  EXPECT_EQ(pool.take(0, 1000), 3U);
}

TEST(Rescue, TheMostUrgentOfSeveralComesFirst) {
  CorePool pool({kFast, kSlow, kSlow, kSlow});
  pool.set_calendar(0, {{0, 700}});
  ASSERT_TRUE(pool.submit(
      0, {job(1, 100, 200, 0.5, 1020), job(2, 100, 200, 0.5, 1000), job(3, 100, 200, 0.5, 1010)}));
  EXPECT_EQ(pool.take(0, 921), 2U);
  EXPECT_EQ(pool.take(0, 930), 3U);
  EXPECT_EQ(pool.take(0, 931), 1U);
}

// --- Step 2: stealing ---

TEST(Steal, OnlyIfTheJobEndsEarlier) {
  CorePool pool({kFast, kSlow});
  // Both on worker 0, ends 100 and 200; worker 1 would need until 237.
  ASSERT_TRUE(pool.submit(0, {job(0, 100, 200), job(1, 100, 200)}));
  EXPECT_EQ(pool.take(1, 0), std::nullopt) << "ends at 200 on either";
  ASSERT_EQ(pool.take(0, 0), 0U);
  pool.set_ratio(1, 0.99);
  EXPECT_EQ(pool.take(1, 0), 1U);
  EXPECT_EQ(pool.steals(), 1U);
}

TEST(Steal, FromAnOwnerThatIsLate) {
  CorePool pool({kSlow, kFast});
  pool.set_calendar(1, {{0, 500}});
  // Worker 0 ends them at 200 and 400, worker 1 not before 600.
  ASSERT_TRUE(pool.submit(0, {job(0, 100, 200), job(1, 100, 200)}));
  ASSERT_EQ(pool.take(0, 0), 0U);
  EXPECT_EQ(pool.take(0, 200), 1U);
  ASSERT_TRUE(pool.submit(200, {job(2, 100, 200)}));  // worker 1: 600, worker 0: 600
  // Its end at 600 has passed, but the owner has not started: the faster worker still wins.
  EXPECT_EQ(pool.take(1, 650), 2U);
}

TEST(Steal, TakesTheJobWithTheLatestEnd) {
  CorePool pool({kSlow, kSlow, kSlow});
  ASSERT_TRUE(pool.submit(0, {job(0, 0, 500), job(1, 0, 400), job(2, 0, 300)}));
  // Ends: 500 on worker 0, 437 on 1, 337 on 2; then 4 on worker 2 (637), 5 on 1 (837).
  ASSERT_TRUE(pool.submit(0, {job(4, 0, 300), job(5, 0, 400)}));
  ASSERT_EQ(pool.take(0, 0), 0U);
  EXPECT_EQ(pool.take(0, 50), 5U);
  EXPECT_EQ(pool.take(0, 60), 4U);
  // Of what is left, 1 ends at 437: taking it now would end at 461.
  EXPECT_EQ(pool.take(0, 61), std::nullopt);
  EXPECT_EQ(pool.pending(), 2U);
}

TEST(Steal, LooksAtEveryQueue) {
  CorePool pool({kFast, kSlow, kSlow});
  // Ends: 1000 on worker 0, which is done early; 837 on worker 1; 637 on worker 2.
  ASSERT_TRUE(pool.submit(0, {job(0, 1000, 9000), job(1, 900, 800), job(2, 300, 600)}));
  ASSERT_EQ(pool.take(0, 0), 0U);
  EXPECT_EQ(pool.take(0, 40), 2U) << "job 1 has the latest end, but would end at 940 here";
  EXPECT_EQ(pool.take(0, 40), std::nullopt);
  EXPECT_EQ(pool.pending(), 1U);
}

// Worker 1 has lost its CPU. Its job was to end at 137, so it is a wake-up late from 74 on.
TEST(Steal, AFrozenOwnerLosesItsJobToAWorkerOfTheSameSpeed) {
  CorePool pool({kSlow, kSlow});
  ASSERT_TRUE(pool.submit(0, {job(0, 0, 100), job(1, 0, 100)}));
  ASSERT_EQ(pool.take(0, 0), 0U);
  EXPECT_EQ(pool.take(0, 40), std::nullopt) << "140 is not before 137";
  EXPECT_EQ(pool.take(0, 73), std::nullopt);
  EXPECT_EQ(pool.take(0, 74), 1U);
  EXPECT_EQ(pool.steals(), 1U);
}

TEST(Steal, ASlowerWorkerHelpsOutUpToAQuarter) {
  for (const auto& [ratio, helps] : {std::pair{1.25, true}, std::pair{1.27, false}}) {
    CorePool pool({kSlow, kSlow});
    pool.set_ratio(0, ratio);
    ASSERT_TRUE(pool.submit(0, {job(0, 0, 100), job(1, 0, 100)}));
    ASSERT_EQ(pool.take(0, 0), 0U);
    EXPECT_EQ(pool.take(0, 73), std::nullopt);
    EXPECT_EQ(pool.take(0, 10'000).has_value(), helps) << ratio;
  }
}

TEST(Steal, ALateJobMustStillFit) {
  CorePool pool({kSlow, kSlow});
  pool.set_ratio(0, 1.2);
  ASSERT_TRUE(pool.submit(0, {job(0, 0, 100), job(1, 0, 100, 1, 200)}));
  ASSERT_EQ(pool.take(0, 0), 0U);
  EXPECT_EQ(pool.take(0, 81), std::nullopt) << "ends at 201 here, at 181 with its owner";
  EXPECT_EQ(pool.take(0, 80), 1U);
}

// --- The whole algorithm against the reference model ---

struct Draw {
  explicit Draw(uint32_t seed) : random(seed) {}
  int below(int n) { return static_cast<int>(random() % static_cast<uint32_t>(n)); }
  bool one_in(int n) { return below(n) == 0; }
  std::mt19937 random;
};

// Whole microseconds everywhere, so that both sides calculate exactly: 2 and 1 thousand cycles per
// us, durations in steps of 4 us, ratios in quarters.
std::vector<Core> draw_cores(Draw& draw) {
  std::vector<Core> cores;
  for (int i = 1 + draw.below(8); i > 0; --i) {
    cores.push_back(draw.one_in(3) ? Core{true, 2} : Core{false, 1});
  }
  return cores;
}
double draw_ratio(Draw& draw) { return 1 + 0.25 * draw.below(5); }
std::vector<Window> draw_calendar(Draw& draw, int now) {
  std::vector<Window> calendar;
  int time = now + draw.below(100) - 50;
  for (int i = draw.below(draw.one_in(4) ? 33 : 4); i > 0; --i) {
    const int begin = std::max(0, time) + 1 + draw.below(60);
    time = begin + 1 + draw.below(80);
    calendar.emplace_back(begin, time);
  }
  return calendar;
}
std::vector<Group> draw_groups(Draw& draw, int now) {
  std::vector<Group> groups;
  int ready = now;
  for (int i = 1 + draw.below(6); i > 0; --i) {
    ready += draw.one_in(3) ? draw.below(300) : draw.below(20);
    groups.push_back({static_cast<double>(ready), 8.0 * draw.below(20), 4.0 * draw.below(50),
                      static_cast<uint16_t>(draw.below(16))});
  }
  return groups;
}

struct Totals {
  size_t jobs = 0, steals = 0, declined = 0, late = 0;
};

// A machine in steps of 1 us: random submissions, calendars and speeds; workers that lose their CPU
// at random, wake up late and end early. Both pools see the same.
void run_machine(uint32_t seed, Totals& totals) {
  Draw draw(seed);
  const std::vector<Core> cores = draw_cores(draw);
  CheckedPool pool(cores);
  struct Worker {
    int busy_until = 0;     // with a job
    int blocked_until = 0;  // by other threads on its CPU
    bool asleep = true;
    int awake_at = 0;
    double ratio = 1;
  };
  std::vector<Worker> workers(cores.size());
  std::vector<Job> jobs;
  std::set<uint32_t> run;
  constexpr int kEnd = 4000;
  for (int now = 0; now < kEnd || pool.pending() != 0; ++now) {
    ASSERT_LT(now, 100'000) << "jobs never run";
    if (now < kEnd && draw.one_in(80)) {
      const auto worker = static_cast<size_t>(draw.below(static_cast<int>(cores.size())));
      pool.set_calendar(worker, draw_calendar(draw, now));
    }
    if (now < kEnd && draw.one_in(50)) {
      const std::vector<Group> groups = draw_groups(draw, now);
      static_cast<void>(pool.estimate(now, groups, draw.one_in(3)));
    }
    if (now < kEnd && draw.one_in(60) && pool.pending() < 60) {
      std::vector<Job> batch;
      const double p = 8.0 * draw.below(20);
      const double e = 4.0 * draw.below(50);
      const double deadline = draw.one_in(3) ? kNever : now + 20 + draw.below(400);
      for (int i = 1 + draw.below(16); i > 0; --i) {
        const bool same = !draw.one_in(6);
        const double jp = same ? p : 8.0 * draw.below(20);
        const double je = same ? e : 4.0 * draw.below(50);
        batch.push_back({static_cast<uint32_t>(jobs.size() + batch.size()), jp, je,
                         jp * 0.25 * draw.below(5), je * 0.25 * draw.below(5), deadline});
      }
      jobs.insert(jobs.end(), batch.begin(), batch.end());
      ASSERT_TRUE(pool.submit(now, batch));
      for (size_t w = 0; w < workers.size(); ++w) {
        if (workers[w].asleep) {
          workers[w].asleep = false;
          workers[w].awake_at = now + (w == 0 ? 0 : draw.below(60));
        }
      }
    }
    for (size_t w = 0; w < workers.size(); ++w) {
      Worker& worker = workers[w];
      if (worker.asleep || now < std::max(worker.awake_at, worker.blocked_until)) {
        continue;
      }
      if (draw.one_in(300)) {
        worker.blocked_until = now + draw.below(200);
        worker.busy_until += worker.busy_until > now ? worker.blocked_until - now : 0;
        continue;
      }
      if (now < worker.busy_until) {
        continue;
      }
      if (draw.one_in(20)) {
        worker.ratio = draw_ratio(draw);
        pool.set_ratio(w, worker.ratio);
      }
      const std::optional<uint32_t> id = pool.take(w, now);
      if (id) {
        ASSERT_TRUE(run.insert(*id).second) << "job " << *id << " ran twice";
        const Job& taken = jobs.at(*id);
        const double time = (cores[w].performance ? taken.p / 2 : taken.e) * worker.ratio /
                            (draw.one_in(4) ? 3 : 1);
        totals.late += now + time > taken.deadline ? 1 : 0;
        worker.busy_until = now + static_cast<int>(time);
      } else if (pool.pending() == 0) {
        pool.fall_asleep(w);
        worker.asleep = true;
      } else {
        ++totals.declined;
      }
      if (testing::Test::HasFailure()) {
        return;  // everything after the first difference differs
      }
    }
  }
  EXPECT_EQ(run.size(), jobs.size());
  totals.jobs += run.size();
  totals.steals += pool.steals();
}

TEST(Differential, EveryDecisionMatchesTheReferenceModel) {
  Totals totals;
  for (uint32_t seed = 1; seed <= 150; ++seed) {
    SCOPED_TRACE(seed);
    run_machine(seed, totals);
    if (HasFailure()) {
      return;
    }
  }
  std::printf("%zu jobs, %zu stolen, %zu looks without a job, %zu ended late\n", totals.jobs,
              totals.steals, totals.declined, totals.late);
  // The interesting branches were taken often enough.
  EXPECT_GT(totals.jobs, 30'000U);
  EXPECT_GT(totals.steals, 1000U);
  EXPECT_GT(totals.late, 1000U);
}

// The plan for two slots, the second one ready later, against the assignment itself: the same
// groups go to an empty pool when they are ready, and nothing is stolen or late.
TEST(Differential, EstimateEqualsTheAssignmentThatFollows) {
  for (uint32_t seed = 1; seed <= 3000; ++seed) {
    SCOPED_TRACE(seed);
    Draw draw(seed);
    const std::vector<Core> cores = draw_cores(draw);
    const auto prepare = [&](auto& pool, uint32_t pool_seed) {
      Draw again(pool_seed);
      for (size_t w = 0; w < cores.size(); ++w) {
        pool.set_ratio(w, draw_ratio(again));
        pool.set_calendar(w, draw_calendar(again, 0));
      }
    };
    std::vector<Group> groups = {
        {0, 8.0 * draw.below(20), 4.0 * draw.below(50), static_cast<uint16_t>(1 + draw.below(16))},
        {100.0 + draw.below(900), 8.0 * draw.below(20), 4.0 * draw.below(50),
         static_cast<uint16_t>(1 + draw.below(16))}};
    CorePool planned(cores);
    prepare(planned, seed);
    const std::vector<double> plan = planned.estimate(0, groups, false);
    // The plan has left no trace: submitting is the same with and without it.
    test::ReferencePool reference(cores);
    prepare(reference, seed);
    std::vector<double> assigned;
    for (const Group& g : groups) {
      const double now = g.ready;
      // Up to now every worker did what was assigned to it, and slept afterwards.
      for (size_t w = 0; w < cores.size(); ++w) {
        reference.run_until(w, now);
      }
      std::vector<Job> jobs(g.count);
      for (uint32_t i = 0; i < g.count; ++i) {
        jobs[i] = {i, g.p, g.e, g.p, g.e};
      }
      assigned.push_back(reference.submit_and_get_end(now, jobs));
    }
    EXPECT_EQ(plan, assigned);
    if (HasFailure()) {
      return;
    }
  }
}

}  // namespace
}  // namespace gstack
