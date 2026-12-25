#pragma once

// Two UL slots in a row on the i7-1355U, in virtual time with steps of 1 us (docs/phy.md 5.4): the
// production code of l1-ul behind its front end, UlDecoding, on the production scheduler of the
// workers, PoolCore. What takes time is played from the numbers of the document: the front end,
// every check of the plan, the rate dematching of every TB, the iterations of the code blocks on
// the five workers, the interruptions of CPU 0 and CPU 6, the wake-ups, the CRC of a TB.

#include <sched.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "common/buffer/pool.h"
#include "common/exec/executor.h"
#include "common/time/slot_clock.h"
#include "common/types.h"
#include "phy/api/rings.h"
#include "phy/ldpc/decoder.h"
#include "phy/processor/control_cell.h"
#include "phy/processor/ul_decoding.h"
#include "phy/processor/ul_indications.h"
#include "phy/uplink/harq_buffer.h"
#include "tests/common/exec/pool_models.h"

namespace gstack::phy::test {

inline constexpr size_t kLaptopWorkers = 5;
using Speeds = std::array<double, kLaptopWorkers>;  // factor on the cycles of CPU 0, 6, 7, 10, 11

struct TbLoad {
  uint16_t start_rb, n_rb;  // 256QAM with the highest code rate
  uint8_t transmission;     // 1 to 4: RV 0, 2, 3, 1
};

struct SlotLoad {
  std::vector<TbLoad> tbs;
  uint32_t n_uci = 4;
  double delay = 150;        // from the end of the slot to its samples, us
  bool is_requested = true;  // the request is there in time; else the slot does not exist
  bool is_lost = false;      // its samples
  int right_after = 99;      // iterations until the CRC of every code block holds
};

struct Load {
  bool is_wide = true;  // 40 MHz
  std::array<SlotLoad, 2> slots;
  double wake = 37;             // of every thread; the plan counts 37 us
  Speeds known{1, 1, 1, 1, 1};  // what the pool knows when the first slot is planned
  Speeds real{1, 1, 1, 1, 1};
  bool with_draft_decoder = true;  // whose cycles the tables of the document use; false: ours
};

struct SlotOutcome {
  double end = 0;              // of the last report, after the arrival of the samples, us
  double margin = 1e9;         // the smallest one of a TB, to the tick pusch_due, us
  int planned = 0, limit = 0;  // iterations: by the own plan, at the end
  int runs = 0;                // code blocks that a worker has taken
  int cut = 0;                 // blocks that the deadline has stopped or kept from starting
  int blocks_below_four = 0;   // blocks with less than 4 iterations
  int tbs_below_four = 0;      // TBs with such a block
  int not_accepted = 0;        // TBs
};
using Outcome = std::array<SlotOutcome, 2>;

// The largest TB of the band.
std::vector<TbLoad> full_band(bool is_wide, uint8_t transmission);

class UplinkTimeline final {
 public:
  // The cell of the load; its construction takes longer than a run.
  explicit UplinkTimeline(bool is_wide);
  UplinkTimeline(const UplinkTimeline&) = delete;
  UplinkTimeline& operator=(const UplinkTimeline&) = delete;
  ~UplinkTimeline();

  Outcome run(const Load& load);

 private:
  // What UlDecoding sees.
  class BackEnd final : public UlLdpcBackEnd, public LdpcDecoder {
   public:
    explicit BackEnd(UplinkTimeline& timeline) : timeline_(timeline) {}
    LdpcDecoder& decoder() noexcept override { return *this; }
    void set_busy(const UlBusyWindows& windows) noexcept override { timeline_.set_busy(windows); }
    void report() noexcept override {}
    bool submit(LdpcJob& job) noexcept override { return timeline_.submit(job); }
    bool fits(std::span<const UlPlanSlot> slots, bool alone) const noexcept override {
      return timeline_.fits(slots, alone);
    }

   private:
    UplinkTimeline& timeline_;
  };

  static constexpr int64_t kFirstSlot = 28;  // "slot 8" of the document

  struct Tb {
    PuschPdu pdu{};
    PuschGrant grant;
  };
  struct Worker {
    LdpcJob* job = nullptr;  // nullptr: no block
    size_t block = 0;
    size_t slot = 0;
    double left = 0;      // thousand cycles to the end of the iteration
    double began = 0;     // the iteration
    double shortest = 0;  // iteration so far; 0: none
    bool is_asleep = true;
    double awake_at = 0;
    double ratio = 1;  // as the worker has measured it
  };
  struct Running {
    LdpcJob* job;
    size_t slot;
  };
  struct State {  // of one run
    explicit State(const Load& load);
    const Load& load;
    gstack::test::CorePool pool;
    std::array<Worker, kLaptopWorkers> workers;
    double now = 0, passed = 0;  // l1-ul; the workers have been played up to here
    std::vector<Running> jobs;   // by number
    std::vector<double> done;    // when the last block of a job ended, for those not yet reported
    size_t slot = 0, recovered = 0;  // in decode(): the slot, and its TBs with rate dematching done
    Outcome outcome;
  };

  void set_busy(const UlBusyWindows& windows);
  bool submit(LdpcJob& job);
  bool fits(std::span<const UlPlanSlot> slots, bool alone);

  // Lets the time go on while l1-ul works or sleeps.
  void pass(double us, bool l1_ul_works);
  bool is_interrupted(size_t worker, double time, bool l1_ul_works) const;
  void play(size_t worker, double time);
  bool start_block(size_t worker, double time);
  void end_iteration(size_t worker, double time);
  void end_block(size_t worker, CbStatus status, uint8_t iterations, double time);
  void set_clock();

  void prepare(size_t slot);
  void recover_rates(size_t end);  // of the TBs in front of this one
  size_t tb_of(const LdpcJob& job, size_t slot) const;
  void receive(size_t slot);
  void take_results();
  double start_of(size_t slot) const { return 500.0 * static_cast<double>(slot) - 500; }
  double arrival(size_t slot) const {
    return start_of(slot) + 500 + state_->load.slots[slot].delay;
  }
  // Of a code block: thousand cycles.
  double cycles(bool is_p, uint64_t active_rows, uint16_t lifting_size, double iterations) const;
  double due(size_t slot) const { return start_of(slot) + 2'500; }
  double half() const { return is_wide_ ? 1 : 0.5; }

  // Keeps the thread on one CPU: PoolCore looks whether it runs on the CPU of a worker. CorePool
  // does so for each of its objects; from one to the next the thread must not move either.
  class Pinned {
   public:
    Pinned();
    Pinned(const Pinned&) = delete;
    Pinned& operator=(const Pinned&) = delete;
    ~Pinned();

   private:
    cpu_set_t before_{};
  };

  const Pinned pinned_;
  const bool is_wide_;
  std::unique_ptr<CellContext> cell_;
  SlotClock clock_;
  Notifier wake_{0};
  SerialExecutor completions_{1, wake_};
  IndUlRing ind_ul_;
  UlIndications indications_{ind_ul_};
  BackEnd back_end_{*this};
  AlignedVector<std::byte> soft_, blocks_;
  std::unique_ptr<BufferPool> tb_ul_;
  std::unique_ptr<HarqBuffer> harq_;
  std::unique_ptr<UlDecoding> decoding_;
  AlignedVector<int8_t> llrs_;

  std::array<UlTtiRequest, 2> requests_;
  std::array<std::vector<Tb>, 2> tbs_;
  std::unique_ptr<State> state_;
};

}  // namespace gstack::phy::test
