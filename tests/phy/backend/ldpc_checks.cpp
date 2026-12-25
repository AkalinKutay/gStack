// The rows for LdpcDecoder, plan_ul and raise_ul of docs/phy.md 8.2. The codewords and the LLRs are
// those of tests/vectors; the circular buffer is filled here, bit by bit.

#include "tests/phy/backend/ldpc_checks.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <memory>
#include <new>
#include <optional>
#include <random>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include "common/buffer/notifier.h"
#include "common/types.h"
#include "phy/ldpc/ul_plan.h"
#include "tests/vectors/io/vector_file.h"

namespace gstack::phy::backend {
namespace {

using vectors::Case;
using vectors::VectorFile;

constexpr uint8_t kIterations = 8;  // docs/phy.md 4.1
constexpr uint8_t kGuard = 0xA5;

template <class T>
T number(const Case& c, const char* name) {
  return static_cast<T>(c[name].integer());
}

constexpr uint32_t graph_rows(uint8_t base_graph) { return base_graph == 1 ? 46 : 42; }
// Of the circular buffer, which begins behind the two columns that are never sent.
constexpr uint32_t buffer_columns(uint8_t base_graph) { return base_graph == 1 ? 66 : 50; }

// --- Circular buffer -----------------------------------------------------------------------------

struct Code {
  uint8_t base_graph;
  uint16_t z, n_cb;
  uint16_t filler;
  uint16_t info_bits;  // K'
  CbCrc crc;
  uint32_t null_begin, null_end;

  uint16_t out_bits() const {  // docs/phy.md 4.1, "CB CRC'si ve yazılan bitler"
    return static_cast<uint16_t>(crc == CbCrc::Crc24B ? info_bits - 24 : info_bits);
  }
};

CbCrc crc_of(const Case& c) {
  if (c["crc_length"].integer() == 16) {
    return CbCrc::Crc16;
  }
  // l1/ldpc.vec names the CRC, decoders/ldpc_decode.vec has its polynomial (TS 38.212 5.1).
  const vectors::Field* const polynomial = c.find("crc_poly");
  const bool is_a =
      polynomial != nullptr ? polynomial->integer() == 0x864CFB : c["is_crc24a"].integer() != 0;
  return is_a ? CbCrc::Crc24A : CbCrc::Crc24B;
}

Code code_of(const Case& c, uint16_t n_cb = 0) {
  const auto base_graph = number<uint8_t>(c, "base_graph");
  const auto z = number<uint16_t>(c, "z");
  const uint32_t columns = buffer_columns(base_graph);
  return {.base_graph = base_graph,
          .z = z,
          .n_cb = n_cb != 0 ? n_cb : static_cast<uint16_t>(columns * z),
          .filler = number<uint16_t>(c, "filler"),
          .info_bits = static_cast<uint16_t>(c["info"].shape().back()),
          .crc = crc_of(c),
          .null_begin = number<uint32_t>(c, "null_begin"),
          .null_end = number<uint32_t>(c, "null_end")};
}

// Soft bits of one code block over several transmissions, TS 38.212 V17.13.0 5.4.2.1.
class SoftBuffer {
 public:
  explicit SoftBuffer(const Code& code) : code_(code), llr_(code.n_cb), received_(code.n_cb) {}

  // Positions that a transmission of e bits runs through, in the order of transmission.
  std::vector<uint32_t> positions(uint32_t rv, uint32_t e) const {
    constexpr std::array<std::array<uint32_t, 4>, 2> kStart = {{{0, 17, 33, 56}, {0, 13, 25, 43}}};
    const uint32_t columns = buffer_columns(code_.base_graph);
    uint32_t at =
        kStart.at(code_.base_graph - 1U).at(rv) * code_.n_cb / (columns * code_.z) * code_.z;
    std::vector<uint32_t> result;
    while (result.size() < e) {
      if (at < code_.null_begin || at >= code_.null_end) {
        result.push_back(at);
      }
      at = (at + 1) % code_.n_cb;
    }
    return result;
  }

  void add(uint32_t position, int32_t llr) {
    llr_[position] = static_cast<int8_t>(std::clamp(int32_t{llr_[position]} + llr, -127, 127));
    received_[position] = true;
  }

  // All positions at once: the values times scale.
  void assign(std::span<const float> values, float scale) {
    std::ranges::transform(values, llr_.begin(), [scale](float value) {
      return static_cast<int8_t>(std::lrint(std::clamp(scale * value, -127.0F, 127.0F)));
    });
  }

  const int8_t* llr() const noexcept { return llr_.data(); }

  // docs/phy.md 4.1: the core rows and every other one whose parity column got a bit.
  uint64_t active_rows() const {
    uint64_t rows = 0xF;
    const uint32_t first_parity = code_.base_graph == 1 ? 20 : 8;
    for (uint32_t row = 4; row < graph_rows(code_.base_graph); ++row) {
      const uint32_t begin = (first_parity + row) * code_.z;
      for (uint32_t i = begin; i < begin + code_.z && i < code_.n_cb; ++i) {
        rows |= received_[i] ? uint64_t{1} << row : 0;
      }
    }
    return rows;
  }
  uint64_t all_rows() const { return (uint64_t{1} << graph_rows(code_.base_graph)) - 1; }

 private:
  Code code_;
  AlignedVector<int8_t> llr_;
  std::vector<bool> received_;
};

// --- Jobs ----------------------------------------------------------------------------------------

using Clock = std::chrono::steady_clock;

void spin(Clock::duration time) {
  const auto end = Clock::now() + time;
  while (Clock::now() < end) {
    std::this_thread::yield();
  }
}

// Runs the completions of a decoder in the thread that submits. The decoder ends first.
//
// linger: how long a worker stays in execute() when the submitter has its task already. The job may
// belong to somebody else by then (docs/phy.md 4.1): what a decoder does to it afterwards comes so
// late that the test sees it.
class Completions final : public Executor {
 public:
  explicit Completions(size_t workers, Clock::duration linger = {})
      : linger_(workers == 0 ? Clock::duration{} : linger),
        n_producers_(static_cast<uint32_t>(std::max<size_t>(workers, 1))),
        executor_(n_producers_, wake_) {}
  ~Completions() override {
    EXPECT_FALSE(has_wrong_producer_.load()) << "two threads complete with the same number";
  }

