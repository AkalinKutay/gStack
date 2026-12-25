#include "ran/mac/sched/link/ul_buffer.h"

#include <algorithm>

namespace gstack::ran {

void UlBuffer::reset() noexcept {
  for (Grant& grant : grants_) {
    grant.bytes = 0;
  }
}

void UlBuffer::on_grant(uint8_t harq_id, uint32_t tb_bytes) noexcept {
  GSTACK_ASSERT(harq_id < kMaxHarq);
  grants_[harq_id] = {.number = ++last_number_, .bytes = tb_bytes};
}

void UlBuffer::on_done(uint8_t harq_id) noexcept {
  GSTACK_ASSERT(harq_id < kMaxHarq);
  grants_[harq_id].bytes = 0;
}

bool UlBuffer::on_report(uint8_t harq_id, const BufferStatus& status, SlotPoint now) noexcept {
  GSTACK_ASSERT(harq_id < kMaxHarq);
  const uint32_t number = grants_[harq_id].number;
  if (number < reported_) {
    return false;
  }
  reported_ = number;
  take(status, now);
  return true;
}

void UlBuffer::on_msg3_report(const BufferStatus& status, SlotPoint now) noexcept {
  reported_ = ++last_number_;
  take(status, now);
}

void UlBuffer::take(const BufferStatus& status, SlotPoint now) noexcept {
  for (size_t lcg = 0; lcg < kMaxLcg; ++lcg) {
    if ((uint32_t{status.known} >> lcg & 1U) == 0) {
      continue;
    }
    if (bytes_[lcg] == 0) {
      since_[lcg] = now;
    }
    bytes_[lcg] = status.bytes[lcg];
  }
}

void UlBuffer::on_sdu(uint8_t harq_id, uint8_t lcg, uint32_t bytes, SlotPoint now) noexcept {
  GSTACK_ASSERT(harq_id < kMaxHarq && lcg < kMaxLcg);
  since_[lcg] = now;
  if (grants_[harq_id].number > reported_ && bytes_[lcg] != kInf32) {
    bytes_[lcg] -= std::min(bytes_[lcg], bytes);
  }
}

uint32_t UlBuffer::wait_us(size_t lcg, SlotPoint now) const noexcept {
  constexpr uint32_t kSlotUs = 500;
  return bytes_[lcg] == 0
             ? 0
             : kSlotUs * static_cast<uint32_t>(std::max(0, slot_distance(now, since_[lcg])));
}

uint32_t UlBuffer::granted_bytes() const noexcept {
  uint32_t sum = 0;
  for (const Grant& grant : grants_) {
    sum += grant.number > reported_ ? grant.bytes : 0;
  }
  return sum;
}

}  // namespace gstack::ran
