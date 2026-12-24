#pragma once

// The list decoder, written once on top of the operations of a kernel file. Only polar_scl_*.cpp
// include it. Their Ops live in an anonymous namespace, so every instance has internal linkage.
//
// Ops works on rows of eight values, one per path:
//   Rows    kRows rows of int8, the LLRs or bits (0 or -1) of neighbouring positions
//   Narrow  kNarrow positions of int8 without paths
//   Bytes   one row of uint8
//   Words   one row of int16
//   Sum     int8 rows added up to Words; SplitSum: even and odd rows apart

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "phy/polar/polar_scl_kernels.h"

namespace gstack::phy::detail {

template <class Ops>
class PolarListDecoder {
 public:
  PolarListDecoder(PolarSclState& state, const PolarCode& code) noexcept
      : s_(state), code_(code), top_(static_cast<unsigned>(std::countr_zero(code.n))) {
    for (size_t w = 0; w < code.parity.size(); ++w) {
      if (code.parity[w] != 0) {
        parity_end_ = w * 64 + static_cast<unsigned>(std::bit_width(code.parity[w]));
      }
    }
  }

  void run() noexcept {
    // Frozen subcodes leave their rows as they are.
    std::memset(s_.bits.data(), 0, code_.n * kPolarListSize);
    Ops::set_identity(s_.lanes);
    size_t first = 0;
    unsigned level = top_;
    for (;;) {
      const Subcode kind = classify(first, level);
      // A penalty that all paths share changes nothing.
      if (kind != Subcode::Frozen || !equal_paths_) {
        if (level != top_) {
          compute_llr(first, level);
        }
        if (kind == Subcode::Split) {
          --level;
          continue;
        }
        decide(kind, first, level);
      }
      while (level < top_ && (first >> level & 1) != 0) {
        join(first, level);
        first -= size_t{1} << level;
        ++level;
      }
      if (level == top_) {
        break;
      }
      Ops::reset_lanes(s_.lanes[level]);
      first += size_t{1} << level;
    }
    Ops::store_words(s_.metric.data(), metric_);
    for (size_t row = 0; row < code_.n; row += 4) {
      s_.packed[row / 4] = Ops::pack_four_rows(&s_.bits[row * kPolarListSize]);
    }
  }

 private:
  using Rows = typename Ops::Rows;
  using Bytes = typename Ops::Bytes;
  using Words = typename Ops::Words;

  static constexpr size_t kLanes = kPolarListSize;
  // Largest rate-1 and parity check subcodes decided at once.
  static constexpr size_t kMaxSorted = 32;

  enum class Subcode : uint8_t {
    Frozen,          // no information bit
    Repetition,      // only the last bit carries information; with one bit: an information bit
    TwoRepetitions,  // only the last two bits: the even and the odd code bits are one value each
    Rate1,           // only information bits
    SingleCheck,     // all but the first bit carry information: the sum of the code bits is 0
    ParityBit,       // one parity check bit
    Split,
  };

  Subcode classify(size_t first, unsigned level) const noexcept {
    const size_t size = size_t{1} << level;
    size_t count = 0;
    if (size <= 64) {
      const uint64_t mask = ~uint64_t{0} >> (64 - size);
      count = static_cast<size_t>(std::popcount(code_.info[first / 64] >> (first % 64) & mask));
    } else {
      for (size_t w = first / 64; w < (first + size) / 64; ++w) {
        count += static_cast<size_t>(std::popcount(code_.info[w]));
      }
    }
    if (count == 0) {
      return Subcode::Frozen;
    }
    // The value of a parity check bit needs the single information bits before it.
    if (first < parity_end_) {
      if (size > 1) {
        return Subcode::Split;
      }
      return is_set(code_.parity, first) ? Subcode::ParityBit : Subcode::Repetition;
    }
    if (count == 1 && is_set(code_.info, first + size - 1)) {
      return Subcode::Repetition;
    }
    if (count == 2 && size > 2 && is_set(code_.info, first + size - 1) &&
        is_set(code_.info, first + size - 2)) {
      return Subcode::TwoRepetitions;
    }
    if (size <= kMaxSorted) {
      if (count == size) {
        return Subcode::Rate1;
      }
      if (count == size - 1 && !is_set(code_.info, first)) {
        return Subcode::SingleCheck;
      }
    }
    return Subcode::Split;
  }