  Executor& executor() { return *this; }
  // When a worker completed the last job, as the worker sees it.
  Clock::time_point last_end() const { return last_end_.load(); }

  bool execute(Task task, uint32_t producer) noexcept override {
    last_end_.store(Clock::now());
    const auto self = std::this_thread::get_id();
    auto owner = std::thread::id();
    if (producer >= n_producers_ ||
        (!owners_.at(producer).compare_exchange_strong(owner, self) && owner != self)) {
      // In the ring of another thread it could be lost.
      has_wrong_producer_.store(true);
      const SpinLock lock(stray_lock_);
      return stray_.try_push_back(task);
    }
    const uint64_t before = runs_.load();
    const bool is_taken = executor_.execute(task, producer);
    if (linger_ != Clock::duration{}) {
      for (const auto end = Clock::now() + 10 * linger_;
           runs_.load() == before && Clock::now() < end;) {
        std::this_thread::yield();
      }
      spin(linger_);
    }
    return is_taken;
  }

  size_t run() {
    size_t count = executor_.run_pending();
    StaticVector<Task, kMaxLdpcJobs> stray;
    {
      const SpinLock lock(stray_lock_);
      stray = stray_;
      stray_.clear();
    }
    for (Task& task : stray) {
      task(0);
      ++count;
    }
    runs_.fetch_add(count != 0 ? 1 : 0);
    return count;
  }

  // false: nothing has happened for so long that nothing will. running: a job whose code blocks
  // show that the decoder is at work.
  template <class Condition>
  bool run_until(const Condition& done, const LdpcJob* running = nullptr) {
    auto last = Clock::now();
    uint8_t left = 0;
    while (!done()) {
      const uint8_t left_before = left;
      left = running == nullptr ? uint8_t{0} : running->cbs_left.load(std::memory_order_acquire);
      if (run() != 0 || left != left_before) {
        last = Clock::now();
      } else if (Clock::now() - last > std::chrono::seconds(60)) {
        return false;
      } else {
        std::this_thread::yield();
      }
    }
    return true;
  }

 private:
  const Clock::duration linger_;
  const uint32_t n_producers_;
  Notifier wake_{0};
  SerialExecutor executor_;
  std::array<std::atomic<std::thread::id>, SerialExecutor::kMaxProducers> owners_{};
  std::atomic<bool> has_wrong_producer_{false};
  std::atomic<uint64_t> runs_{0};
  std::atomic<Clock::time_point> last_end_{};
  // The workers must not wait in the kernel (docs/platform.md 8.2).
  class SpinLock {
   public:
    explicit SpinLock(std::atomic_flag& flag) : flag_(flag) {
      while (flag_.test_and_set(std::memory_order_acquire)) {
      }
    }
    ~SpinLock() { flag_.clear(std::memory_order_release); }
    SpinLock(const SpinLock&) = delete;
    SpinLock& operator=(const SpinLock&) = delete;

   private:
    std::atomic_flag& flag_;
  };
  std::atomic_flag stray_lock_ = ATOMIC_FLAG_INIT;
  StaticVector<Task, kMaxLdpcJobs> stray_;
};

// A job with everything it points to. The memory between the blocks of bits shows writes beyond
// them.
struct TestJob {
  TestJob(Completions& completions, const Code& code, const std::vector<const SoftBuffer*>& blocks,
          uint64_t active_rows, uint8_t limit)
      : bytes(code.out_bits() / size_t{8}), output(blocks.size() * (bytes + 1) + 1, kGuard) {
    job.base_graph = code.base_graph;
    job.lifting_size = code.z;
    job.n_cb = code.n_cb;
    job.info_bits = code.info_bits;
    job.filler_bits = code.filler;
    job.out_bits = code.out_bits();
    job.active_rows = active_rows;
    job.crc = code.crc;
    job.deadline_ns = UINT64_MAX;
    job.cancel.store(false);
    job.iteration_limit.store(limit);
    job.cbs_left.store(static_cast<uint8_t>(blocks.size()));
    for (size_t i = 0; i < blocks.size(); ++i) {
      job.cbs.push_back({.llr = blocks[i]->llr(),
                         .bits = bits(i),
                         .status = CbStatus::NotDecoded,
                         .iterations = 0});
    }
    job.completion = &completions.executor();
    job.on_done = [this](uint32_t) noexcept { ++done; };
  }
  TestJob(const TestJob&) = delete;
  TestJob& operator=(const TestJob&) = delete;

  uint8_t* bits(size_t cb) { return output.data() + 1 + cb * (bytes + 1); }
  std::vector<uint8_t> block(size_t cb) { return {bits(cb), bits(cb) + bytes}; }
  void expect_nothing_beyond() const {
    for (size_t i = 0; i < output.size(); i += bytes + 1) {
      EXPECT_EQ(output[i], kGuard) << "a write beyond a block of bits";
    }
  }

