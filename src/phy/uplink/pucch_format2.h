#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "phy/api/messages.h"
#include "phy/common/resource_grid.h"
#include "phy/polar/polar_scl.h"
#include "phy/polar/short_block.h"
#include "phy/uplink/pucch_channel.h"
#include "phy/uplink/pucch_layout.h"
#include "phy/uplink/pucch_tables.h"

namespace gstack::phy::detail {

// PUCCH format 2 (phy.md 3.4): the decisions about DTX and the decoding. The channel estimate comes
// from PucchChannel. Internal to uplink/: PucchReceiver is the interface.
class PucchFormat2 {
 public:
  PucchFormat2();

  // Writes all bits, HARQ-ACK, SR and CSI, to payload if the state is Present.
  GSTACK_RT PucchResult receive(const ResourceGrid& grid, const PucchPdu& pdu,
                                const PucchLayout& layout, uint8_t* payload) noexcept;

 private:
  static constexpr size_t kMaxSymbols = kMaxFormat2Symbols * kMaxFormat2Data;

  PucchChannel channel_;
  PolarSclDecoder polar_{};
  // Of PucchChannel::Measured::ratio: up to 11 bits or more, by resource blocks - 1, antennas - 1,
  // and one symbol, two with hopping or two without.
  std::array<std::array<std::array<std::array<float, 3>, kMaxPucchRx>, kMaxFormat2Rbs>, 2>
      ratio_thresholds_{};
  // Of ShortBlockResult::correlation, by min(E, 32) / 32 = 1/2 or 1 and number of bits.
  std::array<std::array<float, kMaxShortBlockBits + 1>, 2> correlation_thresholds_{};

  alignas(kCacheLine) std::array<cf32, kMaxSymbols> symbols_{};
  alignas(kCacheLine) std::array<float, kMaxSymbols> noise_var_{};
  alignas(kCacheLine) std::array<int8_t, 2 * kMaxSymbols> llr_{};
};

}  // namespace gstack::phy::detail
