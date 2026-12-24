#include "ran/mac/sched/pucch/codebook.h"

namespace gstack::ran {

AckCodebook type2_codebook(uint8_t n, uint8_t received, uint8_t ul_dai) noexcept {
  GSTACK_ASSERT(n <= kMaxAcks);
  AckCodebook codebook{};
  // The names of 9.1.3.1: j counts the wraps of the DAI.
  uint32_t j = 0;
  uint32_t v_temp = 0;
  for (uint32_t i = 0; i < n; ++i) {
    if ((uint32_t{received} >> i & 1U) == 0) {
      continue;
    }
    const uint32_t v_c_dai = i % 4 + 1;
    j += v_c_dai <= v_temp ? 1U : 0U;
    v_temp = v_c_dai;
    codebook.bit[i] = static_cast<uint8_t>(4 * j + v_c_dai - 1);
  }
  uint32_t v_temp2 = v_temp;
  if (ul_dai != kNoUlDai) {
    // 9.1.3.2: with DAI 4 and no DCI at all the UE has nothing to report.
    v_temp2 = ul_dai == 3 && v_temp == 0 ? 0 : ul_dai + 1U;
  }
  j += v_temp2 < v_temp ? 1U : 0U;
  codebook.n_bits = static_cast<uint8_t>(4 * j + v_temp2);
  return codebook;
}

}  // namespace gstack::ran
