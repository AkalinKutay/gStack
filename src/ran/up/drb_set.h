#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>

#include "common/rt/rt_path.h"
#include "common/types.h"
#include "ran/api/types.h"

namespace gstack::ran::up {

// The DRBs of all UEs have places in one table.
inline constexpr size_t kPlaces = kMaxUe * kMaxDrb;

// A set of places. Whoever serves its members in turn starts the search behind the last one served.
class DrbSet {
 public:
  static constexpr size_t kParts = kPlaces / 64;

  GSTACK_RT void add(size_t place) noexcept { parts_[place / 64] |= bit(place); }
  GSTACK_RT void remove(size_t place) noexcept { parts_[place / 64] &= ~bit(place); }
  GSTACK_RT bool contains(size_t place) const noexcept {
    return (parts_[place / 64] & bit(place)) != 0;
  }
  GSTACK_RT bool empty() const noexcept {
    uint64_t all = 0;
    for (const uint64_t part : parts_) {
      all |= part;
    }
    return all == 0;
  }

  // The first member from `from` on, round the end if there is none. Not for an empty set.
  GSTACK_RT size_t next(size_t from) const noexcept {
    from %= kPlaces;
    size_t part = from / 64;
    uint64_t bits = parts_[part] & (~uint64_t{0} << (from % 64));
    for (size_t i = 0; bits == 0; ++i) {
      GSTACK_ASSERT(i <= kParts && "the set is empty");
      part = (part + 1) % kParts;
      bits = parts_[part];
    }
    return part * 64 + static_cast<size_t>(std::countr_zero(bits));
  }

  // The members of the other set in one part of the table, at most 64.
  GSTACK_RT void add_part(const DrbSet& other, size_t part) noexcept {
    parts_[part] |= other.parts_[part];
  }
  // Behind the last part with a member; 0: empty.
  GSTACK_RT size_t parts_in_use() const noexcept {
    size_t parts = kParts;
    while (parts != 0 && parts_[parts - 1] == 0) {
      --parts;
    }
    return parts;
  }

 private:
  static constexpr uint64_t bit(size_t place) noexcept { return uint64_t{1} << (place % 64); }

  std::array<uint64_t, kParts> parts_{};
};

}  // namespace gstack::ran::up
