// The common tests of the LDPC decoders, themselves tested: a good decoder with one fault put in
// front of it makes the test fail that is there for it (docs/phy.md 8.2).

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "tests/phy/backend/failures.h"
#include "tests/phy/backend/ldpc_checks.h"
#include "tests/phy/backend/ldpc_cpu_backend.h"

namespace gstack::phy::backend {
namespace {

enum class LdpcFault : uint8_t {
  None,
  FlipsBit,
  FailsWithLimitedBuffer,
  AcceptsZeros,  // the CRC of a block of zeros holds
  FourIterationsOnly,
  CountsUnusedRows,
  EstimatesDroppedTbs,
  CompletesTwice,
  WritesBeyondTheBlock,
  TouchesJobLater,
  CountsDownBehindCompletion,
  OneProducerForAll,
  RunsRefusedJobs,
  IgnoresDeadline,
  IgnoresCancel,
  LooksForCancelBetweenBlocks,
  IgnoresRaisedLimit,
};

// Hands every task over as if it came from the first worker.
class OneProducer final : public Executor {
 public:
  bool execute(Task task, uint32_t) noexcept override { return target_.load()->execute(task, 0); }
  void set_target(Executor* target) { target_.store(target); }

 private:
  std::atomic<Executor*> target_{nullptr};
};

class FaultyDecoder final : public LdpcDecoder {
 public:
  FaultyDecoder(LdpcDecoder& decoder, LdpcFault fault) : decoder_(decoder), fault_(fault) {}

  bool submit(LdpcJob& job) noexcept override {
    if (fault_ == LdpcFault::TouchesJobLater && retired_ != nullptr) {
      retired_->cbs[0].iterations = 1;
      retired_ = nullptr;
    }
    if (fault_ == LdpcFault::IgnoresCancel || fault_ == LdpcFault::IgnoresRaisedLimit ||
        fault_ == LdpcFault::LooksForCancelBetweenBlocks) {
      return submit_copy(job);
    }
    Executor* const completion = job.completion;
    if (fault_ == LdpcFault::OneProducerForAll) {
      one_producer_.set_target(completion);
      job.completion = &one_producer_;
    }
    if (fault_ == LdpcFault::IgnoresDeadline) {
      job.deadline_ns = UINT64_MAX;
    }
    if (fault_ == LdpcFault::FourIterationsOnly) {
      job.iteration_limit.store(std::min<uint8_t>(job.iteration_limit.load(), 4));
    }
    const Task done = job.on_done;
    waiting_[&job] = done;
    if (fault_ == LdpcFault::CountsDownBehindCompletion) {
      job.cbs_left.fetch_add(1);
    }
    job.on_done = [this, &job](uint32_t producer) noexcept { finish(job, producer); };
    if (!decoder_.submit(job)) {
      job.on_done = done;
      job.completion = completion;
      job.cbs_left.store(static_cast<uint8_t>(job.cbs.size()));
      waiting_.erase(&job);
      return false;
    }
    return fault_ != LdpcFault::RunsRefusedJobs || ++taken_ % 4 != 0;
  }

  bool fits(std::span<const UlPlanSlot> slots, bool alone) const noexcept override {
    if (fault_ != LdpcFault::EstimatesDroppedTbs) {
      return decoder_.fits(slots, alone);
    }
    std::vector<UlPlanSlot> all(slots.begin(), slots.end());
    for (UlPlanSlot& slot : all) {
      slot.accepted = static_cast<uint8_t>((1U << slot.tbs.size()) - 1);
    }
    return decoder_.fits(all, alone);
  }

 private:
  struct Copy {
    LdpcJob job{};
  };

  void finish(LdpcJob& job, uint32_t producer) noexcept {
    Task done = waiting_[&job];
    for (LdpcCodeBlock& block : job.cbs) {
      if (fault_ == LdpcFault::FlipsBit && job.lifting_size == 208) {
        block.bits[0] ^= 1;
      }
      if (fault_ == LdpcFault::FailsWithLimitedBuffer && job.n_cb % job.lifting_size != 0) {
        block.status = CbStatus::CrcFail;
      }
      if (fault_ == LdpcFault::AcceptsZeros && block.status == CbStatus::CrcFail) {
        std::fill_n(block.bits, job.out_bits / 8, uint8_t{0});
        block.status = CbStatus::Ok;
      }
      if (fault_ == LdpcFault::CountsUnusedRows && job.active_rows >> 40 == 0) {
        ++block.iterations;
      }
      if (fault_ == LdpcFault::WritesBeyondTheBlock) {
        block.bits[job.out_bits / 8] = 0;
      }
    }
    retired_ = &job;
    done(producer);
    if (fault_ == LdpcFault::CountsDownBehindCompletion) {
      job.cbs_left.fetch_sub(1);
    }
    if (fault_ == LdpcFault::CompletesTwice) {
      done(producer);
    }
  }