  static bool is_set(const PolarBits& bits, size_t index) noexcept {
    return (bits[index / 64] >> (index % 64) & 1) != 0;
  }

  // Level m occupies the rows from 2^m on.
  int8_t* wide_llr(unsigned level) noexcept { return &s_.llr[kLanes << level]; }
  // Levels below 5 get 32 bytes, so that whole vectors fit.
  int8_t* narrow_llr(unsigned level) noexcept {
    if (level == top_) {
      return s_.channel.data();
    }
    return &s_.narrow_llr[level < 5 ? size_t{32} * level : (size_t{1} << level) + 128];
  }
  int8_t* bits(size_t row) noexcept { return &s_.bits[row * kLanes]; }

  // action(row, number of rows) for the rows below size.
  template <class Action>
  static void for_rows(size_t size, Action action) noexcept {
    if (size < Ops::kRows) {
      action(size_t{0}, size);
      return;
    }
    for (size_t row = 0; row < size; row += Ops::kRows) {
      action(row, Ops::kRows);
    }
  }

  // The LLRs of a subcode from those of its parent, first half (f) or second half (g).
  void compute_llr(size_t first, unsigned level) noexcept {
    const size_t size = size_t{1} << level;
    const bool second = (first >> level & 1) != 0;
    const unsigned parent = level + 1;
    if (equal_paths_) {
      compute_narrow(second, level);
      return;
    }
    int8_t* const to = wide_llr(level);
    if (parent == top_ || (narrow_levels_ >> parent & 1) != 0) {
      // The paths have parted within the first half, so this is the second one.
      const int8_t* const from = narrow_llr(parent);
      const int8_t* const left = bits(first - size);
      for_rows(size, [&](size_t row, size_t rows) noexcept {
        const Rows a = Ops::widen(from + row, rows);
        const Rows b = Ops::widen(from + size + row, rows);
        Ops::store(to + row * kLanes, Ops::g(a, b, Ops::load(left + row * kLanes, rows)), rows);
      });
    } else {
      const int8_t* const a = wide_llr(parent);
      const int8_t* const b = a + size * kLanes;
      const auto lanes = Ops::row_map(s_.lanes[parent].llr);
      if (second) {
        const int8_t* const left = bits(first - size);
        for_rows(size, [&](size_t row, size_t rows) noexcept {
          const size_t at = row * kLanes;
          Ops::store(
              to + at,
              Ops::g(Ops::permute(Ops::load(a + at, rows), lanes),
                     Ops::permute(Ops::load(b + at, rows), lanes), Ops::load(left + at, rows)),
              rows);
        });
      } else {
        for_rows(size, [&](size_t row, size_t rows) noexcept {
          const size_t at = row * kLanes;
          Ops::store(to + at,
                     Ops::permute(Ops::f(Ops::load(a + at, rows), Ops::load(b + at, rows)), lanes),
                     rows);
        });
      }
    }
    narrow_levels_ &= ~(1U << level);
    // For the second half run() has just done it.
    if (!second) {
      Ops::reset_lanes(s_.lanes[level]);
    }
  }

  void compute_narrow(bool second, unsigned level) noexcept {
    const size_t size = size_t{1} << level;
    const int8_t* const from = narrow_llr(level + 1);
    int8_t* const to = narrow_llr(level);
    for (size_t i = 0; i < size; i += Ops::kNarrow) {
      const auto a = Ops::load_narrow(from + i);
      const auto b = Ops::load_narrow(from + size + i);
      // All bits decided so far are 0 while the paths are equal.
      Ops::store_narrow(to + i, second ? Ops::add_narrow(a, b) : Ops::f_narrow(a, b));
    }
    narrow_levels_ |= 1U << level;
  }

  static void widen(const int8_t* from, int8_t* to, size_t size) noexcept {
    for_rows(size, [&](size_t row, size_t rows) noexcept {
      Ops::store(to + row * kLanes, Ops::widen(from + row, rows), rows);
    });
  }

