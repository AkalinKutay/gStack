#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "common/buffer/buffer_ptr.h"
#include "common/buffer/pool.h"
#include "common/rt/rt_path.h"
#include "common/types.h"
#include "phy/api/messages.h"
#include "phy/common/limits.h"
#include "phy/ldpc/decoder.h"
#include "phy/ldpc/segmentation.h"
#include "phy/uplink/pusch_grant.h"

namespace gstack::phy {

// One UL HARQ process with received LLRs (phy.md 6.1). HarqBuffer opens and closes it, combine()
// and conclude() work on it.
struct HarqRecord {
  uint16_t rnti = 0;
  uint8_t harq_id = 0;
  LdpcSegmentation segmentation{};
  uint32_t tbs_lbrm_bytes = 0;
  bool empty = true;         // no LLRs yet: the next transmission clears the soft buffer first
  uint64_t active_rows = 0;  // of all transmissions so far
  uint16_t cb_ok_mask = 0;   // code blocks whose bits are in tb
  BufferPtr tb;              // block of tb_ul; empty if the pool was
  LdpcJob* job = nullptr;    // the decoder is at work
  bool detached = false;     // its process has gone on without it; closed when the job ends
  int8_t* soft = nullptr;

  // Between two code blocks: the largest N_cb, 66 * 384 (TS 38.212 V17.13.0 5.3.2), which is a
  // multiple of the cache line.
  static constexpr size_t kStride = size_t{66} * 384;
  int8_t* llr(size_t r) const noexcept { return soft + r * kStride; }
};

// The soft buffers and the records of all UL HARQ processes. Everything runs in the thread that
// owns the pool tb_ul, l1-ul.
class HarqBuffer {
 public:
  struct Limits {  // of L1Options
    uint16_t max_ue;
    uint8_t max_ul_harq;
    uint16_t max_carrier_n_rb;
  };
  // Records beyond one per process: those detached while they are decoded, at most all PUSCHs of
  // two UL slots.
  static constexpr size_t kDetached = 2 * kMaxPusch;

  // Code blocks of the largest transport block that the cell has on so many resource blocks
  // (phy.md 6.5).
  static size_t max_code_blocks(uint16_t n_rb) noexcept;
  // Of the memory for the constructor.
  static size_t required_bytes(const Limits& limits) noexcept;

  // memory: aligned to kCacheLine; it and the pool outlive the object.
  HarqBuffer(const Limits& limits, std::span<std::byte> memory, BufferPool& tb_ul);

  // False: InvalidPdu. The TB has more code blocks than a soft buffer holds, or it continues a
  // record of another size, base graph or TBS_LBRM, or one that the decoder still works on.
  [[nodiscard]] GSTACK_RT bool accepts(const PuschPdu& pdu, const PuschGrant& grant) const noexcept;

  // The record of the process; nullptr if it has none.
  GSTACK_RT HarqRecord* find(uint16_t rnti, uint8_t harq_id) noexcept;
  GSTACK_RT const HarqRecord* find(uint16_t rnti, uint8_t harq_id) const noexcept;

  // A PUSCH that accepts() let through was detected. Returns the record for combine(): the present
  // one for a retransmission, a new one for a new TB or without a present one. It has a block of
  // tb_ul if the pool has one left; without, the LLRs are kept, but nothing can be decoded
  // (PoolExhausted). nullptr if more processes are in use than the limits allow.
  [[nodiscard]] GSTACK_RT HarqRecord* record_for(const PuschPdu& pdu,
                                                 const PuschGrant& grant) noexcept;

  // The PUSCH was not received: Dtx, a late request or an invalid PDU. A new TB still ends the old
  // one.
  GSTACK_RT void miss(const PuschPdu& pdu) noexcept;

  // Closes the records of these processes; those that are being decoded are detached and their
  // jobs cancelled.
  GSTACK_RT void release(const HarqRelease& release) noexcept;
  GSTACK_RT void release_all() noexcept;  // Stop

  // The record is not needed any more: its TB was right, or it is detached and its job has ended.
  GSTACK_RT void close(HarqRecord& record) noexcept;

  // Records in use, the detached ones included.
  size_t size() const noexcept { return records_.size() - free_.size(); }

 private:
  GSTACK_RT void drop(HarqRecord& record) noexcept;
  // The number of records if there is none.
  GSTACK_RT size_t position_of(uint16_t rnti, uint8_t harq_id) const noexcept;
  size_t index_of(const HarqRecord& record) const noexcept {
    return static_cast<size_t>(&record - records_.data());
  }

  const size_t blocks_per_record_;
  BufferPool& tb_ul_;
  std::vector<HarqRecord> records_;
  // By record: RNTI and process in one number, or kNoKey if find() must not see it.
  std::vector<uint32_t> keys_;
  std::vector<uint16_t> free_;
};

}  // namespace gstack::phy
