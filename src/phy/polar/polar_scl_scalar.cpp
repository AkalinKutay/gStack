#include <cstdlib>

#include "phy/polar/polar_scl_list.h"

namespace gstack::phy::detail {
namespace {

// Penalties stop here instead of overflowing.
constexpr int32_t kMaxPenalty = 32766;
// Offset of the paths that do not exist yet; they never displace a real one.
constexpr int16_t kNoPath = 16384;
constexpr int32_t kMaxKeyMetric = 4095;  // of select()

struct Scalar {
  static constexpr size_t kRows = 1;
  static constexpr size_t kNarrow = 1;
  using Rows = std::array<int8_t, kPolarListSize>;
  using Bytes = std::array<uint8_t, kPolarListSize>;
  using Words = std::array<int16_t, kPolarListSize>;

  // The value action(path) for every path.
  template <class Row, class Action>
  static Row each(Action action) noexcept {
    Row row{};
    for (size_t p = 0; p < kPolarListSize; ++p) {
      row[p] = static_cast<typename Row::value_type>(action(p));
    }
    return row;
  }

  static int f(int a, int b) noexcept { return std::max(std::min(a, b), -std::max(a, b)); }
  static int limit(int value) noexcept { return std::clamp(value, -127, 127); }

  static int8_t load_narrow(const int8_t* from) noexcept { return *from; }
  static void store_narrow(int8_t* to, int8_t value) noexcept { *to = value; }
  static int8_t f_narrow(int8_t a, int8_t b) noexcept { return static_cast<int8_t>(f(a, b)); }
  static int8_t add_narrow(int8_t a, int8_t b) noexcept {
    return static_cast<int8_t>(limit(a + b));
  }

  static Rows load(const int8_t* from, size_t /*rows*/) noexcept {
    Rows value{};
    std::memcpy(value.data(), from, sizeof(value));
    return value;
  }
  static void store(int8_t* to, const Rows& value, size_t /*rows*/) noexcept {
    std::memcpy(to, value.data(), sizeof(value));
  }
  static Rows widen(const int8_t* from, size_t /*rows*/) noexcept {
    Rows value{};
    value.fill(*from);
    return value;
  }
  static Rows repeat(const Bytes& row) noexcept {
    return each<Rows>([&](size_t p) noexcept { return row[p]; });
  }

  static Rows alternate(const Bytes& even, const Bytes& odd, size_t row) noexcept {
    return repeat(row % 2 == 0 ? even : odd);
  }

  static Bytes row_map(const Bytes& lanes) noexcept { return lanes; }
  static Rows permute(const Rows& value, const Bytes& lanes) noexcept {
    return each<Rows>([&](size_t p) noexcept { return value[lanes[p]]; });
  }
  static Bytes permute_bytes(const Bytes& value, const Bytes& lanes) noexcept {
    return each<Bytes>([&](size_t p) noexcept { return value[lanes[p]]; });
  }
  static Words permute_words(const Words& value, const Bytes& lanes) noexcept {
    return each<Words>([&](size_t p) noexcept { return value[lanes[p]]; });
  }

  static Rows f(const Rows& a, const Rows& b) noexcept {
    return each<Rows>([&](size_t p) noexcept { return f(a[p], b[p]); });
  }
  static Rows g(const Rows& a, const Rows& b, const Rows& left) noexcept {
    return each<Rows>(
        [&](size_t p) noexcept { return limit(b[p] + (left[p] != 0 ? -a[p] : +a[p])); });
  }
  template <class Row>
  static Row exclusive_or(const Row& a, const Row& b) noexcept {
    return each<Row>([&](size_t p) noexcept { return a[p] ^ b[p]; });
  }
  static Rows negate_if(const Rows& value, const Rows& condition) noexcept {
    return each<Rows>([&](size_t p) noexcept { return condition[p] != 0 ? -value[p] : +value[p]; });
  }
  static Rows is_negative(const Rows& value) noexcept {
    return each<Rows>([&](size_t p) noexcept { return value[p] < 0 ? -1 : 0; });
  }
  static Rows equal(const Rows& a, const Rows& b) noexcept {
    return each<Rows>([&](size_t p) noexcept { return a[p] == b[p] ? -1 : 0; });
  }
  static Rows penalty_of_zero(const Rows& llr) noexcept {
    return each<Rows>([&](size_t p) noexcept { return std::max(-llr[p], 0); });
  }
  static Rows penalty_of_one(const Rows& llr) noexcept {
    return each<Rows>([&](size_t p) noexcept { return std::max(+llr[p], 0); });
  }
  static Rows row_numbers(size_t row) noexcept {
    Rows value{};
    value.fill(static_cast<int8_t>(row));
    return value;
  }
  static Bytes sum_of_rows(const Rows& bits) noexcept {
    return each<Bytes>([&](size_t p) noexcept { return bits[p]; });
  }

  static Bytes identity() noexcept { return {0, 1, 2, 3, 4, 5, 6, 7}; }
  static Bytes zero_bytes() noexcept { return {}; }
  static Words zero_words() noexcept { return {}; }
  static Words first_path_only() noexcept {
    return {0, kNoPath, kNoPath, kNoPath, kNoPath, kNoPath, kNoPath, kNoPath};
  }
  static void store_words(int16_t* to, const Words& value) noexcept {
    std::memcpy(to, value.data(), sizeof(value));
  }

  class Sum {
   public:
    void add(const Rows& values) noexcept {
      for (size_t p = 0; p < kPolarListSize; ++p) {
        sum_[p] += values[p];
      }
    }
    Words total() const noexcept {
      return each<Words>([&](size_t p) noexcept { return std::min(sum_[p], 32767); });
    }