  void decide(Subcode kind, size_t first, unsigned level) noexcept {
    if (equal_paths_) {
      if (kind == Subcode::ParityBit) {
        return;  // a sum of bits that are all 0
      }
      equal_paths_ = false;
      widen(narrow_llr(level), wide_llr(level), size_t{1} << level);
      metric_ = Ops::first_path_only();
    }
    switch (kind) {
      case Subcode::Frozen:
        decide_frozen(level);
        break;
      case Subcode::Repetition:
        decide_repetition(first, level);
        break;
      case Subcode::TwoRepetitions:
        decide_two_repetitions(first, level);
        break;
      case Subcode::ParityBit:
        decide_parity_bit(first);
        break;
      default:
        decide_sorted(kind == Subcode::SingleCheck, first, level);
    }
    metric_ = Ops::subtract_least(metric_);
  }

  void decide_frozen(unsigned level) noexcept {
    const int8_t* const llr = wide_llr(level);
    typename Ops::Sum zeros;
    for_rows(size_t{1} << level, [&](size_t row, size_t rows) noexcept {
      zeros.add(Ops::penalty_of_zero(Ops::load(llr + row * kLanes, rows)));
    });
    metric_ = Ops::add_penalty(metric_, zeros.total());
  }

  void decide_repetition(size_t first, unsigned level) noexcept {
    const size_t size = size_t{1} << level;
    const int8_t* const llr = wide_llr(level);
    typename Ops::Sum zeros;
    typename Ops::Sum ones;
    for_rows(size, [&](size_t row, size_t rows) noexcept {
      const Rows value = Ops::load(llr + row * kLanes, rows);
      zeros.add(Ops::penalty_of_zero(value));
      ones.add(Ops::penalty_of_one(value));
    });
    const Decision bit = decide_bit(zeros.total(), ones.total());
    const Rows value = Ops::repeat(bit.choice);
    int8_t* const to = bits(first);
    for_rows(size,
             [&](size_t row, size_t rows) noexcept { Ops::store(to + row * kLanes, value, rows); });
    if (bit.moved) {
      permute_lanes(level, bit.parent);
    }
    if (first < parity_end_) {
      for (Bytes& sum : sums_) {
        sum = Ops::permute_bytes(sum, bit.parent);
      }
      sums_[first % 5] = Ops::exclusive_or(sums_[first % 5], bit.choice);
    }
  }

  void decide_two_repetitions(size_t first, unsigned level) noexcept {
    const size_t size = size_t{1} << level;
    const int8_t* const llr = wide_llr(level);
    typename Ops::SplitSum zeros;
    typename Ops::SplitSum ones;
    for_rows(size, [&](size_t row, size_t rows) noexcept {
      const Rows value = Ops::load(llr + row * kLanes, rows);
      zeros.add(Ops::penalty_of_zero(value), row);
      ones.add(Ops::penalty_of_one(value), row);
    });
    const Decision even = decide_bit(zeros.even(), ones.even());
    const Decision odd = decide_bit(Ops::permute_words(zeros.odd(), even.parent),
                                    Ops::permute_words(ones.odd(), even.parent));
    const Bytes even_choice = Ops::permute_bytes(even.choice, odd.parent);
    int8_t* const to = bits(first);
    for_rows(size, [&](size_t row, size_t rows) noexcept {
      Ops::store(to + row * kLanes, Ops::alternate(even_choice, odd.choice, row), rows);
    });
    if (even.moved || odd.moved) {
      permute_lanes(level, Ops::permute_bytes(even.parent, odd.parent));
    }
  }

  struct Decision {
    Bytes parent, choice;
    bool moved;
  };
  // Every path continues with 0 and with 1; the best eight of the sixteen remain.
  Decision decide_bit(Words penalty_of_zero, Words penalty_of_one) noexcept {
    const Words zero = Ops::add_penalty(metric_, penalty_of_zero);
    const Words one = Ops::add_penalty(metric_, penalty_of_one);
    const Words better = Ops::least(zero, one);
    // The usual case for reliable bits: the better half of every path is among the best eight.
    if (Ops::all_not_above(better, Ops::greatest(zero, one))) {
      metric_ = better;
      return {.parent = Ops::identity(), .choice = Ops::is_below(one, zero), .moved = false};
    }
    const auto best = Ops::select(zero, one);
    metric_ = best.metric;
    return {.parent = best.parent, .choice = best.choice, .moved = true};
  }

