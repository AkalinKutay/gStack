#include "phy/polar/encoder_uci.h"

#include <algorithm>
#include <array>

#include "phy/crc/crc.h"
#include "phy/polar/rate_match.h"

namespace gstack::phy {

void copy_bits(const uint8_t* from, size_t from_bit, uint8_t* to, size_t to_bit,
               size_t count) noexcept {
  for (size_t i = 0; i < count; ++i) {
    const size_t source = from_bit + i;
    const size_t target = to_bit + i;
    const uint32_t bit = uint32_t{from[source / 8]} >> (7 - source % 8) & 1;
    const uint32_t kept = to[target / 8] & ~(uint32_t{0x80} >> target % 8);
    to[target / 8] = static_cast<uint8_t>(kept | bit << (7 - target % 8));
  }
}

bool uci_polar_encode(const uint8_t* a, size_t a_bits, size_t e_uci, uint8_t* g) noexcept {
  if (a_bits < kMinPolarUciBits || a_bits > kMaxPolarUciBits) {
    return false;
  }
  const UciPolarLayout layout = uci_polar_layout(a_bits, e_uci);
  PolarCode code;
  if (layout.e > kMaxPolarE || !make_polar_code(polar_uci_params(layout.k, layout.e), code)) {
    return false;
  }
  const size_t length = crc_length(layout.crc);
  const size_t payload = layout.k - length;
  std::fill_n(g, (e_uci + 7) / 8, uint8_t{0});
  size_t from = 0;
  for (size_t block = 0; block < layout.code_blocks; ++block) {
    std::array<uint8_t, kMaxPolarN / 8> c{};
    const size_t filler = block == 0 ? layout.filler_bits : 0;
    copy_bits(a, from, c.data(), filler, payload - filler);
    from += payload - filler;
    const uint32_t parity = crc(layout.crc, c.data(), payload);
    for (size_t i = 0; i < length; ++i) {
      const size_t at = payload + i;
      const uint32_t bit = parity >> (length - 1 - i) & 1;
      c[at / 8] = static_cast<uint8_t>(c[at / 8] | bit << (7 - at % 8));
    }
    PolarBits d;
    polar_encode(code, c.data(), d);
    std::array<uint8_t, kMaxPolarE / 8> f{};
    polar_rate_match(code, d, f.data());
    copy_bits(f.data(), 0, g, block * layout.e, layout.e);
  }
  return true;
}

}  // namespace gstack::phy