   private:
    std::array<int32_t, kPolarListSize> sum_{};
  };

  class SplitSum {
   public:
    void add(const Rows& values, size_t row) noexcept { sums_[row % 2].add(values); }
    Words even() const noexcept { return sums_[0].total(); }
    Words odd() const noexcept { return sums_[1].total(); }

   private:
    std::array<Sum, 2> sums_;
  };

  static Words add_penalty(const Words& metric, const Words& penalty) noexcept {
    return each<Words>(
        [&](size_t p) noexcept { return std::min(metric[p] + penalty[p], kMaxPenalty); });
  }
  static Words add_signed(const Words& a, const Words& b, const Bytes& negative) noexcept {
    return each<Words>(
        [&](size_t p) noexcept { return a[p] + (negative[p] != 0 ? -b[p] : +b[p]); });
  }
  static Words where(const Bytes& condition, const Words& value) noexcept {
    return each<Words>([&](size_t p) noexcept { return condition[p] != 0 ? value[p] : 0; });
  }
  static Words subtract_least(const Words& metric) noexcept {
    const int16_t least = *std::min_element(metric.begin(), metric.end());
    return each<Words>([&](size_t p) noexcept { return metric[p] - least; });
  }
  static bool all_not_above(const Words& a, const Words& b) noexcept {
    return *std::max_element(a.begin(), a.end()) <= *std::min_element(b.begin(), b.end());
  }

  static Bytes is_below(const Words& a, const Words& b) noexcept {
    return each<Bytes>([&](size_t p) noexcept { return a[p] < b[p] ? 0xFF : 0; });
  }

  static void make_keys(const Rows& llr, size_t row, Words* keys) noexcept {
    keys[0] = each<Words>(
        [&](size_t p) noexcept { return std::abs(llr[p]) * 256 + static_cast<int>(row); });
  }
  static Words magnitude(const Words& keys) noexcept {
    return each<Words>([&](size_t p) noexcept { return keys[p] >> 8; });
  }
  static Bytes row_or_none(const Words& keys, const Bytes& flips, size_t index) noexcept {
    return each<Bytes>(
        [&](size_t p) noexcept { return (flips[p] >> index & 1) != 0 ? keys[p] & 0xFF : 0xFF; });
  }
  static Bytes set_bit(const Bytes& value, size_t index, const Bytes& condition) noexcept {
    return each<Bytes>([&](size_t p) noexcept { return value[p] | (condition[p] & 1U << index); });
  }
  static Words least(const Words& a, const Words& b) noexcept {
    return each<Words>([&](size_t p) noexcept { return std::min(a[p], b[p]); });
  }
  static Words greatest(const Words& a, const Words& b) noexcept {
    return each<Words>([&](size_t p) noexcept { return std::max(a[p], b[p]); });
  }

  struct Selection {
    Bytes parent, choice;
    Words metric;
  };
  // The eight best of (zero, one) in this order; the earlier one of equal metrics is better. A
  // candidate is a key of 16 bits, metric * 16 + number, so metrics relative to the best one stop
  // at 4095. The order of the result follows from the cheapest way to find it with vectors: the
  // i-th best of the zeros or the (7 - i)-th best of the ones, whichever is smaller.
  static Selection select(const Words& zero, const Words& one) noexcept {
    const int32_t least = std::min(*std::min_element(zero.begin(), zero.end()),
                                   *std::min_element(one.begin(), one.end()));
    std::array<int32_t, kPolarListSize> zeros{};
    std::array<int32_t, kPolarListSize> ones{};
    for (size_t p = 0; p < kPolarListSize; ++p) {
      const auto number = static_cast<int32_t>(p);
      zeros[p] = std::min(zero[p] - least, kMaxKeyMetric) * 16 + number;
      ones[p] = std::min(one[p] - least, kMaxKeyMetric) * 16 + number + 8;
    }
    std::sort(zeros.begin(), zeros.end());
    std::sort(ones.begin(), ones.end());
    Selection best{};
    for (size_t p = 0; p < kPolarListSize; ++p) {
      const int32_t key = std::min(zeros[p], ones[kPolarListSize - 1 - p]);
      best.parent[p] = static_cast<uint8_t>(key % 8);
      best.choice[p] = key % 16 < 8 ? 0 : 0xFF;
      best.metric[p] = static_cast<int16_t>(key / 16);
    }
    return best;
  }

  static void set_identity(std::array<PolarSclState::Lanes, 10>& lanes) noexcept {
    lanes.fill({identity(), identity()});
  }
  static void reset_lanes(PolarSclState::Lanes& lanes) noexcept {
    lanes = {identity(), identity()};
  }
  static void permute_lanes(PolarSclState::Lanes& lanes, const Bytes& parent) noexcept {
    lanes.llr = permute_bytes(lanes.llr, parent);
    lanes.left = permute_bytes(lanes.left, parent);
  }

  static uint32_t pack_four_rows(const int8_t* rows) noexcept {
    uint32_t packed = 0;
    for (size_t i = 0; i < 4 * kPolarListSize; ++i) {
      packed |= uint32_t{rows[i] != 0} << i;
    }
    return packed;
  }

  // The bits of value at the ones of mask, moved together from the least significant end.
  static uint64_t compress(uint64_t value, uint64_t mask) noexcept {
    uint64_t result = 0;
    for (unsigned size = 0; mask != 0; ++size, mask &= mask - 1) {
      result |= (value >> std::countr_zero(mask) & 1) << size;
    }
    return result;
  }
};

}  // namespace

namespace scalar {
const PolarSclKernels kPolarScl{"scalar", polar_scl_run<Scalar>, polar_scl_path_bits<Scalar>};
}  // namespace scalar

}  // namespace gstack::phy::detail
