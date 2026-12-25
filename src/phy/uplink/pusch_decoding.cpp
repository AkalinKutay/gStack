#include "phy/uplink/pusch_decoding.h"

#include <algorithm>
#include <atomic>
#include <bit>

#include "phy/crc/crc.h"
#include "phy/ldpc/rate_match.h"

namespace gstack::phy {
namespace {

constexpr uint32_t all_blocks(uint32_t n_blocks) noexcept { return (1U << n_blocks) - 1U; }

}  // namespace

UlPlanTb plan_tb(const PuschPdu& pdu, const PuschGrant& grant, const HarqBuffer& harq) noexcept {
  const HarqRecord* const record = pdu.new_data ? nullptr : harq.find(pdu.rnti, pdu.harq_id);
  const uint32_t n_blocks = grant.segmentation.n_blocks;
  const uint32_t decoded =
      record == nullptr ? 0 : static_cast<uint32_t>(std::popcount(record->cb_ok_mask));
  return {.ready_ns = 0,
          .active_rows = grant.rows | (record == nullptr ? 0 : record->active_rows),
          .lifting_size = grant.segmentation.lifting_size,
          .base_graph = grant.segmentation.base_graph,
          .n_cb = static_cast<uint8_t>(n_blocks - decoded)};
}

void combine(const PuschGrant& grant, std::span<const int8_t> ul_sch, HarqRecord& record) noexcept {
  GSTACK_ASSERT(ul_sch.size() == grant.g_bits && record.job == nullptr);
  size_t at = 0;
  for (uint32_t r = 0; r < grant.segmentation.n_blocks; ++r) {
    const uint32_t e = grant.coded_bits(r);
    if ((uint32_t{record.cb_ok_mask} >> r & 1U) == 0) {
      rate_dematch(grant.rate_matching, ul_sch.subspan(at, e), record.empty, record.llr(r));
    }
    at += e;
  }
  record.active_rows |= grant.rows;
  record.empty = false;
}

void describe_job(HarqRecord& record, LdpcJob& job) noexcept {
  GSTACK_ASSERT(record.tb && !record.empty && record.job == nullptr);
  const LdpcSegmentation& code = record.segmentation;
  job.base_graph = code.base_graph;
  job.lifting_size = code.lifting_size;
  job.n_cb = code.n_cb;
  job.info_bits = code.info_bits;
  job.filler_bits = code.filler_bits;
  job.out_bits = code.out_bits;
  job.active_rows = record.active_rows;
  job.crc = code.crc;
  // relaxed: submit() publishes the job.
  job.cancel.store(false, std::memory_order_relaxed);
  job.cbs.clear();
  uint8_t* const tb = record.tb.bytes().data();
  for (uint32_t r = 0; r < code.n_blocks; ++r) {
    if ((uint32_t{record.cb_ok_mask} >> r & 1U) == 0) {
      job.cbs.push_back({.llr = record.llr(r),
                         .bits = tb + size_t{r} * (code.out_bits / 8U),
                         .status = CbStatus::NotDecoded,
                         .iterations = 0});
    }
  }
  job.cbs_left.store(static_cast<uint8_t>(job.cbs.size()), std::memory_order_relaxed);
  record.job = &job;
}

bool conclude(LdpcJob& job, HarqRecord& record, HarqBuffer& harq, CrcEntry& crc,
              BufferRef& tb) noexcept {
  GSTACK_ASSERT(record.job == &job);
  record.job = nullptr;
  const LdpcSegmentation& code = record.segmentation;
  crc.tb_ok = false;
  crc.deadline_hit = false;
  crc.n_cb = code.n_blocks;
  crc.cb_ok_mask = 0;
  crc.ldpc_iterations = 0;
  // acquire: pairs with the release of HarqBuffer; both run in the same thread in CpuL1.
  if (job.cancel.load(std::memory_order_acquire)) {
    crc.pusch.state = DetState::NotProcessed;
    if (record.detached) {
      harq.close(record);
    }
    return false;
  }

  size_t next = 0;
  for (uint32_t r = 0; r < code.n_blocks; ++r) {
    if ((uint32_t{record.cb_ok_mask} >> r & 1U) != 0) {
      continue;
    }
    const LdpcCodeBlock& block = job.cbs[next++];
    crc.deadline_hit = crc.deadline_hit || block.status == CbStatus::NotDecoded;
    crc.ldpc_iterations = std::max(crc.ldpc_iterations, block.iterations);
    if (block.status == CbStatus::Ok) {
      record.cb_ok_mask = static_cast<uint16_t>(record.cb_ok_mask | 1U << r);
    }
  }
  crc.pusch.state = DetState::Present;
  crc.cb_ok_mask = record.cb_ok_mask;
  if (record.cb_ok_mask != all_blocks(code.n_blocks)) {
    return false;
  }
  const uint8_t* const bytes = record.tb.bytes().data();
  // The CRC of a single code block is that of the TB.
  if (code.n_blocks > 1 && gstack::phy::crc(CrcType::Crc24A, bytes, code.tb_bits + 24U) != 0) {
    // One of the code blocks is wrong in spite of its CRC, and nobody knows which: the next
    // transmission has to decode all of them.
    record.cb_ok_mask = 0;
    return false;
  }
  crc.tb_ok = true;
  record.tb.set_window(0, code.tb_bits / 8);
  tb = record.tb.release();
  harq.close(record);
  return true;
}

}  // namespace gstack::phy
