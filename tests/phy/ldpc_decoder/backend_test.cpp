// The contract of LdpcDecoder, phy.md 4.1, with the threads of a WorkerPool. Costs and deadlines
// are chosen so far apart that the speed of the machine does not matter.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "common/arch/arch.h"
#include "common/buffer/notifier.h"
#include "common/exec/executor.h"
#include "common/exec/worker_pool.h"
#include "common/metrics/metrics.h"
#include "common/rt/guard.h"
#include "phy/ldpc/cpu/calibration.h"
#include "phy/ldpc/cpu/cpu_decoder.h"
#include "tests/common/rt_guard/require.h"
#include "tests/phy/ldpc_decoder/decoder_test_util.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {
namespace {

using test::Bits;
using test::code_of;
using test::SoftBuffer;

constexpr uint64_t kAllRows = (uint64_t{1} << 46) - 1;

// The same cost for every code.
struct Speed {
  uint32_t khz;
  float four, iteration;  // cycles of 4 iterations and of each one more

  LdpcCostModel model() const {
    const auto fit = [](float cycles) {
      return LdpcCostModel::Fit{.core = cycles, .per_row = 0, .per_edge = 0};
    };
    LdpcCostModel result{};
    for (auto& graph : result.cost) {
      graph.fill({.it4 = fit(four), .it8 = fit(four + 4 * iteration)});
    }
    return result;
  }
};

// So short that it has no influence on any decision.
constexpr Speed kFree{2'000'000, 20, 5};
// Costs in units of a millisecond, to be longer than anything that really happens.
constexpr Speed in_ms(float four, float iteration) { return {1000, 1000 * four, 1000 * iteration}; }
constexpr float kMinute = 60'000;

// Pool, decoder and the executor of the submitting thread, which is the test.
class Backend {
 public:
  explicit Backend(size_t workers, const Speed& speed = kFree)
      : Backend(std::vector<CoreClass>(workers, CoreClass::P), speed, speed) {}

  // One worker per element, all with the frequency of p.
  Backend(const std::vector<CoreClass>& cores, const Speed& p, const Speed& e)
      : executor_(static_cast<uint32_t>(cores.size()), wake_) {
    std::vector<rt::ThreadSpec> threads(cores.size());
    for (size_t i = 0; i < cores.size(); ++i) {
      // CPUs of nobody: the threads are not pinned.
      specs_.push_back({.cpu = static_cast<uint8_t>(240 + i), .core = cores[i], .khz = p.khz});
      threads[i].name = "test-ldpc/" + std::to_string(i);
    }
    pool_ = std::move(WorkerPool::create(specs_, threads, clock_).value());
    decoder_ = std::make_unique<CpuLdpcDecoder>(*pool_, specs_, clock_,
                                                LdpcCosts{.p = p.model(), .e = e.model()});
  }

  CpuLdpcDecoder& decoder() { return *decoder_; }
  WorkerPool& pool() { return *pool_; }
  SerialExecutor& executor() { return executor_; }
  std::span<const WorkerSpec> specs() const { return specs_; }
  uint64_t now() const { return static_cast<uint64_t>(clock_.now_ns()); }

  bool submit(LdpcJob& job) {
    const rt::RtScope scope;
    return decoder_->submit(job);
  }

  // Runs completions until `done` holds.
  template <class Condition>
  void run_until(const Condition& done) {
    while (!done()) {
      const uint32_t seen = wake_.prepare();
      if (executor_.run_pending() == 0 && !done()) {
        wake_.wait(seen);
      }
    }
  }

 private:
  SlotClock clock_{SlotClock::Mode::realtime, 23'040'000, 11'520, 0};
  std::vector<WorkerSpec> specs_;
  Notifier wake_{0};
  SerialExecutor executor_;
  // Before what its last completions still use.
  std::unique_ptr<WorkerPool> pool_;
  std::unique_ptr<CpuLdpcDecoder> decoder_;
};

// A job with everything it points to.
struct TestJob {
  static constexpr uint8_t kGuard = 0xA5;

