#include "core/udm/arpf/sqn.h"

namespace gstack::core::udm {
namespace {

constexpr int kIndBits = 5;
constexpr Sqn kIndMask = (Sqn{1} << kIndBits) - 1;
constexpr Sqn kMaxSeq = (Sqn{1} << (48 - kIndBits)) - 1;
constexpr Sqn kDelta = Sqn{1} << 28;

}  // namespace

std::optional<Sqn> next_sqn(Sqn sqn) noexcept {
  const Sqn seq = sqn >> kIndBits;
  if (seq >= kMaxSeq) {
    return std::nullopt;
  }
  return (seq + 1) << kIndBits | ((sqn + 1) & kIndMask);
}

bool usim_accepts(Sqn sqn, Sqn sqn_ms) noexcept {
  const Sqn seq = sqn >> kIndBits;
  const Sqn seq_ms = sqn_ms >> kIndBits;
  return seq > seq_ms && seq - seq_ms <= kDelta;
}

}  // namespace gstack::core::udm