  // What L1 writes to the job later does not reach the copy.
  bool submit_copy(LdpcJob& job) noexcept {
    copy_ = std::make_unique<Copy>();
    LdpcJob& copy = copy_->job;
    copy.base_graph = job.base_graph;
    copy.lifting_size = job.lifting_size;
    copy.n_cb = job.n_cb;
    copy.info_bits = job.info_bits;
    copy.filler_bits = job.filler_bits;
    copy.out_bits = job.out_bits;
    copy.active_rows = job.active_rows;
    copy.crc = job.crc;
    copy.deadline_ns = job.deadline_ns;
    copy.cancel.store(fault_ == LdpcFault::IgnoresRaisedLimit && job.cancel.load());
    copy.iteration_limit.store(job.iteration_limit.load());
    copy.cbs_left.store(static_cast<uint8_t>(job.cbs.size()));
    copy.cbs = job.cbs;
    copy.completion = job.completion;
    copy.on_done = [this, &job](uint32_t producer) noexcept {
      job.cbs = copy_->job.cbs;
      for (size_t i = 2; i < job.cbs.size() && job.cancel.load() &&
                         fault_ == LdpcFault::LooksForCancelBetweenBlocks;
           ++i) {
        job.cbs[i].status = CbStatus::NotDecoded;
        job.cbs[i].iterations = 0;
      }
      job.cbs_left.store(0, std::memory_order_release);
      job.on_done(producer);
    };
    // The test waits for the first block.
    job.cbs_left.store(static_cast<uint8_t>(job.cbs.size() - 1));
    return decoder_.submit(copy);
  }

  LdpcDecoder& decoder_;
  const LdpcFault fault_;
  std::map<LdpcJob*, Task> waiting_;
  std::unique_ptr<Copy> copy_;
  LdpcJob* retired_ = nullptr;
  OneProducer one_producer_;
  size_t taken_ = 0;
};

class FaultySetup final : public LdpcSetup {
 public:
  FaultySetup(std::unique_ptr<LdpcSetup> setup, LdpcFault fault)
      : decoder_(setup->decoder(), fault), setup_(std::move(setup)) {}
  LdpcDecoder& decoder() override { return decoder_; }
  uint64_t now_ns() const override { return setup_->now_ns(); }

 private:
  FaultyDecoder decoder_;
  std::unique_ptr<LdpcSetup> setup_;
};

struct FaultCase {
  const char* name;
  LdpcFault fault;
  const char* check;
};

const auto check_name = [](const auto& info) { return std::string(info.param.name); };

class FaultyLdpcTest : public testing::TestWithParam<FaultCase> {};
INSTANTIATE_TEST_SUITE_P(
    Phy, FaultyLdpcTest,
    testing::Values(
        FaultCase{"FlipsBit", LdpcFault::FlipsBit, "CodewordsOfAllSizes"},
        FaultCase{"FailsWithLimitedBuffer", LdpcFault::FailsWithLimitedBuffer,
                  "CodewordsOfAllSizes"},
        FaultCase{"AcceptsZeros", LdpcFault::AcceptsZeros, "ParityBitsOnly"},
        FaultCase{"FourIterationsOnly", LdpcFault::FourIterationsOnly, "LossAgainstSumProduct"},
        FaultCase{"CountsUnusedRows", LdpcFault::CountsUnusedRows, "ActiveRowsOnly"},
        FaultCase{"EstimatesDroppedTbs", LdpcFault::EstimatesDroppedTbs, "JointPlan"},
        FaultCase{"CompletesTwice", LdpcFault::CompletesTwice, "OneCompletionPerJob"},
        FaultCase{"WritesBeyondTheBlock", LdpcFault::WritesBeyondTheBlock, "OneCompletionPerJob"},
        FaultCase{"TouchesJobLater", LdpcFault::TouchesJobLater, "NothingTouchedAfterCompletion"},
        FaultCase{"CountsDownBehindCompletion", LdpcFault::CountsDownBehindCompletion,
                  "OneCompletionPerJob"},
        FaultCase{"OneProducerForAll", LdpcFault::OneProducerForAll, "OneCompletionPerJob"},
        FaultCase{"RunsRefusedJobs", LdpcFault::RunsRefusedJobs, "RefusedJobsLeaveNoTrace"},
        FaultCase{"IgnoresDeadline", LdpcFault::IgnoresDeadline, "Deadline"},
        FaultCase{"IgnoresCancel", LdpcFault::IgnoresCancel, "Cancellation"},
        FaultCase{"LooksForCancelBetweenBlocks", LdpcFault::LooksForCancelBetweenBlocks,
                  "Cancellation"},
        FaultCase{"IgnoresRaisedLimit", LdpcFault::IgnoresRaisedLimit, "RaisedLimit"}),
    check_name);

TEST_P(FaultyLdpcTest, IsNoticed) {
  const LdpcFactory good = cpu_ldpc_factory();
  const LdpcFactory faulty{
      .name = "faulty", .make = [&](size_t workers) -> std::unique_ptr<LdpcSetup> {
        return std::make_unique<FaultySetup>(good.make(workers), GetParam().fault);
      }};
  const auto checks = ldpc_checks();
  const auto check = std::ranges::find_if(checks, [](const LdpcCheck& candidate) {
    return std::string_view(candidate.name) == GetParam().check;
  });
  ASSERT_NE(check, checks.end());
  EXPECT_GT(count_failures([&] { check->run(faulty); }), 0);
}

}  // namespace
}  // namespace gstack::phy::backend