  // Its value is y_0 of TS 38.212 V17.13.0 5.3.1.2, the sum of the information bits at the indices
  // first - 5, first - 10 and so on.
  void decide_parity_bit(size_t first) noexcept {
    const Rows value = Ops::repeat(sums_[first % 5]);
    typename Ops::Sum penalty;
    penalty.add(Ops::penalty_of_zero(Ops::negate_if(Ops::load(wide_llr(0), 1), value)));
    metric_ = Ops::add_penalty(metric_, penalty.total());
    Ops::store(bits(first), value, 1);
  }

  // The bits with the smallest LLRs decide: with eight paths a more reliable bit than the seven
  // least reliable ones is never flipped in one of the best eight results. A single check adds the
  // least reliable bit of all, which takes the value that the check needs.
  void decide_sorted(bool check, size_t first, unsigned level) noexcept {
    const size_t size = size_t{1} << level;
    const int8_t* const llr = wide_llr(level);
    Words keys[kMaxSorted];  // LLR magnitude * 256 + row
    Bytes odd = Ops::zero_bytes();
    for_rows(size, [&](size_t row, size_t rows) noexcept {
      const Rows value = Ops::load(llr + row * kLanes, rows);
      Ops::make_keys(value, row, &keys[row]);
      odd = Ops::exclusive_or(odd, Ops::sum_of_rows(Ops::is_negative(value)));
    });
    const size_t sorted = sort_lowest(keys, size);

    Bytes source = Ops::identity();
    Bytes flips = Ops::zero_bytes();
    if (check) {
      metric_ = Ops::add_penalty(metric_, Ops::where(odd, Ops::magnitude(keys[0])));
    }
    size_t next = check ? 1 : 0;
    const size_t end = check ? sorted : std::min<size_t>(sorted, kLanes - 1);
    for (; next < end; ++next) {
      Words penalty = Ops::permute_words(Ops::magnitude(keys[next]), source);
      if (check) {
        penalty =
            Ops::add_signed(penalty, Ops::permute_words(Ops::magnitude(keys[0]), source), odd);
      }
      const Words flipped = Ops::add_penalty(metric_, penalty);
      // The remaining bits are even more expensive to flip.
      if (Ops::all_not_above(metric_, flipped)) {
        break;
      }
      const auto best = Ops::select(metric_, flipped);
      metric_ = best.metric;
      source = Ops::permute_bytes(source, best.parent);
      flips = Ops::set_bit(Ops::permute_bytes(flips, best.parent), next, best.choice);
      odd = Ops::exclusive_or(Ops::permute_bytes(odd, best.parent), best.choice);
    }
    if (check) {
      flips = Ops::set_bit(flips, 0, odd);
    }

    Rows flipped_rows[kLanes];
    for (size_t i = 0; i < next; ++i) {
      flipped_rows[i] =
          Ops::repeat(Ops::row_or_none(Ops::permute_words(keys[i], source), flips, i));
    }
    const auto lanes = Ops::row_map(source);
    int8_t* const to = bits(first);
    for_rows(size, [&](size_t row, size_t rows) noexcept {
      const size_t at = row * kLanes;
      Rows value = Ops::is_negative(Ops::permute(Ops::load(llr + at, rows), lanes));
      const Rows numbers = Ops::row_numbers(row);
      for (size_t i = 0; i < next; ++i) {
        value = Ops::exclusive_or(value, Ops::equal(numbers, flipped_rows[i]));
      }
      Ops::store(to + at, value, rows);
    });
    permute_lanes(level, source);
  }

  static void sort_pair(Words& a, Words& b) noexcept {
    const Words low = Ops::least(a, b);
    b = Ops::greatest(a, b);
    a = low;
  }

  // Batcher's odd-even merge sort.
  static void sort_eight(Words* k) noexcept {
    constexpr uint8_t kPairs[19][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6},
                                       {5, 7}, {1, 2}, {5, 6}, {0, 4}, {1, 5}, {2, 6}, {3, 7},
                                       {2, 4}, {3, 5}, {1, 2}, {3, 4}, {5, 6}};
    for (const auto& pair : kPairs) {
      sort_pair(k[pair[0]], k[pair[1]]);
    }
  }

