#pragma once

// All steps of phy.md 3.3 in the order in which l1-ul takes them, for one PUSCH at a time. The LDPC
// decoder is the one of CpuL1 without workers: it decodes in the calling thread.

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "common/buffer/pool.h"
#include "common/exec/executor.h"
#include "common/rt/guard.h"
#include "common/types.h"
#include "phy/api/messages.h"
#include "phy/common/resource_grid.h"
#include "phy/uplink/harq_buffer.h"
#include "phy/uplink/pusch_decoding.h"
#include "phy/uplink/pusch_grant.h"
#include "phy/uplink/pusch_receiver.h"
#include "tests/phy/ldpc_decoder/decoder_test_util.h"

namespace gstack::phy::test {

inline constexpr uint16_t kMaxRb = 106;

struct HarqMemory {
  explicit HarqMemory(const HarqBuffer::Limits& limits, uint32_t n_blocks)
      : soft(HarqBuffer::required_bytes(limits)),
        blocks(BufferPool::required_bytes(16384, n_blocks)),
        pool(std::move(BufferPool::create("tb_ul", 16384, n_blocks, blocks).value())),
        harq(limits, soft, *pool) {
    pool->bind_owner();
  }

  AlignedVector<std::byte> soft, blocks;
  std::unique_ptr<BufferPool> pool;
  HarqBuffer harq;
};

struct Received {
  bool valid = false;  // false: InvalidPdu
  CrcEntry crc{};
  UciEntry uci{};
  std::vector<uint8_t> tb;  // of the RxDataEntry
};

class PuschChain {
 public:
  explicit PuschChain(size_t n_rx, uint8_t iterations = 8)
      : iterations_(iterations),
        receiver_(n_rx, kMaxRb),
        reception_(kMaxRb),
        memory_({.max_ue = 1, .max_ul_harq = 16, .max_carrier_n_rb = kMaxRb}, 8) {}

  Received receive(const PuschCell& cell, uint8_t slot, const PuschPdu& pdu,
                   const ResourceGrid& grid) {
    Received result;
    BufferRef tb{};
    {
      const rt::RtScope scope;
      result.valid = make_pusch_grant(cell, slot, pdu, grant_) && memory_.harq.accepts(pdu, grant_);
      if (!result.valid) {
        return result;
      }
      receiver_.receive(grid, pdu, grant_, reception_);
      result.crc = reception_.crc;
      result.uci = reception_.uci;
      if (result.crc.pusch.state != DetState::Present) {
        memory_.harq.miss(pdu);
        return result;
      }
      HarqRecord* const record = memory_.harq.record_for(pdu, grant_);
      combine(grant_, reception_.ul_sch(), *record);
      describe_job(*record, job_);
      job_.deadline_ns = UINT64_MAX;
      job_.iteration_limit.store(iterations_);
      job_.completion = &executor_;
      job_.on_done = [](uint32_t) noexcept {};
    }
    // The decoder has rt_guard tests of its own.
    GSTACK_ASSERT(decoder_->submit(job_));
    {
      const rt::RtScope scope;
      static_cast<void>(
          conclude(job_, *memory_.harq.find(pdu.rnti, pdu.harq_id), memory_.harq, result.crc, tb));
    }
    if (result.crc.tb_ok) {
      const BufferPtr block = BufferPtr::adopt(tb);
      result.tb.assign(block.bytes().begin(), block.bytes().end());
    }
    return result;
  }

  HarqBuffer& harq() { return memory_.harq; }
  const PuschGrant& grant() const { return grant_; }
  const PuschReception& reception() const { return reception_; }

 private:
  uint8_t iterations_;
  PuschReceiver receiver_;
  PuschReception reception_;
  HarqMemory memory_;
  PuschGrant grant_{};
  SteppedDecoder decoder_;
  InlineExecutor executor_;
  LdpcJob job_{};
};

inline Bits payload_bits(const UciEntry& entry, const UciPart& part) {
  Bits bits;
  for (size_t i = 0; i < part.n_bits; ++i) {
    bits.push_back(static_cast<uint8_t>(
        entry.payload.at((part.bit_offset + i) / 8) >> (7 - (part.bit_offset + i) % 8) & 1));
  }
  return bits;
}

}  // namespace gstack::phy::test