  size_t bytes;
  std::vector<uint8_t> output;
  LdpcJob job{};
  int done = 0;
};

std::vector<uint8_t> first_bytes(const Case& c, size_t word, size_t count) {
  const std::span<const uint8_t> packed = c["info"].packed_bits();
  const size_t row = (c["info"].shape().back() + 7) / 8;
  const auto begin = packed.begin() + static_cast<ptrdiff_t>(word * row);
  return {begin, begin + static_cast<ptrdiff_t>(count)};
}

void finish(LdpcSetup& setup, Completions& completions, TestJob& test) {
  if (!setup.decoder().submit(test.job)) {
    throw std::runtime_error("an empty decoder has refused a job");
  }
  if (!completions.run_until([&] { return test.done != 0; }, &test.job)) {
    throw std::runtime_error("no completion");
  }
}

// --- Codewords without noise ---------------------------------------------------------------------

// Every lifting size of both base graphs, with RV 0 alone and with one, two and three
// retransmissions, for the whole buffer and for a limited one (LBRM).
void codewords_of_all_sizes(const LdpcFactory& factory) {
  constexpr std::array<uint32_t, 4> kVersions = {0, 2, 3, 1};
  constexpr int32_t kStrong = 40;  // 10 ln units
  Completions completions(0);
  const std::unique_ptr<LdpcSetup> setup = factory.make(0);
  const VectorFile file = VectorFile::open("l1/ldpc.vec");
  size_t codes = 0;
  for (const Case& c : file.cases()) {
    if (c.name().substr(0, 6) != "sizes/") {
      continue;
    }
    ++codes;
    const std::vector<uint8_t> d = c["d"].unpack_bits();
    const Code whole = code_of(c);
    // Above the smallest N_cb of docs/phy.md 2.3, and in the middle of a column.
    const auto limit = static_cast<uint16_t>((whole.base_graph == 1 ? 37 : 28) * whole.z - 1);
    for (const uint16_t n_cb : {whole.n_cb, limit}) {
      const Code code = code_of(c, n_cb);
      SoftBuffer buffer(code);
      // A code rate of 0.9 for RV 0 by itself.
      const uint32_t e = code.info_bits * 10U / 9U + 2;
      for (const uint32_t rv : kVersions) {
        for (const uint32_t position : buffer.positions(rv, e)) {
          buffer.add(position, d[position] != 0 ? -kStrong : kStrong);
        }
        TestJob test(completions, code, {&buffer}, buffer.active_rows(), 25);
        finish(*setup, completions, test);
        const LdpcCodeBlock& block = test.job.cbs[0];
        // RV 0 at this rate can leave a small code with too few checks, whatever the decoder does.
        if (rv == 0 && code.z < 16 && block.status == CbStatus::CrcFail) {
          continue;
        }
        EXPECT_EQ(block.status, CbStatus::Ok)
            << c.name() << ", N_cb " << n_cb << ", up to RV " << rv;
        EXPECT_TRUE(test.block(0) == first_bytes(c, 0, test.bytes))
            << c.name() << ", N_cb " << n_cb << ", up to RV " << rv;
        EXPECT_GE(block.iterations, 1);
        test.expect_nothing_beyond();
      }
    }
  }
  EXPECT_EQ(codes, 101U);
}

// A single transmission of redundancy version 1 or 2 at a high rate brings parity bits only. L1
// decodes it all the same (docs/phy.md 6.1): it may fail, but Ok means the bits that were sent, and
// not the zeros that a decoder finds where it has received nothing.
void parity_bits_only(const LdpcFactory& factory) {
  Completions completions(0);
  const std::unique_ptr<LdpcSetup> setup = factory.make(0);
  const VectorFile file = VectorFile::open("l1/ldpc.vec");
  for (const char* const name : {"bler/a9_4_rate_0p93", "bler/a4_12", "bler/tbs984_rate_0p46"}) {
    const Case& c = file[name];
    const std::vector<uint8_t> d = c["d"].unpack_bits();
    const Code code = code_of(c);
    for (const uint32_t rv : {1U, 2U, 3U}) {
      SoftBuffer buffer(code);
      for (const uint32_t position : buffer.positions(rv, code.info_bits * 10U / 9U)) {
        buffer.add(position, d[position] != 0 ? -40 : 40);
      }
      TestJob test(completions, code, {&buffer}, buffer.active_rows(), kIterations);
      finish(*setup, completions, test);
      if (test.job.cbs[0].status == CbStatus::Ok) {
        EXPECT_TRUE(test.block(0) == first_bytes(c, 0, test.bytes))
            << name << ", RV " << rv << ": Ok with other bits";
      }
    }
  }
}

// --- With noise ----------------------------------------------------------------------------------

struct Outcome {
  CbStatus status;
  uint8_t iterations;
  std::vector<uint8_t> bits;
};

Outcome decode(LdpcSetup& setup, Completions& completions, const Code& code,
               const SoftBuffer& buffer, uint64_t rows, uint8_t limit) {
  TestJob test(completions, code, {&buffer}, rows, limit);
  finish(setup, completions, test);
  test.expect_nothing_beyond();
  return {test.job.cbs[0].status, test.job.cbs[0].iterations, test.block(0)};
}

// With the rows that got a parity bit and with all rows the decoder does the same
// (docs/phy.md 4.1). Returns whether the two sets differ.
bool expect_same_with_all_rows(LdpcSetup& setup, Completions& completions, const Code& code,
                               const SoftBuffer& buffer) {
  const uint64_t rows = buffer.active_rows();
  const Outcome few = decode(setup, completions, code, buffer, rows, kIterations);
  const Outcome all = decode(setup, completions, code, buffer, buffer.all_rows(), kIterations);
  EXPECT_EQ(few.status, all.status);
  EXPECT_EQ(few.iterations, all.iterations);
  if (all.status == CbStatus::Ok) {
    EXPECT_TRUE(few.bits == all.bits);
  }
  return rows != buffer.all_rows();
}

// The LLRs of decoders/ldpc_decode.vec, up to two transmissions; the reference decoder finds all of
// these blocks.
size_t check_received_blocks(LdpcSetup& setup, Completions& completions) {
  const VectorFile file = VectorFile::open("decoders/ldpc_decode.vec");
  size_t with_fewer_rows = 0;
  for (const Case& c : file.cases()) {
    const Code code = code_of(c, number<uint16_t>(c, "n_cb"));
    if (code.info_bits % 8 != 0) {
      continue;  // no TB gives such a code block, and LdpcJob counts in bytes
    }
    const std::span<const uint8_t> rv = c["rv"].array<uint8_t>();
    const std::span<const uint32_t> e = c["e"].array<uint32_t>();
    const auto qm = number<uint32_t>(c, "qm");
    const size_t blocks = c["iterations"].size();
    for (size_t block = 0; block < blocks; ++block) {
      SCOPED_TRACE(testing::Message() << c.name() << ", block " << block);
      SoftBuffer buffer(code);
      for (size_t i = 0; i < rv.size(); ++i) {
        const std::vector<uint32_t> positions = buffer.positions(rv[i], e[i]);
        const std::span<const int16_t> received =
            c["received" + std::to_string(i)].array<int16_t>().subspan(block * e[i], e[i]);
        const uint32_t columns = e[i] / qm;
        for (uint32_t j = 0; j < e[i]; ++j) {
          // TS 38.212 V17.13.0 5.4.2.2. The file counts in steps of 1/64, LdpcJob in 1/4.
          const int32_t llr = received[j / columns + j % columns * qm];
          buffer.add(positions[j], static_cast<int32_t>(std::lround(llr / 16.0)));
        }
        with_fewer_rows += expect_same_with_all_rows(setup, completions, code, buffer) ? 1U : 0U;
      }
      const Outcome last = decode(setup, completions, code, buffer, buffer.active_rows(), 25);
      EXPECT_EQ(last.status, CbStatus::Ok);
      EXPECT_TRUE(last.bits == first_bytes(c, 0, last.bits.size()));
    }
  }
  return with_fewer_rows;
}

// One to four transmissions of every code of the reference curves, so weak that it takes several of
// them.
size_t check_retransmissions(LdpcSetup& setup, Completions& completions) {
  const VectorFile file = VectorFile::open("l1/ldpc.vec");
  std::mt19937_64 random(2);
  std::normal_distribution<double> normal;
  size_t with_fewer_rows = 0;
  std::array<size_t, 2> found{};  // CrcFail, Ok
  for (const Case& c : file.cases()) {
    if (c.name().substr(0, 5) != "bler/") {
      continue;
    }
    SCOPED_TRACE(std::string(c.name()));
    const Code code = code_of(c);
    const std::vector<uint8_t> words = c["d"].unpack_bits();
    const size_t length = words.size() / c["d"].shape()[0];
    const uint32_t e = code.info_bits * 5U / 4U;  // a code rate of 0.8
    for (size_t word = 0; word < c["d"].shape()[0]; ++word) {
      SoftBuffer buffer(code);
      for (const uint32_t rv : {0U, 2U, 3U, 1U}) {
        // One bit per axis at an Es/N0 of 1 dB, see loss_against_sum_product().
        const double amplitude = std::sqrt(std::pow(10.0, 0.1) / 2);
        for (const uint32_t position : buffer.positions(rv, e)) {
          const double sent = words[word * length + position] != 0 ? -amplitude : amplitude;
          const double llr = 4 * amplitude * (sent + std::sqrt(0.5) * normal(random));
          buffer.add(position,
                     static_cast<int32_t>(std::lround(std::clamp(4 * llr, -127.0, 127.0))));
        }
        with_fewer_rows += expect_same_with_all_rows(setup, completions, code, buffer) ? 1U : 0U;
        const Outcome outcome =
            decode(setup, completions, code, buffer, buffer.active_rows(), kIterations);
        const bool is_ok = outcome.status == CbStatus::Ok;
        ++found.at(is_ok ? 1 : 0);
        if (is_ok) {
          EXPECT_TRUE(outcome.bits == first_bytes(c, word, outcome.bits.size()));
        }
      }
    }
  }
  EXPECT_GT(found[0], 20U) << "too easy to tell anything";
  EXPECT_GT(found[1], 20U) << "too hard to tell anything";
  return with_fewer_rows;
}

void active_rows_only(const LdpcFactory& factory) {
  Completions completions(0);
  const std::unique_ptr<LdpcSetup> setup = factory.make(0);
  EXPECT_GT(check_received_blocks(*setup, completions), 10U);
  EXPECT_GT(check_retransmissions(*setup, completions), 40U);
}

constexpr double kTargetBler = 1e-2;

// SNR at which the sum-product decoder with this many iterations loses one block in 100,
// log-linear between the points of the file.
double reference_snr_db(const Case& c, size_t iterations) {
  const std::span<const double> snr_db = c["snr_db"].array<double>();
  const std::span<const uint32_t> blocks = c["blocks"].array<uint32_t>();
  const std::span<const uint32_t> errors = c["errors"].array<uint32_t>();
  const size_t columns = c["errors"].shape()[1];
  const auto rate = [&](size_t i) {
    return std::max(static_cast<double>(errors[i * columns + iterations - 1]), 0.5) / blocks[i];
  };
  for (size_t i = 0; i + 1 < snr_db.size(); ++i) {
    if (rate(i) > kTargetBler && rate(i + 1) <= kTargetBler) {
      return snr_db[i] + std::log(rate(i) / kTargetBler) / std::log(rate(i) / rate(i + 1)) *
                             (snr_db[i + 1] - snr_db[i]);
    }
  }
  throw std::logic_error("the curve does not pass one block in 100");
}

// docs/phy.md 8.2, "LDPC kaybı": 0.3 dB above the sum-product decoder with the same number of
// iterations, at most one block in 100 is lost. For each of the six codes.
void loss_against_sum_product(const LdpcFactory& factory) {
  constexpr double kLossDb = 0.3;
  Completions completions(0);
  const std::unique_ptr<LdpcSetup> setup = factory.make(0);
  const VectorFile curves = VectorFile::open("decoders/ldpc_bler.vec");
  const VectorFile words = VectorFile::open("l1/ldpc.vec");
  for (const Case& curve : curves.cases()) {
    SCOPED_TRACE(std::string(curve.name()));
    const Case& c = words["bler/" + std::string(curve.name())];
    const Code code = code_of(c);
    const auto e = number<uint32_t>(c, "e");
    const double snr_db = reference_snr_db(curve, kIterations) + kLossDb;
    // One bit per axis of a QPSK symbol: LLR = 4 a y / N0 with a^2 = Es / 2.
    const double amplitude = std::sqrt(std::pow(10.0, snr_db / 10) / 2);
    const double deviation = std::sqrt(0.5);
    // Every block begins at another place of the same long noise.
    constexpr size_t kNoise = size_t{1} << 18;
    std::mt19937_64 random(1);
    std::vector<float> noise(kNoise + e);
    std::ranges::generate(noise, [&, normal = std::normal_distribution<float>()]() mutable {
      return static_cast<float>(deviation) * normal(random);
    });
    const std::vector<uint8_t> all_words = c["d"].unpack_bits();
    const size_t n_words = c["d"].shape()[0];
    const size_t length = all_words.size() / n_words;
    SoftBuffer buffer(code);
    const std::vector<uint32_t> positions = buffer.positions(0, e);
    for (const uint32_t position : positions) {
      buffer.add(position, 0);
    }
    const uint64_t rows = buffer.active_rows();
    const size_t blocks = code.z >= 200 ? 400 : 3000;
    size_t lost = 0;
    size_t undetected = 0;
    std::vector<float> sums(code.n_cb);
    for (size_t i = 0; i < blocks; ++i) {
      const size_t word = i % n_words;
      const float* noise_value = &noise[random() % kNoise];
      std::ranges::fill(sums, 0.0F);
      for (const uint32_t position : positions) {
        const auto sent =
            static_cast<float>(all_words[word * length + position] != 0 ? -amplitude : amplitude);
        sums[position] += sent + *noise_value++;
      }
      buffer.assign(sums, static_cast<float>(4 * 4 * amplitude));
      const Outcome outcome = decode(*setup, completions, code, buffer, rows, kIterations);
      const bool is_right = outcome.bits == first_bytes(c, word, outcome.bits.size());
      lost += outcome.status == CbStatus::Ok && is_right ? 0U : 1U;
      undetected += outcome.status == CbStatus::Ok && !is_right ? 1U : 0U;
    }
    std::printf("%s: %zu of %zu blocks lost at %.2f dB\n", std::string(curve.name()).c_str(), lost,
                blocks, snr_db);
    EXPECT_LE(static_cast<double>(lost), kTargetBler * static_cast<double>(blocks));
    // A CRC of 24 bits misses few patterns, but some of them are close to a short block.
    EXPECT_LE(undetected, blocks / 3000) << "Ok with wrong bits";
  }
}

// --- Contract, docs/phy.md 4.1 -------------------------------------------------------------------

// LLRs that no codeword explains: only a limit ends the decoding.
struct Noise {
  explicit Noise(const char* name = "sizes/bg1_z128")
      : file(VectorFile::open("l1/ldpc.vec")), code(code_of(file[name])), buffer(code) {
    std::mt19937_64 random(1);
    for (uint32_t i = 0; i < code.n_cb; ++i) {
      if (i < code.null_begin || i >= code.null_end) {
        buffer.add(i, static_cast<int32_t>(random() % 41) - 20);
      }
    }
  }
  VectorFile file;
  Code code;
  SoftBuffer buffer;
};

struct Word {
  explicit Word(const Case& c) : code(code_of(c)), buffer(code) {
    const std::vector<uint8_t> d = c["d"].unpack_bits();
    for (uint32_t i = 0; i < code.n_cb; ++i) {
      if (i < code.null_begin || i >= code.null_end) {
        buffer.add(i, d[i] != 0 ? -40 : 40);
      }
    }
    bits = first_bytes(c, 0, code.out_bits() / size_t{8});
  }
  Code code;
  SoftBuffer buffer;
  std::vector<uint8_t> bits;
};

constexpr Clock::duration kLinger = std::chrono::microseconds(20);

// Rules 1, 2 and 6: groups of 1 to 16 blocks, one completion for each, all results behind it.
void one_completion_per_job(const LdpcFactory& factory) {
  const VectorFile file = VectorFile::open("l1/ldpc.vec");
  const Word word(file["sizes/bg2_z52"]);
  for (const size_t workers : {size_t{0}, size_t{3}}) {
    Completions completions(workers, kLinger);
    const std::unique_ptr<LdpcSetup> setup = factory.make(workers);
    std::vector<std::unique_ptr<TestJob>> jobs;
    for (size_t blocks = 1; blocks <= kMaxCb; ++blocks) {
      jobs.push_back(std::make_unique<TestJob>(completions, word.code,
                                               std::vector<const SoftBuffer*>(blocks, &word.buffer),
                                               word.buffer.active_rows(), kIterations));
      TestJob& test = *jobs.back();
      test.job.on_done = [&test](uint32_t) noexcept {
        ++test.done;
        // What the workers have written is visible here.
        test.done += test.job.cbs_left.load(std::memory_order_acquire) == 0 ? 0 : 100;
        for (const LdpcCodeBlock& block : test.job.cbs) {
          test.done += block.status == CbStatus::Ok ? 0 : 100;
        }
      };
      // On a slow machine the queue may be full for a while.
      const auto end = Clock::now() + std::chrono::seconds(60);
      while (!setup->decoder().submit(test.job)) {
        if (Clock::now() > end) {
          throw std::runtime_error("the decoder takes no job any more");
        }
        completions.run();
      }
    }
    EXPECT_TRUE(completions.run_until([&] { return jobs.back()->done != 0; }));
    EXPECT_TRUE(completions.run_until([&] {
      return std::ranges::all_of(jobs, [](const auto& test) { return test->done != 0; });
    }));
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    completions.run();
    for (const auto& test : jobs) {
      EXPECT_EQ(test->done, 1) << test->job.cbs.size() << " blocks, " << workers << " workers";
      for (size_t i = 0; i < test->job.cbs.size(); ++i) {
        EXPECT_TRUE(test->block(i) == word.bits);
      }
      test->expect_nothing_beyond();
    }
  }
}

// Rule 2: l1-ul gives the memory of a job away in its on_done. Here it becomes a new job at once,
// without an atomic operation: TSan sees whatever is not ordered before the completion.
void nothing_touched_after_completion(const LdpcFactory& factory) {
  constexpr size_t kWorkers = 4;
  const VectorFile file = VectorFile::open("l1/ldpc.vec");
  const Word word(file["sizes/bg2_z20"]);
  Completions completions(kWorkers, kLinger);
  const std::unique_ptr<LdpcSetup> setup = factory.make(kWorkers);
  // Out of use, but still there to be looked at.
  std::vector<std::unique_ptr<TestJob>> retired;
  std::vector<std::unique_ptr<TestJob>> active(8);
  constexpr size_t kJobs = 1500;
  size_t submitted = 0;
  const auto is_idle = [&] {
    return std::ranges::all_of(active, [](const auto& test) { return test == nullptr; });
  };
  while (submitted < kJobs || !is_idle()) {
    for (std::unique_ptr<TestJob>& place : active) {
      if (place != nullptr && place->done != 0) {
        EXPECT_EQ(place->job.cbs[0].status, CbStatus::Ok);
        std::ranges::fill(place->output, uint8_t{0x5A});
        const auto cbs = place->job.cbs;
        std::destroy_at(&place->job);
        new (&place->job) LdpcJob{};
        place->job.cbs_left.store(77, std::memory_order_relaxed);
        place->job.cbs = cbs;
        for (LdpcCodeBlock& block : place->job.cbs) {
          block.iterations = 0x5A;
        }
        retired.push_back(std::move(place));
      }
      if (place == nullptr && submitted < kJobs) {
        place = std::make_unique<TestJob>(
            completions, word.code, std::vector<const SoftBuffer*>(submitted % 5 + 1, &word.buffer),
            word.buffer.active_rows(), kIterations);
        if (setup->decoder().submit(place->job)) {
          ++submitted;
        } else {
          place.reset();
        }
      }
    }
    if (!completions.run_until([&] {
          return is_idle() || std::ranges::any_of(active, [](const auto& test) {
                   return test != nullptr && test->done != 0;
                 });
        })) {
      throw std::runtime_error("no completion");
    }
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(2));
  completions.run();
  size_t changed = 0;
  for (const auto& test : retired) {
    changed +=
        test->done != 1 || test->job.cbs_left.load(std::memory_order_relaxed) != 77 ? 1U : 0U;
    for (const LdpcCodeBlock& block : test->job.cbs) {
      changed += block.iterations != 0x5A ? 1U : 0U;
    }
    changed += std::ranges::any_of(test->output, [](uint8_t x) { return x != 0x5A; }) ? 1U : 0U;
  }
  EXPECT_EQ(changed, 0U) << "jobs changed behind their completion";
}

// Rule 1: refused is refused. A burst larger than any queue; decoding ends long after it.
void refused_jobs_leave_no_trace(const LdpcFactory& factory) {
  constexpr size_t kWorkers = 1;
  constexpr size_t kJobs = 64;
  const Noise noise;
  Completions completions(kWorkers);
  const std::unique_ptr<LdpcSetup> setup = factory.make(kWorkers);
  std::vector<std::unique_ptr<TestJob>> jobs;
  std::vector<bool> taken;
  for (size_t i = 0; i < kJobs; ++i) {
    jobs.push_back(std::make_unique<TestJob>(completions, noise.code,
                                             std::vector<const SoftBuffer*>(kMaxCb, &noise.buffer),
                                             noise.buffer.all_rows(), 100));
    taken.push_back(setup->decoder().submit(jobs.back()->job));
  }
  EXPECT_GE(std::ranges::count(taken, true), 1);
  EXPECT_GE(std::ranges::count(taken, false), 1);
  for (const auto& test : jobs) {
    test->job.cancel.store(true, std::memory_order_release);
  }
  EXPECT_TRUE(completions.run_until([&] {
    for (size_t i = 0; i < kJobs; ++i) {
      if (taken[i] && jobs[i]->done == 0) {
        return false;
      }
    }
    return true;
  }));
  std::this_thread::sleep_for(std::chrono::milliseconds(2));
  completions.run();
  for (size_t i = 0; i < kJobs; ++i) {
    EXPECT_EQ(jobs[i]->done, taken[i] ? 1 : 0) << "job " << i;
    if (!taken[i]) {
      EXPECT_EQ(jobs[i]->job.cbs_left.load(), kMaxCb);
    }
  }
}

constexpr uint8_t kLongLimit = 255;  // iterations

// A block in which a decoder without a deadline spends some milliseconds, and a quarter of that.
struct LongBlock {
  LongBlock(LdpcSetup& setup, Completions& completions) : noise(std::make_unique<Noise>()) {
    quarter = measure(setup, completions);
    if (quarter < std::chrono::milliseconds(1)) {
      noise = std::make_unique<Noise>("sizes/bg1_z384");
      quarter = measure(setup, completions);
    }
  }
  std::unique_ptr<TestJob> job(Completions& completions, size_t n_blocks, uint8_t limit) const {
    return std::make_unique<TestJob>(completions, noise->code,
                                     std::vector<const SoftBuffer*>(n_blocks, &noise->buffer),
                                     noise->buffer.all_rows(), limit);
  }

