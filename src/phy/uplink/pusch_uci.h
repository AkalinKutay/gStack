#pragma once

// UCI out of the LLRs of a PUSCH: the way back through the multiplexing of TS 38.212 V17.13.0 6.2.7
// and the channel codes of 6.3.2 (phy.md 3.3, steps 9 and 10; 3.4, step 7). Internal to uplink/:
// PuschReceiver is the interface.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "phy/api/messages.h"
#include "phy/polar/polar_scl.h"
#include "phy/uplink/pusch_grant.h"

namespace gstack::phy::detail {

// In dB, and finite for whatever was received.
inline float to_db(float ratio) noexcept {
  return 10 * std::log10(std::clamp(ratio, 1e-30F, 1e30F));
}

// One object per thread: working memory only.
class PuschUciReceiver {
 public:
  explicit PuschUciReceiver(size_t max_n_rb);

  // llr: LLRs of all elements of the PUSCH after descrambling, by OFDM symbol and subcarrier;
  // sequence: the scrambling sequence, which says how the placeholders y were sent. Decodes the
  // parts of entry, which have their sizes and places in the payload already, and leaves the
  // grant.g_bits LLRs of the UL-SCH at the beginning of llr. dmrs_margin_db: of the detection of
  // the PUSCH.
  GSTACK_RT void receive(const PuschGrant& grant, std::span<int8_t> llr, const uint8_t* sequence,
                         float dmrs_margin_db, UciEntry& entry) noexcept;

 private:
  // The elements of one part in the order of its coded bits; their LLRs go to coded_. Returns the
  // number of LLRs.
  GSTACK_RT size_t collect(PuschUciPart part, const PuschGrant& grant, std::span<int8_t> llr,
                           const uint8_t* sequence, size_t n_bits) noexcept;
  GSTACK_RT void decode(std::span<const int8_t> llr, size_t qam_order, float dmrs_margin_db,
                        UciPart& part, uint8_t* payload) noexcept;
  GSTACK_RT void close_gaps(const PuschGrant& grant, std::span<int8_t> llr) noexcept;

  PolarSclDecoder polar_{};
  std::array<uint32_t, kSymbolsPerSlot + 1> first_re_{};  // by symbol of the PUSCH
  AlignedVector<uint8_t> state_;                          // of every element: kTaken, kReserved
  AlignedVector<int8_t> coded_;
};

}  // namespace gstack::phy::detail
