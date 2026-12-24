#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "ran/mac/dci/dci_sizes.h"
#include "ran/mac/tables/tbs.h"

namespace gstack::ran {

// A set of PRBs of the carrier.
class RbMask {
 public:
  static constexpr size_t kSize = 128;
  static_assert(kMaxCarrierPrb <= kSize);

  constexpr RbMask() noexcept = default;
  GSTACK_RT static constexpr RbMask range(size_t first, size_t n) noexcept {
    GSTACK_ASSERT(first <= kSize && n <= kSize - first);
    const RbMask end = below(first + n);
    const RbMask start = below(first);
    return RbMask(end.words_[0] & ~start.words_[0], end.words_[1] & ~start.words_[1]);
  }
  GSTACK_RT static constexpr RbMask of(RbRange range) noexcept {
    return RbMask::range(range.start, range.n_rb);
  }

  constexpr bool empty() const noexcept { return (words_[0] | words_[1]) == 0; }
  constexpr bool test(size_t rb) const noexcept {
    return rb < kSize && (words_[rb / 64] >> (rb % 64) & 1U) != 0;
  }
  constexpr size_t count() const noexcept {
    return static_cast<size_t>(std::popcount(words_[0])) +
           static_cast<size_t>(std::popcount(words_[1]));
  }
  constexpr bool intersects(const RbMask& other) const noexcept { return !(*this & other).empty(); }
  constexpr RbMask without(const RbMask& other) const noexcept {
    return RbMask(words_[0] & ~other.words_[0], words_[1] & ~other.words_[1]);
  }
  friend constexpr RbMask operator&(const RbMask& a, const RbMask& b) noexcept {
    return RbMask(a.words_[0] & b.words_[0], a.words_[1] & b.words_[1]);
  }
  friend constexpr RbMask operator|(const RbMask& a, const RbMask& b) noexcept {
    return RbMask(a.words_[0] | b.words_[0], a.words_[1] | b.words_[1]);
  }
  constexpr RbMask& operator|=(const RbMask& other) noexcept { return *this = *this | other; }
  friend constexpr bool operator==(const RbMask&, const RbMask&) = default;

  // First run of RBs in the set that ends after `from`, cut to start there at the earliest.
  // n_rb = 0: there is none.
  GSTACK_RT constexpr RbRange run_from(size_t from) const noexcept {
    const size_t start = next(from, false);
    return {static_cast<uint16_t>(start), static_cast<uint16_t>(next(start, true) - start)};
  }

 private:
  constexpr RbMask(uint64_t low, uint64_t high) noexcept : words_{low, high} {}
  static constexpr RbMask below(size_t n) noexcept {
    constexpr uint64_t kAll = ~uint64_t{0};
    return RbMask(n >= 64 ? kAll : (uint64_t{1} << n) - 1, n >= kSize ? kAll
                                                           : n > 64 ? (uint64_t{1} << (n - 64)) - 1
                                                                    : 0);
  }
  // First RB at or after `from` that is in the set, or with `absent` that is not; kSize: none.
  constexpr size_t next(size_t from, bool absent) const noexcept {
    for (size_t word = from / 64; word < 2; ++word) {
      const uint64_t bits = (absent ? ~words_[word] : words_[word]) &
                            (word == from / 64 ? ~uint64_t{0} << (from % 64) : ~uint64_t{0});
      if (bits != 0) {
        return 64 * word + static_cast<size_t>(std::countr_zero(bits));
      }
    }
    return kSize;
  }

  std::array<uint64_t, 2> words_{};
};

// The longest run, the lowest one of equals; n_rb = 0: the set is empty.
GSTACK_RT constexpr RbRange longest_run(const RbMask& mask) noexcept {
  RbRange longest{0, 0};
  for (RbRange run = mask.run_from(0); run.n_rb != 0; run = mask.run_from(run.start + run.n_rb)) {
    longest = run.n_rb > longest.n_rb ? run : longest;
  }
  return longest;
}

// The lowest n_rb RBs in a row; nullopt: there is no such run.
GSTACK_RT constexpr std::optional<RbRange> first_run(const RbMask& mask, uint16_t n_rb) noexcept {
  for (RbRange run = mask.run_from(0); run.n_rb != 0; run = mask.run_from(run.start + run.n_rb)) {
    if (run.n_rb >= n_rb) {
      return RbRange{run.start, n_rb};
    }
  }
  return std::nullopt;
}

}  // namespace gstack::ran
