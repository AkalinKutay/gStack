#include "core/nas/bit_rate.h"

namespace gstack::core::nas {
namespace {

constexpr uint32_t kLastUnit = 25;  // 256 Pbit/s

// 1: 1 kbit/s, 2: 4 kbit/s, ... 5: 256 kbit/s, 6: 1 Mbit/s, ...
constexpr uint64_t unit_size(uint32_t unit) noexcept {
  uint64_t size = 1000;
  for (uint32_t i = 0; i < (unit - 1) / 5; ++i) {
    size *= 1000;
  }
  return size << 2 * ((unit - 1) % 5);
}
static_assert(unit_size(kLastUnit) == 256'000'000'000'000'000);

}  // namespace

void encode_bit_rate(Writer& writer, uint64_t rate) noexcept {
  for (uint32_t unit = 1;; ++unit) {
    const uint64_t size = unit_size(unit);
    const uint64_t value = rate / size + (rate % size != 0 ? 1 : 0);
    if (value <= 0xFFFF) {  // true for the last unit
      writer.u8(unit);
      writer.u16(static_cast<uint32_t>(value));
      return;
    }
  }
}

uint64_t decode_bit_rate(Reader& reader) noexcept {
  // 0 counts as 1 kbit/s, a unit that is not defined as 256 Pbit/s.
  const uint32_t unit = std::clamp<uint32_t>(reader.u8(), 1, kLastUnit);
  const uint64_t value = reader.u16();
  uint64_t rate = 0;
  if (__builtin_mul_overflow(value, unit_size(unit), &rate)) {
    return std::numeric_limits<uint64_t>::max();
  }
  return rate;
}

}  // namespace gstack::core::nas
