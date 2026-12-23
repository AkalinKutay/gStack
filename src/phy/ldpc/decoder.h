#pragma once

#include <atomic>
#include <cstdint>
#include <span>

#include "common/exec/executor.h"
#include "common/exec/task.h"
#include "common/rt/rt_path.h"
#include "common/types.h"
#include "phy/common/cb_crc.h"
#include "phy/common/limits.h"
#include "phy/ldpc/ul_plan.h"

// The LDPC decoder of CpuL1 (phy.md 4.1). l1-ul submits a job and goes on; the completion comes
// back to its executor. L2 and CudaL1 do not use this interface.
namespace gstack::phy {

// NotDecoded: deadline, cancellation or an error of the back end.
enum class CbStatus : uint8_t { Ok, CrcFail, NotDecoded };

struct LdpcCodeBlock {
  // n_cb LLRs in the order of the circular buffer, TS 38.212 V17.13.0 5.4.2.1; positive: bit 0.
  // Filler bits are 0. The back end only reads.
  const int8_t* llr;
  uint8_t* bits;       // out_bits / 8 bytes of the tb_ul block, first bit most significant
  CbStatus status;     // out
  uint8_t iterations;  // out
};

// Code blocks of one TB that are still to decode. Lives in an array of kMaxLdpcJobs of l1-ul.
struct LdpcJob {
  uint8_t base_graph;
  uint16_t lifting_size, n_cb;      // Z_c, N_cb
  uint16_t info_bits, filler_bits;  // K' = K - F with the CRC, F
  uint16_t out_bits;                // written to bits: K' - 24 for Crc24B, else K'
  uint64_t active_rows;             // bit r: row r of the base graph takes part
  CbCrc crc;
  uint64_t deadline_ns;                  // CLOCK_MONOTONIC
  std::atomic<bool> cancel;              // written by l1-ul only
  std::atomic<uint8_t> iteration_limit;  // written by l1-ul only; only rises while the job runs
  // Unfinished code blocks, for raise_ul. l1-ul sets it before submit; a worker counts down before
  // it reports the block to the join counter, because the job may be reused right after that.
  std::atomic<uint8_t> cbs_left;
  StaticVector<LdpcCodeBlock, kMaxCb> cbs;
  Executor* completion;
  Task on_done;
};

// The rules every back end keeps are in the contract table of phy.md 4.1.
class LdpcDecoder {
 public:
  virtual ~LdpcDecoder() = default;
  // l1-ul only; never blocks. true: on_done runs exactly once, also after a cancellation.
  // false: nothing was taken and on_done never runs.
  [[nodiscard]] GSTACK_RT virtual bool submit(LdpcJob&) noexcept = 0;
  // The time estimate for plan_ul and raise_ul; assigns nothing. alone: the given slot is running
  // and is the only work here; its TBs count the code blocks left, as if none had started.
  [[nodiscard]] GSTACK_RT virtual bool fits(std::span<const UlPlanSlot>,
                                            bool alone) const noexcept = 0;
};

}  // namespace gstack::phy