  // blocks[i] is the soft buffer of code block i.
  TestJob(Backend& backend, const LdpcSegmentation& code,
          const std::vector<const SoftBuffer*>& blocks, uint8_t limit)
      : bytes(code.out_bits / size_t{8}), output(blocks.size() * (bytes + 1), kGuard) {
    test::describe(code, blocks.at(0)->rows, job);
    job.deadline_ns = UINT64_MAX;
    job.cancel.store(false);
    job.iteration_limit.store(limit);
    job.cbs_left.store(static_cast<uint8_t>(blocks.size()));
    for (size_t i = 0; i < blocks.size(); ++i) {
      job.cbs.push_back({blocks[i]->llr.data(), bits(i), CbStatus::NotDecoded, 0xFF});
    }
    job.completion = &backend.executor();
    job.on_done = [this](uint32_t producer) noexcept {
      ++completions;
      left_at_completion = job.cbs_left.load(std::memory_order_acquire);
      worker = producer;
    };
  }
  TestJob(const TestJob&) = delete;
  TestJob& operator=(const TestJob&) = delete;

  uint8_t* bits(size_t cb) { return output.data() + cb * (bytes + 1); }
  std::vector<uint8_t> block(size_t cb) { return {bits(cb), bits(cb) + bytes}; }

  const size_t bytes;
  std::vector<uint8_t> output;  // a guard byte behind every block
  LdpcJob job{};
  int completions = 0;
  uint8_t left_at_completion = 0xFF;
  uint32_t worker = 0xFF;
};

// Of what the scheduler of a busy machine may spoil. An iteration takes 100 times as long with
// tsan.
#if defined(__SANITIZE_THREAD__)
constexpr int kAttempts = 5;
#else
constexpr int kAttempts = 20;
#endif

const LdpcSegmentation kLarge = code_of(1, 384, 0, CbCrc::Crc24B);

// Decoding never succeeds.
const SoftBuffer& noise() {
  static const SoftBuffer buffer = [] {
    std::mt19937_64 random(1);
    SoftBuffer result(kLarge);
    std::generate(result.llr.begin(), result.llr.end(),
                  [&] { return static_cast<int8_t>(static_cast<int>(random() % 41) - 20); });
    result.rows = kAllRows;
    return result;
  }();
  return buffer;
}

struct Word {
  Word(const LdpcSegmentation& code, std::mt19937_64& random) : buffer(code) {
    const Bits info = test::random_info(random, code);
    bits = test::pack(test::slice(info, 0, code.out_bits));
    test::receive(code, test::encoded(code, info), 0, 2,
                  code.n_cb / 2U * 2U - code.filler_bits / 2 * 2, true, test::noiseless, buffer);
  }
  SoftBuffer buffer;
  std::vector<uint8_t> bits;
};

void run_alone(Backend& backend, TestJob& test) {
  ASSERT_TRUE(backend.submit(test.job));
  backend.run_until([&] { return test.completions != 0; });
}

// Occupies all workers, each with one task, until release().
class Blocker {
 public:
  explicit Blocker(Backend& backend) : workers_(backend.specs().size()) {
    for (size_t i = 0; i < workers_; ++i) {
      const bool taken = backend.pool().execute(
          [this](uint32_t) noexcept {
            running_.fetch_add(1);
            while (!released_.load()) {
              std::this_thread::yield();
            }
            running_.fetch_sub(1);
          },
          0);
      EXPECT_TRUE(taken);
    }
    while (running_.load() != workers_) {
      std::this_thread::yield();
    }
  }
  Blocker(const Blocker&) = delete;
  Blocker& operator=(const Blocker&) = delete;
  ~Blocker() {
    release();
    while (running_.load() != 0) {
      std::this_thread::yield();
    }
  }
  void release() { released_.store(true); }

