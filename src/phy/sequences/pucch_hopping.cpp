#include "phy/sequences/pucch_hopping.h"

#include "phy/sequences/gold.h"

namespace gstack::phy {

uint32_t pucch_group(bool group_hopping, uint32_t hopping_id, uint32_t slot,
                     uint32_t hop) noexcept {
  uint32_t f_gh = 0;
  if (group_hopping) {
    f_gh = static_cast<uint32_t>(gold_word(hopping_id / 30, 8 * (2 * slot + hop)) & 0xFF);
  }
  return (f_gh + hopping_id) % 30;
}

std::array<uint8_t, 14> pucch_shift_hopping(uint32_t hopping_id, uint32_t slot) noexcept {
  std::array<uint8_t, 14> shifts{};
  uint64_t bits = 0;
  for (uint32_t l = 0; l < shifts.size(); ++l) {
    if (l % 8 == 0) {
      bits = gold_word(hopping_id, 8 * (14 * slot + l));
    }
    shifts[l] = static_cast<uint8_t>(bits % 256 % 12);
    bits >>= 8;
  }
  return shifts;
}

}  // namespace gstack::phy
