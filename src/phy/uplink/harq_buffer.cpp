#include "phy/uplink/harq_buffer.h"

#include <algorithm>
#include <atomic>
#include <optional>

#include "phy/common/resource_grid.h"
#include "phy/common/tb_size.h"

namespace gstack::phy {
namespace {

constexpr uint32_t kNoKey = UINT32_MAX;
constexpr uint32_t key_of(uint16_t rnti, uint8_t harq_id) noexcept {
  return uint32_t{rnti} << 8 | harq_id;
}

size_t count_records(const HarqBuffer::Limits& limits) noexcept {
  return size_t{limits.max_ue} * limits.max_ul_harq + HarqBuffer::kDetached;
}

}  // namespace

size_t HarqBuffer::max_code_blocks(uint16_t n_rb) noexcept {
  // 256QAM with the highest code rate, 948/1024: TS 38.214 V17.16.0 Table 5.1.3.1-2. Every PUSCH of
  // the cell that fills the slot has at least two symbols of DM-RS alone (phy.md 3.3): that leaves
  // 12 symbols with data.
  const uint32_t bits = expected_tb_bits(12 * kSubcarriersPerRb * n_rb, 9480, 8);
  const std::optional<LdpcSegmentation> largest = segment(1, bits / 8, 0);
  GSTACK_ASSERT(largest.has_value());
  return largest->n_blocks;
}

size_t HarqBuffer::required_bytes(const Limits& limits) noexcept {
  return count_records(limits) * max_code_blocks(limits.max_carrier_n_rb) * HarqRecord::kStride;
}

HarqBuffer::HarqBuffer(const Limits& limits, std::span<std::byte> memory, BufferPool& tb_ul)
    : blocks_per_record_(max_code_blocks(limits.max_carrier_n_rb)),
      tb_ul_(tb_ul),
      records_(count_records(limits)),
      keys_(records_.size(), kNoKey) {
  static_assert(HarqRecord::kStride % kCacheLine == 0);
  GSTACK_ASSERT(memory.size() >= required_bytes(limits) &&
                reinterpret_cast<uintptr_t>(memory.data()) % kCacheLine == 0);
  auto* const soft = reinterpret_cast<int8_t*>(memory.data());
  free_.reserve(records_.size());
  for (size_t i = records_.size(); i-- > 0;) {
    records_[i].soft = soft + i * blocks_per_record_ * HarqRecord::kStride;
    free_.push_back(static_cast<uint16_t>(i));
  }
}

bool HarqBuffer::accepts(const PuschPdu& pdu, const PuschGrant& grant) const noexcept {
  if (grant.segmentation.n_blocks > blocks_per_record_) {
    return false;
  }
  const HarqRecord* const record = pdu.new_data ? nullptr : find(pdu.rnti, pdu.harq_id);
  return record == nullptr ||
         (record->job == nullptr && record->segmentation.tb_bits == grant.segmentation.tb_bits &&
          record->segmentation.base_graph == grant.segmentation.base_graph &&
          record->tbs_lbrm_bytes == pdu.tbs_lbrm_bytes);
}

size_t HarqBuffer::position_of(uint16_t rnti, uint8_t harq_id) const noexcept {
  const auto at = std::find(keys_.begin(), keys_.end(), key_of(rnti, harq_id));
  return static_cast<size_t>(at - keys_.begin());
}

const HarqRecord* HarqBuffer::find(uint16_t rnti, uint8_t harq_id) const noexcept {
  const size_t i = position_of(rnti, harq_id);
  return i == records_.size() ? nullptr : &records_[i];
}

HarqRecord* HarqBuffer::find(uint16_t rnti, uint8_t harq_id) noexcept {
  const size_t i = position_of(rnti, harq_id);
  return i == records_.size() ? nullptr : &records_[i];
}

HarqRecord* HarqBuffer::record_for(const PuschPdu& pdu, const PuschGrant& grant) noexcept {
  HarqRecord* record = find(pdu.rnti, pdu.harq_id);
  if (record != nullptr && pdu.new_data) {
    drop(*record);
    record = nullptr;
  }
  if (record == nullptr) {
    if (free_.empty()) {
      return nullptr;
    }
    const size_t i = free_.back();
    free_.pop_back();
    keys_[i] = key_of(pdu.rnti, pdu.harq_id);
    record = &records_[i];
    record->rnti = pdu.rnti;
    record->harq_id = pdu.harq_id;
    record->segmentation = grant.segmentation;
    record->tbs_lbrm_bytes = pdu.tbs_lbrm_bytes;
    record->empty = true;
    record->active_rows = 0;
    record->cb_ok_mask = 0;
    record->detached = false;
  }
  if (!record->tb) {
    record->tb = tb_ul_.try_acquire();
    if (record->tb) {
      // The TB and its CRC; the decoder writes both.
      const uint32_t bytes =
          uint32_t{grant.segmentation.n_blocks} * grant.segmentation.out_bits / 8;
      record->tb.set_window(0, bytes);
    }
  }
  return record;
}

void HarqBuffer::miss(const PuschPdu& pdu) noexcept {
  if (HarqRecord* const record = pdu.new_data ? find(pdu.rnti, pdu.harq_id) : nullptr;
      record != nullptr) {
    drop(*record);
  }
}

void HarqBuffer::release(const HarqRelease& release) noexcept {
  for (size_t i = 0; i < keys_.size(); ++i) {
    if (keys_[i] != kNoKey && keys_[i] >> 8 == release.rnti &&
        (uint32_t{release.harq_mask} >> (keys_[i] & 0xFFU) & 1U) != 0) {
      drop(records_[i]);
    }
  }
}

void HarqBuffer::release_all() noexcept {
  for (size_t i = 0; i < keys_.size(); ++i) {
    if (keys_[i] != kNoKey) {
      drop(records_[i]);
    }
  }
}

// The process has no use for the record any more; the decoder may have.
void HarqBuffer::drop(HarqRecord& record) noexcept {
  if (record.job == nullptr) {
    close(record);
    return;
  }
  record.detached = true;
  record.job->cancel.store(true, std::memory_order_release);
  keys_[index_of(record)] = kNoKey;
}

void HarqBuffer::close(HarqRecord& record) noexcept {
  GSTACK_ASSERT(record.job == nullptr);
  record.tb.reset();
  const size_t i = index_of(record);
  keys_[i] = kNoKey;
  free_.push_back(static_cast<uint16_t>(i));
}

}  // namespace gstack::phy