 private:
  const size_t workers_;
  std::atomic<size_t> running_{0};
  std::atomic<bool> released_{false};
};

// --- Rules 1 and 2 -------------------------------------------------------------------------------

TEST(LdpcBackend, CompletesEveryJobOnce) {
  Backend backend(3);
  std::mt19937_64 random(1);
  for (const size_t blocks : {size_t{1}, size_t{5}, kMaxCb}) {
    std::vector<std::unique_ptr<Word>> words;
    std::vector<const SoftBuffer*> buffers;
    for (size_t i = 0; i < blocks; ++i) {
      words.push_back(std::make_unique<Word>(kLarge, random));
      buffers.push_back(&words.back()->buffer);
    }
    TestJob test(backend, kLarge, buffers, 8);
    run_alone(backend, test);
    EXPECT_EQ(test.left_at_completion, 0);
    EXPECT_LT(test.worker, 3);
    for (size_t i = 0; i < blocks; ++i) {
      EXPECT_EQ(test.job.cbs[i].status, CbStatus::Ok);
      EXPECT_LE(test.job.cbs[i].iterations, 4);
      EXPECT_EQ(test.block(i), words[i]->bits);
      EXPECT_EQ(test.bits(i)[test.bytes], TestJob::kGuard);  // not a byte more, no CRC24B
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    backend.executor().run_pending();
    EXPECT_EQ(test.completions, 1);
  }
}

// l1-ul gives a record to the next TB as soon as its completion runs. A worker that still touched
// it would spoil the counters of the new job; tsan sees the race itself.
TEST(LdpcBackend, LeavesAJobAloneAfterItsLastBlock) {
  constexpr size_t kRecords = 24;
  constexpr int kJobs = 6000;
  Backend backend(5);
  std::mt19937_64 random(2);
  const LdpcSegmentation code = code_of(2, 14, 4, CbCrc::Crc16);
  std::vector<std::unique_ptr<Word>> words;
  words.reserve(40);
  for (int i = 0; i < 40; ++i) {
    words.push_back(std::make_unique<Word>(code, random));
  }
  struct Record {
    LdpcJob job{};
    std::array<const Word*, kMaxCb> sent{};
    std::array<std::array<uint8_t, 32>, kMaxCb> bits{};
    bool busy = false;
  };
  const auto records = std::make_unique<std::array<Record, kRecords>>();
  int done = 0;
  int wrong = 0;
  const auto submit = [&](Record& record) {
    LdpcJob& job = record.job;
    const size_t blocks = random() % 5 + 1;
    test::describe(code, words[0]->buffer.rows, job);
    job.deadline_ns = UINT64_MAX;
    job.iteration_limit.store(8, std::memory_order_relaxed);
    job.cbs_left.store(static_cast<uint8_t>(blocks), std::memory_order_relaxed);
    job.cbs.clear();
    for (size_t i = 0; i < blocks; ++i) {
      record.sent.at(i) = words[random() % words.size()].get();
      job.cbs.push_back({record.sent.at(i)->buffer.llr.data(), record.bits.at(i).data(),
                         CbStatus::NotDecoded, 0});
    }
    job.completion = &backend.executor();
    job.on_done = [&done, &wrong, &record](uint32_t) noexcept {
      ++done;
      wrong += record.job.cbs_left.load(std::memory_order_acquire) == 0 ? 0 : 1;
      for (size_t i = 0; i < record.job.cbs.size(); ++i) {
        const std::vector<uint8_t>& expected = record.sent.at(i)->bits;
        wrong += record.job.cbs[i].status == CbStatus::Ok &&
                         std::equal(expected.begin(), expected.end(), record.bits.at(i).begin())
                     ? 0
                     : 1;
        record.bits.at(i).fill(0);
      }
      record.busy = false;
    };
    // Refused if a queue is full: while the machine gives its worker no time, the others take what
    // comes behind the first tasks there, but not their places.
    record.busy = backend.submit(job);
    return record.busy;
  };
  int submitted = 0;
  while (done < kJobs) {
    for (Record& record : *records) {
      if (!record.busy && submitted < kJobs && submit(record)) {
        ++submitted;
      }
    }
    backend.executor().run_pending();
  }
  EXPECT_EQ(done, kJobs);
  EXPECT_EQ(wrong, 0);
}

TEST(LdpcBackend, RefusesWhatItHasNoRoomFor) {
  Backend backend(1);
  std::mt19937_64 random(3);
  const LdpcSegmentation code = code_of(2, 14, 4, CbCrc::Crc16);
  const Word word(code, random);
  const std::vector<const SoftBuffer*> one = {&word.buffer};
  const std::vector<const SoftBuffer*> sixteen(kMaxCb, &word.buffer);

  // The process has one counter for all decoders.
  const metrics::Counter& rejected = metrics::counter("pool_reject");
  const uint64_t before = rejected.value();

  // More jobs than l1-ul has records.
  std::vector<std::unique_ptr<TestJob>> jobs;
  {
    const Blocker blocker(backend);
    for (size_t i = 0; i < kMaxLdpcJobs; ++i) {
      jobs.push_back(std::make_unique<TestJob>(backend, code, one, 8));
      ASSERT_TRUE(backend.submit(jobs.back()->job)) << i;
    }
    TestJob refused(backend, code, one, 8);
    EXPECT_FALSE(backend.submit(refused.job));
    EXPECT_EQ(refused.job.cbs_left.load(), 1);
    EXPECT_EQ(rejected.value(), before + 1);
  }
  const auto all_done = [&] {
    return std::all_of(jobs.begin(), jobs.end(), [](const auto& j) { return j->completions == 1; });
  };
  backend.run_until(all_done);

  // More code blocks than the queue of the only worker holds. Nothing of the refused job runs.
  jobs.clear();
  {
    const Blocker blocker(backend);
    for (size_t i = 0; i < WorkerPool::kQueueDepth / kMaxCb; ++i) {
      jobs.push_back(std::make_unique<TestJob>(backend, code, sixteen, 8));
      ASSERT_TRUE(backend.submit(jobs.back()->job)) << i;
    }
    TestJob refused(backend, code, one, 8);
    for (size_t i = 0; i < 2 * kMaxLdpcJobs; ++i) {  // none of them uses up an entry
      EXPECT_FALSE(backend.submit(refused.job));
    }
    EXPECT_EQ(rejected.value(), before + 1 + 2 * kMaxLdpcJobs);
  }
  backend.run_until(all_done);
  TestJob next(backend, code, sixteen, 8);
  run_alone(backend, next);
  EXPECT_EQ(next.job.cbs[15].status, CbStatus::Ok);
}

// --- Rule 3: the deadline, phy.md 5.4 rule 5 -----------------------------------------------------

struct Ending {
  CbStatus status;
  int iterations;
};

// Noise with this much time left.
Ending decode_noise(Backend& backend, int64_t left_ns, uint8_t limit) {
  TestJob test(backend, kLarge, {&noise()}, limit);
  test.job.deadline_ns = static_cast<uint64_t>(static_cast<int64_t>(backend.now()) + left_ns);
  EXPECT_TRUE(backend.submit(test.job));
  backend.run_until([&] { return test.completions != 0; });
  EXPECT_EQ(test.completions, 1);
  return {test.job.cbs[0].status, test.job.cbs[0].iterations};
}

constexpr int64_t kMinuteNs = 60 * int64_t{1'000'000'000};

TEST(LdpcBackend, StartsOnlyWhatCanEndInTime) {
  {
    Backend backend(2);
    const Ending late = decode_noise(backend, -1, 8);
    EXPECT_EQ(late.status, CbStatus::NotDecoded);
    EXPECT_EQ(late.iterations, 0);
  }
  {  // 4 iterations do not fit
    Backend backend(2, in_ms(3 * kMinute, 1));
    const Ending slow = decode_noise(backend, kMinuteNs, 8);
    EXPECT_EQ(slow.status, CbStatus::NotDecoded);
    EXPECT_EQ(slow.iterations, 0);
  }
  {  // 4 fit, the 8 of the limit do not: it starts, and then turns out to be faster
    Backend backend(2, in_ms(kMinute / 2, kMinute / 6));
    const Ending fast = decode_noise(backend, kMinuteNs, 8);
    EXPECT_EQ(fast.status, CbStatus::CrcFail);
    EXPECT_EQ(fast.iterations, 8);
  }
}

TEST(LdpcBackend, StopsBeforeAnIterationThatWouldEndLate) {
  {  // by the model: one more takes ten minutes
    Backend backend(2, in_ms(1, 10 * kMinute));
    const Ending model = decode_noise(backend, kMinuteNs, 8);
    EXPECT_EQ(model.status, CbStatus::NotDecoded);
    EXPECT_EQ(model.iterations, 1);
  }
  {  // by its own shortest iteration, whatever the model promises: 255 take longer than 200 us
    Backend backend(2);
    int64_t left_ns = 200'000;
    Ending own = decode_noise(backend, left_ns, 255);
    while (own.iterations == 0) {  // the machine was busy
      left_ns *= 2;
      ASSERT_LT(left_ns, kMinuteNs);
      own = decode_noise(backend, left_ns, 255);
    }
    EXPECT_EQ(own.status, CbStatus::NotDecoded);
    EXPECT_LT(own.iterations, 255);
  }
}

// The model is far too fast and nothing has been learned yet: the first block still ends before its
// deadline and not one iteration later.
TEST(LdpcBackend, EndsInTimeOnACoreOfUnknownSpeed) {
  // Time for some 30 iterations, whatever the build.
  Backend probe(1, {2'000'000, 800, 200});  // 100 ns per iteration
  decode_noise(probe, INT64_MAX / 2, 8);
  const double iteration_ns = 100 * probe.decoder().cycle_ratio(0);
  const auto left_ns = static_cast<uint64_t>(30 * iteration_ns);
  int in_time = 0;
  for (int attempt = 0; attempt < kAttempts; ++attempt) {
    Backend backend(1);
    InlineExecutor at_once;
    std::atomic<uint64_t> ended{0};
    TestJob test(backend, kLarge, {&noise()}, 255);
    test.job.completion = &at_once;
    test.job.on_done = [&ended, &backend](uint32_t) noexcept { ended.store(backend.now()); };
    test.job.deadline_ns = backend.now() + left_ns;
    ASSERT_TRUE(backend.submit(test.job));
    while (ended.load() == 0) {
      std::this_thread::yield();
    }
    EXPECT_LT(test.job.cbs[0].iterations, 255);
    in_time += test.job.cbs[0].iterations > 0 && ended.load() <= test.job.deadline_ns ? 1 : 0;
  }
  EXPECT_GT(in_time, 0);
}

// The ratio of a core that is slower than its model counts for the next block.
TEST(LdpcBackend, LearnsTheSpeedOfItsWorkers) {
  // One iteration of 100 ns: far less than any machine needs for 316 * 384 messages.
  Backend backend(1, {2'000'000, 800, 200});
  EXPECT_EQ(backend.decoder().cycle_ratio(0), 1);
  // A single iteration may have been interrupted: it does not make the core a slow one. Of two, one
  // may.
  EXPECT_EQ(decode_noise(backend, INT64_MAX / 2, 1).iterations, 1);
  EXPECT_EQ(backend.decoder().cycle_ratio(0), 1);
  EXPECT_EQ(decode_noise(backend, INT64_MAX / 2, 2).iterations, 2);
  EXPECT_GT(backend.decoder().cycle_ratio(0), 10);
  EXPECT_EQ(decode_noise(backend, INT64_MAX / 2, 8).iterations, 8);
  const double slow = backend.decoder().cycle_ratio(0);
  const metrics::Gauge& metric =
      metrics::gauge("ldpc_cycle_ratio", std::to_string(backend.specs()[0].cpu));
  EXPECT_EQ(metric.value(), slow);
  std::printf("an iteration takes %.1f us\n", slow / 10);
  EXPECT_GT(slow, 10);
// So long a cancelled block may still run (phy.md 4.1, rule 4). Not for the scalar kernels, which
// are all that arm64 has until its own come: one iteration takes 490 us there. Nor for a build
// without optimization (coverage), where every vector goes through memory.
#if defined(__x86_64__) && defined(__OPTIMIZE__) && !defined(__SANITIZE_ADDRESS__) && \
    !defined(__SANITIZE_THREAD__)
  EXPECT_LT(slow / 10, 300);
#endif

  // A fast block (4 rows instead of 46) lowers it by a sixteenth of the difference only.
  SoftBuffer core = noise();
  core.rows = kCoreRows;
  TestJob test(backend, kLarge, {&core}, 8);
  run_alone(backend, test);
  const double after = backend.decoder().cycle_ratio(0);
  EXPECT_GE(after, slow * 15 / 16);

  // The planner sees it: 14 blocks of 800 ns fit into 1 ms at the speed of the model only.
  UlPlanSlot slot{};
  slot.deadline_ns = backend.now() + 1'000'000;
  slot.accepted = 1;
  slot.limit = 8;
  slot.tbs.push_back({.ready_ns = 0,
                      .active_rows = kAllRows,
                      .lifting_size = 384,
                      .base_graph = 1,
                      .n_cb = kMaxCb});
  EXPECT_FALSE(backend.decoder().fits({&slot, 1}, true));
  // Rule 5 as well: there is time for three iterations at the speed of the core, and 4 take 400 ns
  // by the model. More than once, because the worker may also wake up too late to begin.
  const auto left_ns = static_cast<int64_t>(300 * after);
  for (int attempt = 0; attempt < kAttempts; ++attempt) {
    const Ending ending = decode_noise(backend, left_ns, 8);
    ASSERT_EQ(ending.status, CbStatus::NotDecoded);
    ASSERT_EQ(ending.iterations, 0);
  }
}

// Then the worker is in the middle of its next block: 150 iterations take several milliseconds. If
// the machine gives the test or the worker no time, it may also be before or behind that block.
void wait_until_the_second_block_runs(const LdpcJob& job) {
  while (job.cbs_left.load(std::memory_order_acquire) == job.cbs.size()) {
    std::this_thread::yield();
  }
  std::this_thread::sleep_for(std::chrono::microseconds(500));
}

// --- P and E cores
// ---------------------------------------------------------------------------------

constexpr float kSecond = 1000;  // for in_ms()

// Work of ten minutes for worker 0, a P core: it does nothing else until release().
class BusyWorker {
 public:
  explicit BusyWorker(Backend& backend) {
    const PoolTask task{.fn =
                            [this](uint32_t worker) noexcept {
                              worker_.store(worker);
                              while (!released_.load()) {
                                std::this_thread::yield();
                              }
                              ended_.store(true);
                            },
                        .cycles_p = static_cast<uint32_t>(10 * kMinute * 1000),
                        .cycles_e = UINT32_MAX,
                        .min_cycles_p = 0,
                        .min_cycles_e = 0};
    EXPECT_TRUE(backend.pool().submit({&task, 1}));
    while (worker_.load() == UINT32_MAX) {
      std::this_thread::yield();
    }
    EXPECT_EQ(worker_.load(), 0);
  }
  BusyWorker(const BusyWorker&) = delete;
  BusyWorker& operator=(const BusyWorker&) = delete;
  ~BusyWorker() {
    release();
    while (!ended_.load()) {
      std::this_thread::yield();
    }
  }
  void release() { released_.store(true); }

 private:
  std::atomic<uint32_t> worker_{UINT32_MAX};
  std::atomic<bool> released_{false}, ended_{false};
};

constexpr uint32_t kP = 0, kE = 1;  // the workers of kBothCores
const std::vector<CoreClass> kBothCores = {CoreClass::P, CoreClass::E};

// The pool gets the costs of either class. Both cores have the time, but a block goes to the one
// that ends it first, and none of its size is worth stealing for the other.
TEST(LdpcBackend, EveryClassHasItsOwnCosts) {
  constexpr Speed kFast = in_ms(1, 1);
  constexpr Speed kSlow = in_ms(20 * kSecond, 5 * kSecond);
  for (const bool e_is_fast : {false, true}) {
    Backend backend(kBothCores, e_is_fast ? kSlow : kFast, e_is_fast ? kFast : kSlow);
    for (int block = 0; block < 20; ++block) {
      TestJob test(backend, kLarge, {&noise()}, 8);
      test.job.deadline_ns = backend.now() + static_cast<uint64_t>(kMinuteNs);
      run_alone(backend, test);
      EXPECT_EQ(test.worker, e_is_fast ? kE : kP);
      EXPECT_EQ(test.job.cbs[0].iterations, 8);
    }
  }
  // The worker counts with the model of its class as well: nothing else could take this block.
  Backend backend({CoreClass::E}, kFast, in_ms(10 * kMinute, kMinute));
  const Ending slow = decode_noise(backend, kMinuteNs, 8);
  EXPECT_EQ(slow.status, CbStatus::NotDecoded);
  EXPECT_EQ(slow.iterations, 0);
}

// Worker loop of phy.md 5.4, step 1: a block fits if 4 iterations do. The free E core has time for
// 4 (40 s of 60), not for 8 (80 s); the P core would have it for 8, but works.
TEST(LdpcBackend, AWorkerTakesWhatFitsWithFourIterations) {
  Backend backend(kBothCores, in_ms(10 * kSecond, 2.5F * kSecond),
                  in_ms(40 * kSecond, 10 * kSecond));
  BusyWorker busy(backend);
  TestJob test(backend, kLarge, {&noise()}, 8);
  test.job.deadline_ns = backend.now() + static_cast<uint64_t>(kMinuteNs);
  ASSERT_TRUE(backend.submit(test.job));
  // The P core gets it only if the E core has not taken it for so long.
  const uint64_t patience = backend.now() + 5'000'000'000;
  while (test.job.cbs_left.load(std::memory_order_acquire) != 0 && backend.now() < patience) {
    std::this_thread::yield();
  }
  busy.release();
  backend.run_until([&] { return test.completions != 0; });
  EXPECT_EQ(test.worker, kE);
  EXPECT_EQ(test.job.cbs[0].status, CbStatus::CrcFail);
}

// The other case of step 1: not even 4 iterations fit on the E core (80 s of 60), which leaves the
// block to the P core, although that one is still at work.
TEST(LdpcBackend, AWorkerLeavesWhatFitsElsewhere) {
  Backend backend(kBothCores, in_ms(10 * kSecond, 2.5F * kSecond),
                  in_ms(80 * kSecond, 20 * kSecond));
  BusyWorker busy(backend);
  TestJob test(backend, kLarge, {&noise()}, 8);
  test.job.deadline_ns = backend.now() + static_cast<uint64_t>(kMinuteNs);
  ASSERT_TRUE(backend.submit(test.job));
  std::this_thread::sleep_for(std::chrono::milliseconds(50));  // enough for the E core to look
  EXPECT_EQ(test.job.cbs_left.load(std::memory_order_acquire), 1);
  busy.release();
  backend.run_until([&] { return test.completions != 0; });
  EXPECT_EQ(test.worker, kP);
  EXPECT_EQ(test.job.cbs[0].status, CbStatus::CrcFail);
}

// `alone` leaves out what the workers have to do before.
TEST(LdpcBackend, PlansASlotThatIsAlone) {
  Backend backend(1, in_ms(10 * kSecond, 2.5F * kSecond));
  const BusyWorker busy(backend);
  UlPlanSlot slot{};
  slot.deadline_ns = backend.now() + static_cast<uint64_t>(kMinuteNs);
  slot.accepted = 1;
  slot.limit = 8;
  slot.tbs.push_back(
      {.ready_ns = 0, .active_rows = kAllRows, .lifting_size = 384, .base_graph = 1, .n_cb = 2});
  EXPECT_TRUE(backend.decoder().fits({&slot, 1}, true));    // 40 s
  EXPECT_FALSE(backend.decoder().fits({&slot, 1}, false));  // behind 10 minutes
}

// --- Rule 4: cancellation ------------------------------------------------------------------------

// How long that takes is a matter of one iteration; see LearnsTheSpeedOfItsWorkers.
TEST(LdpcBackend, ACancelledBlockDoesNotBeginAnotherIteration) {
  constexpr size_t kWorkers = 2;
  Backend backend(kWorkers);
  size_t interrupted = 0;
  size_t never_started = 0;
  for (int attempt = 0; attempt < kAttempts; ++attempt) {
    TestJob test(backend, kLarge, std::vector<const SoftBuffer*>(kMaxCb, &noise()), 255);
    ASSERT_TRUE(backend.submit(test.job));
    wait_until_the_second_block_runs(test.job);  // and the others wait
    test.job.cancel.store(true, std::memory_order_release);
    backend.run_until([&] { return test.completions != 0; });
    EXPECT_EQ(test.completions, 1);
    size_t running = 0;
    for (const LdpcCodeBlock& block : test.job.cbs) {
      const bool ended_before = block.iterations == 255;
      EXPECT_EQ(block.status, ended_before ? CbStatus::CrcFail : CbStatus::NotDecoded);
      running += !ended_before && block.iterations > 0 ? 1 : 0;
      never_started += block.iterations == 0 ? 1 : 0;
    }
    EXPECT_LE(running, kWorkers);
    interrupted += running;
  }
  EXPECT_GT(interrupted, 0);
  EXPECT_GT(never_started, 0);

  TestJob before(backend, kLarge, {&noise(), &noise()}, 8);
  before.job.cancel.store(true);
  run_alone(backend, before);
  for (const LdpcCodeBlock& block : before.job.cbs) {
    EXPECT_EQ(block.status, CbStatus::NotDecoded);
    EXPECT_EQ(block.iterations, 0);
  }
}

// --- Rule 7: a rising limit ----------------------------------------------------------------------

TEST(LdpcBackend, ARunningBlockFollowsTheRaisedLimit) {
  Backend backend(1);
  int raised = 0;
  for (int attempt = 0; attempt < kAttempts; ++attempt) {
    TestJob test(backend, kLarge, {&noise(), &noise(), &noise()}, 150);
    ASSERT_TRUE(backend.submit(test.job));
    wait_until_the_second_block_runs(test.job);
    test.job.iteration_limit.store(250, std::memory_order_release);
    backend.run_until([&] { return test.completions != 0; });
    // One that has ended does not begin again. Those behind it take the new limit, also the running
    // one if the store came in time.
    EXPECT_EQ(test.job.cbs[0].iterations, 150);
    for (const LdpcCodeBlock& block : test.job.cbs) {
      EXPECT_EQ(block.status, CbStatus::CrcFail);
      EXPECT_TRUE(block.iterations == 150 || block.iterations == 250) << int{block.iterations};
    }
    EXPECT_GE(test.job.cbs[2].iterations, test.job.cbs[1].iterations);
    raised += test.job.cbs[1].iterations == 250 ? 1 : 0;
  }
  EXPECT_GE(raised, kAttempts / 4);  // more than the few that began after the store
}

// --- Opening -------------------------------------------------------------------------------------

TEST(LdpcBackend, RefusesTheBackEndOfAnotherMachine) {
  const SlotClock clock(SlotClock::Mode::stepped, 1'000'000'000, 500'000, 0);
  const auto pool = std::move(WorkerPool::create({}, {}, clock).value());
  EXPECT_TRUE(CpuLdpcDecoder::create("", *pool, {}, clock));
  EXPECT_FALSE(CpuLdpcDecoder::create("cuda", *pool, {}, clock));
  const bool avx2 = arch::cpu_features().avx2;
  EXPECT_EQ(static_cast<bool>(CpuLdpcDecoder::create("avx2", *pool, {}, clock)), avx2);
  EXPECT_EQ(static_cast<bool>(CpuLdpcDecoder::create("neon", *pool, {}, clock)), !avx2);
}

// Both classes, on threads without a CPU of their own: only the order of the costs is certain.
TEST(LdpcBackend, MeasuresItsCosts) {
  Backend backend(2);
  std::vector<WorkerSpec> specs(backend.specs().begin(), backend.specs().end());
  specs[1].core = CoreClass::E;
  const SlotClock clock(SlotClock::Mode::realtime, 23'040'000, 11'520, 0);
  const auto created = CpuLdpcDecoder::create("", backend.pool(), specs, clock);
  ASSERT_TRUE(created);
  const LdpcCosts& costs = created.value()->costs();
  for (const LdpcCostModel* model : {&costs.p, &costs.e}) {
    for (const uint8_t base_graph : {uint8_t{1}, uint8_t{2}}) {
      for (const uint16_t z : {uint16_t{384}, uint16_t{208}, uint16_t{64}}) {
        const uint8_t index = lifting_index(z);
        const std::array<uint64_t, kCostRowSets> sets = cost_row_sets(base_graph);
        const uint32_t core4 = model->cycles(base_graph, index, sets[0], 4);
        const uint32_t core8 = model->cycles(base_graph, index, sets[0], 8);
        const uint32_t all8 = model->cycles(base_graph, index, sets[2], 8);
        EXPECT_GT(core4, 0);
        EXPECT_GT(core8, core4);
        EXPECT_GT(all8, core8);
      }
    }
  }
  EXPECT_GT(created.value()->slowdown(), 0);
  std::printf("base graph 1, Z_c = 384, 46 rows, 8 iterations: %u cycles at %u MHz\n",
              costs.p.cycles(1, lifting_index(384), kAllRows, 8), specs[0].khz / 1000);
}

}  // namespace
}  // namespace gstack::phy