  std::unique_ptr<Noise> noise;
  std::chrono::nanoseconds quarter{};

 private:
  std::chrono::nanoseconds measure(LdpcSetup& setup, Completions& completions) const {
    auto least = std::chrono::nanoseconds::max();
    for (int i = 0; i < 3; ++i) {
      const std::unique_ptr<TestJob> test = job(completions, 1, kLongLimit);
      const auto begin = Clock::now();
      finish(setup, completions, *test);
      least = std::min<std::chrono::nanoseconds>(least, completions.last_end() - begin);
    }
    return least / 4;
  }
};

// Something happens to a job in the middle of a block. A busy machine may give this thread no time
// then, or the worker none: such an attempt says nothing and is repeated. Of the others a few may
// still go wrong, in the moment after the last look of the worker at its job.
class Attempts {
 public:
  bool go_on() const { return good_ + bad_ < 5 && Clock::now() < end_; }
  void add_good() { ++good_; }
  void add_useless() { ++useless_; }
  // The block went on as if nothing had happened: for how long?
  void add_ignored(Clock::duration time, Clock::duration slack) {
    ++(time > slack ? bad_ : useless_);
  }
  void expect_mostly_good(const char* what) const {
    EXPECT_GT(good_, bad_) << what << "; " << useless_ << " attempts came too late";
  }