  // Brings the min(size, 8) smallest keys of every path to the front in ascending order. All keys
  // of a path differ; size is a power of 2 from 2 on.
  static size_t sort_lowest(Words* keys, size_t size) noexcept {
    if (size == 2) {
      sort_pair(keys[0], keys[1]);
      return 2;
    }
    if (size == 4) {
      sort_pair(keys[0], keys[1]);
      sort_pair(keys[2], keys[3]);
      sort_pair(keys[0], keys[2]);
      sort_pair(keys[1], keys[3]);
      sort_pair(keys[1], keys[2]);
      return 4;
    }
    sort_eight(keys);
    for (size_t block = 8; block < size; block += 8) {
      Words* const other = &keys[block];
      sort_eight(other);
      // The smallest eight of two sorted lists form a bitonic sequence.
      for (size_t i = 0; i < 8; ++i) {
        keys[i] = Ops::least(keys[i], other[7 - i]);
      }
      for (size_t distance = 4; distance != 0; distance /= 2) {
        for (size_t i = 0; i < 8; ++i) {
          if ((i & distance) == 0) {
            sort_pair(keys[i], keys[i + distance]);
          }
        }
      }
    }
    return 8;
  }

  // Path p continues what path parent[p] has done; the values themselves stay where they are.
  void permute_lanes(unsigned level, Bytes parent) noexcept {
    for (unsigned l = level; l < top_; ++l) {
      Ops::permute_lanes(s_.lanes[l], parent);
    }
  }

  // The code bits of both halves become those of the parent: (left + right, right).
  void join(size_t first, unsigned level) noexcept {
    if (equal_paths_) {
      return;
    }
    const size_t size = size_t{1} << level;
    int8_t* const left = bits(first - size);
    const int8_t* const right = bits(first);
    const auto lanes = Ops::row_map(s_.lanes[level].left);
    for_rows(size, [&](size_t row, size_t rows) noexcept {
      const size_t at = row * kLanes;
      Ops::store(left + at,
                 Ops::exclusive_or(Ops::permute(Ops::load(left + at, rows), lanes),
                                   Ops::load(right + at, rows)),
                 rows);
    });
  }

  PolarSclState& s_;
  const PolarCode& code_;
  unsigned top_;
  size_t parity_end_ = 0;  // index after the last parity check bit
  bool equal_paths_ = true;
  uint32_t narrow_levels_ = 0;  // bit m: the LLRs of level m are the same for all paths
  Words metric_ = Ops::zero_words();
  Bytes sums_[5] = {Ops::zero_bytes(), Ops::zero_bytes(), Ops::zero_bytes(), Ops::zero_bytes(),
                    Ops::zero_bytes()};
};

template <class Ops>
void polar_scl_run(PolarSclState& state, const PolarCode& code) noexcept {
  PolarListDecoder<Ops>(state, code).run();
}

template <class Ops>
void polar_scl_path_bits(const PolarSclState& state, const PolarCode& code, size_t path,
                         uint8_t* c) noexcept {
  const uint64_t column = uint64_t{0x0101010101010101} << path;
  PolarBits u{};
  for (size_t first = 0; first < code.n; first += 64) {
    const size_t end = std::min<size_t>(first + 64, code.n);
    uint64_t word = 0;
    for (size_t row = first; row < end; row += 8) {
      const uint64_t rows = state.packed[row / 4] | uint64_t{state.packed[row / 4 + 1]} << 32;
      word |= Ops::compress(rows, column) << (row % 64);
    }
    u[first / 64] = word;
  }
  polar_transform(u, code.n);
  PolarBits out{};
  size_t size = 0;
  for (size_t w = 0; w < u.size(); ++w) {
    const uint64_t mask = code.info[w] & ~code.parity[w];
    if (mask == 0) {
      continue;
    }
    const uint64_t value = Ops::compress(u[w], mask);
    out[size / 64] |= value << (size % 64);
    if (size % 64 != 0 && size / 64 + 1 < out.size()) {
      out[size / 64 + 1] |= value >> (64 - size % 64);
    }
    size += static_cast<size_t>(std::popcount(mask));
  }
  for (uint64_t& word : out) {
    word = reverse_in_bytes(word);
  }
  std::memcpy(c, out.data(), (size + 7) / 8);
}

}  // namespace gstack::phy::detail