 private:
  const Clock::time_point end_ = Clock::now() + std::chrono::seconds(100);
  int good_ = 0, bad_ = 0, useless_ = 0;
};

// Waits until the only worker has been in the second block of the job for this long.
void wait_for_second_block(const LdpcJob& job, std::chrono::nanoseconds time) {
  while (job.cbs_left.load() == job.cbs.size()) {
    std::this_thread::yield();
  }
  spin(time);
}

// Rule 3: no block begins behind the deadline, and a running one is given up.
void deadline(const LdpcFactory& factory) {
  const Noise noise;
  for (const size_t workers : {size_t{0}, size_t{2}}) {
    SCOPED_TRACE(testing::Message() << workers << " workers");
    Completions completions(workers);
    const std::unique_ptr<LdpcSetup> setup = factory.make(workers);
    TestJob late(completions, noise.code, {&noise.buffer, &noise.buffer}, noise.buffer.all_rows(),
                 kIterations);
    late.job.deadline_ns = setup->now_ns() - 1;
    finish(*setup, completions, late);
    for (const LdpcCodeBlock& block : late.job.cbs) {
      EXPECT_EQ(block.status, CbStatus::NotDecoded);
      EXPECT_EQ(block.iterations, 0);
    }
    EXPECT_EQ(late.done, 1);
    TestJob early(completions, noise.code, {&noise.buffer}, noise.buffer.all_rows(), kIterations);
    finish(*setup, completions, early);
    EXPECT_EQ(early.job.cbs[0].status, CbStatus::CrcFail);
    EXPECT_EQ(early.job.cbs[0].iterations, kIterations);
  }
  // A single block with a deadline in the middle of its iterations.
  Completions completions(1);
  const std::unique_ptr<LdpcSetup> setup = factory.make(1);
  const LongBlock block(*setup, completions);
  Attempts attempts;
  for (auto time = block.quarter; attempts.go_on();) {
    const std::unique_ptr<TestJob> cut = block.job(completions, 1, kLongLimit);
    const auto end = Clock::now() + time;
    cut->job.deadline_ns = setup->now_ns() + static_cast<uint64_t>(time.count());
    finish(*setup, completions, *cut);
    const LdpcCodeBlock& result = cut->job.cbs[0];
    EXPECT_EQ(result.status,
              result.iterations == kLongLimit ? CbStatus::CrcFail : CbStatus::NotDecoded);
    if (result.iterations == kLongLimit) {
      attempts.add_ignored(completions.last_end() - end, block.quarter / 8);
      time /= 2;  // the block may be faster than it was before
    } else if (result.iterations != 0) {
      attempts.add_good();
    } else {
      attempts.add_useless();
      time *= 2;
    }
  }
  attempts.expect_mostly_good("a running block is given up at the deadline");
}

// Rule 4: a cancelled job ends without its remaining iterations.
void cancellation(const LdpcFactory& factory) {
  const Noise noise;
  Completions completions(1);
  const std::unique_ptr<LdpcSetup> setup = factory.make(1);
  TestJob before(completions, noise.code, {&noise.buffer, &noise.buffer}, noise.buffer.all_rows(),
                 kIterations);
  before.job.cancel.store(true);
  finish(*setup, completions, before);
  for (const LdpcCodeBlock& block : before.job.cbs) {
    EXPECT_EQ(block.status, CbStatus::NotDecoded);
    EXPECT_EQ(block.iterations, 0);
  }
  const LongBlock block(*setup, completions);
  Attempts attempts;
  while (attempts.go_on()) {
    const std::unique_ptr<TestJob> running = block.job(completions, 2, kLongLimit);
    ASSERT_TRUE(setup->decoder().submit(running->job));
    wait_for_second_block(running->job, block.quarter);
    running->job.cancel.store(true);
    const auto cancelled = Clock::now();
    ASSERT_TRUE(completions.run_until([&] { return running->done != 0; }, &running->job));
    EXPECT_EQ(running->done, 1);
    size_t whole = 0;
    size_t cut = 0;
    for (const LdpcCodeBlock& result : running->job.cbs) {
      EXPECT_EQ(result.status,
                result.iterations == kLongLimit ? CbStatus::CrcFail : CbStatus::NotDecoded);
      whole += result.iterations == kLongLimit ? 1U : 0U;
      cut += result.iterations != 0 && result.iterations != kLongLimit ? 1U : 0U;
    }
    if (cut == 1) {
      attempts.add_good();
    } else if (whole == 2) {
      attempts.add_ignored(completions.last_end() - cancelled, block.quarter / 8);
    } else {
      attempts.add_useless();  // the second one had not begun
    }
  }
  attempts.expect_mostly_good("a running block is given up");
}

// Rule 7: a raised limit counts for the blocks that have not ended, the running one included, and
// only for them.
void raised_limit(const LdpcFactory& factory) {
  constexpr uint8_t kOld = 120;
  Completions completions(1);
  const std::unique_ptr<LdpcSetup> setup = factory.make(1);
  const LongBlock block(*setup, completions);
  const auto quarter = block.quarter * kOld / kLongLimit;
  Attempts attempts;
  while (attempts.go_on()) {
    const std::unique_ptr<TestJob> test = block.job(completions, 2, kOld);
    ASSERT_TRUE(setup->decoder().submit(test->job));
    wait_for_second_block(test->job, quarter);
    test->job.iteration_limit.store(kLongLimit);
    const auto raised = Clock::now();
    ASSERT_TRUE(completions.run_until([&] { return test->done != 0; }, &test->job));
    size_t with_old = 0;
    for (const LdpcCodeBlock& result : test->job.cbs) {
      EXPECT_EQ(result.status, CbStatus::CrcFail);
      EXPECT_TRUE(result.iterations == kOld || result.iterations == kLongLimit)
          << int{result.iterations};
      with_old += result.iterations == kOld ? 1U : 0U;
    }
    EXPECT_GE(with_old, 1U);  // one had ended before the store
    if (with_old == 1) {
      attempts.add_good();
    } else {
      attempts.add_ignored(completions.last_end() - raised, quarter / 8);
    }
  }
  attempts.expect_mostly_good("the new limit counts for a running block");
}

// --- plan_ul and raise_ul with the time estimate of the back end ---------------------------------

uint64_t random_rows(std::mt19937_64& random, uint8_t base_graph) {
  // As after one to four transmissions: the core and a stretch of the other rows.
  const uint32_t rows = graph_rows(base_graph);
  const uint32_t begin = 4 + static_cast<uint32_t>(random() % (rows - 4));
  const uint32_t end = begin + static_cast<uint32_t>(random() % (rows - begin + 1));
  return 0xF | (((uint64_t{1} << end) - 1) & ~((uint64_t{1} << begin) - 1));
}

UlPlanSlot random_slot(std::mt19937_64& random) {
  UlPlanSlot slot{};
  const size_t n_tb = random() % kMaxPlanTb + 1;
  for (size_t i = 0; i < n_tb; ++i) {
    const auto base_graph = static_cast<uint8_t>(random() % 2 + 1);
    constexpr std::array<uint16_t, 5> kSizes = {384, 320, 208, 104, 20};
    slot.tbs.push_back({.ready_ns = 0,
                        .active_rows = random_rows(random, base_graph),
                        .lifting_size = kSizes.at(random() % kSizes.size()),
                        .base_graph = base_graph,
                        .n_cb = static_cast<uint8_t>(random() % (16 / n_tb) + 1)});
  }
  slot.accepted = static_cast<uint8_t>((1U << n_tb) - 1);
  return slot;
}

// The plan against a search through all (4 ... 8)^2 pairs of limits. The deadlines are chosen by
// the estimate itself, so that the load is too large for some and easy for others.
void joint_plan(const LdpcFactory& factory) {
  const std::unique_ptr<LdpcSetup> setup = factory.make(4);
  const LdpcDecoder& decoder = setup->decoder();
  // Whatever begins has a start in the future: the clock then does not matter.
  const uint64_t start = setup->now_ns() + 3'600'000'000'000;
  std::mt19937_64 random(3);
  size_t whole_plans = 0;
  size_t cut_plans = 0;
  size_t not_best = 0;
  size_t room_left = 0;
  constexpr size_t kLoads = 400;
  for (size_t load = 0; load < kLoads; ++load) {
    std::array<UlPlanSlot, 2> slots = {random_slot(random), random_slot(random)};
    for (UlPlanSlot& slot : slots) {
      for (UlPlanTb& tb : slot.tbs) {
        tb.ready_ns = start;
      }
    }
    const auto fits = [&](std::span<const UlPlanSlot> plan) { return decoder.fits(plan, false); };
    const auto time_needed = [&](uint8_t limit) {
      uint64_t low = 0;
      uint64_t high = 100'000'000'000;
      for (UlPlanSlot& slot : slots) {
        slot.limit = limit;
      }
      while (high - low > 100) {
        const uint64_t middle = (low + high) / 2;
        slots[0].deadline_ns = slots[1].deadline_ns = start + middle;
        (fits(slots) ? high : low) = middle;
      }
      return high;
    };
    const uint64_t least = time_needed(4);
    const uint64_t most = time_needed(8);
    EXPECT_GT(least, 0U);
    EXPECT_GE(most, least) << "more iterations end earlier";
    // From three quarters of what 4 iterations need to a little more than 8 need.
    const double share = 0.75 + static_cast<double>(random() % 1000) / 1000 * 1.5;
    const auto time = static_cast<uint64_t>(static_cast<double>(least) * share);
    slots[0].deadline_ns = start + time;
    slots[1].deadline_ns = start + time + random() % (time / 4 + 1);

    const std::array<uint8_t, 2> everything = {slots[0].accepted, slots[1].accepted};
    uint32_t best = 0;
    for (uint8_t a = 4; a <= 8; ++a) {
      for (uint8_t b = 4; b <= 8; ++b) {
        slots[0].limit = a;
        slots[1].limit = b;
        best = std::max<uint32_t>(best, fits(slots) ? std::min(a, b) : 0);
      }
    }
    slots[0].limit = slots[1].limit = 4;
    const bool four_fit = fits(slots);

    plan_ul(std::span(slots), kIterations, fits);
    EXPECT_TRUE(fits(slots)) << "load " << load << ": the plan does not fit";
    const bool is_whole = slots[0].accepted == everything[0] && slots[1].accepted == everything[1];
    if (four_fit) {
      EXPECT_TRUE(is_whole) << "load " << load << ": a TB is dropped that fits";
      not_best += std::min(slots[0].limit, slots[1].limit) < best ? 1U : 0U;
      ++whole_plans;
    } else {
      ++cut_plans;
      // No TB was dropped for which there was room.
      std::array<UlPlanSlot, 2> more = slots;
      more[0].limit = more[1].limit = 4;
      for (UlPlanSlot& slot : more) {
        for (size_t i = 0; i < slot.tbs.size(); ++i) {
          const uint8_t accepted = slot.accepted;
          slot.accepted = static_cast<uint8_t>(accepted | 1U << i);
          room_left += slot.accepted != accepted && fits(more) ? 1U : 0U;
          slot.accepted = accepted;
        }
      }
    }
    // The second slot is gone: the first one can only win.
    UlPlanSlot running = slots[0];
    const uint8_t before = running.limit;
    raise_ul(running, kIterations,
             [&](std::span<const UlPlanSlot> plan) { return decoder.fits(plan, true); });
    EXPECT_GE(running.limit, before);
    EXPECT_LE(running.limit, kIterations);
  }
  // The assignment to the worker that ends first can make less work end later (docs/phy.md 4.1).
  EXPECT_LE(not_best, kLoads / 1000 + 1) << "plans below the best pair of limits";
  EXPECT_LE(room_left, kLoads / 100) << "TBs that were dropped although they fit";
  EXPECT_GT(whole_plans, kLoads / 5);
  EXPECT_GT(cut_plans, kLoads / 20);
}

constexpr std::array<LdpcCheck, 11> kChecks = {{
    {"CodewordsOfAllSizes", codewords_of_all_sizes},
    {"ParityBitsOnly", parity_bits_only},
    {"ActiveRowsOnly", active_rows_only},
    {"LossAgainstSumProduct", loss_against_sum_product},
    {"JointPlan", joint_plan},
    {"OneCompletionPerJob", one_completion_per_job},
    {"NothingTouchedAfterCompletion", nothing_touched_after_completion},
    {"RefusedJobsLeaveNoTrace", refused_jobs_leave_no_trace},
    {"Deadline", deadline},
    {"Cancellation", cancellation},
    {"RaisedLimit", raised_limit},
}};

}  // namespace

std::span<const LdpcCheck> ldpc_checks() noexcept { return kChecks; }

}  // namespace gstack::phy::backend
