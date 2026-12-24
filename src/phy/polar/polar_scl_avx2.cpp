#include <immintrin.h>

#include <type_traits>

#include "phy/polar/polar_scl_list.h"

namespace gstack::phy::detail {
namespace {

// The limits of polar_scl_scalar.cpp: every path gives the same decisions.
constexpr int16_t kMaxPenalty = 32766;
constexpr int16_t kNoPath = 16384;
constexpr int16_t kMaxKeyMetric = 4095;

struct Avx2 {
  static constexpr size_t kRows = 4;
  static constexpr size_t kNarrow = 32;
  using Rows = __m256i;
  using Bytes = __m128i;  // in the low half
  using Words = __m128i;
  using Narrow = __m256i;

  static __m256i f(__m256i a, __m256i b) noexcept {
    const __m256i negative = _mm256_sub_epi8(_mm256_setzero_si256(), _mm256_max_epi8(a, b));
    return _mm256_max_epi8(_mm256_min_epi8(a, b), negative);
  }
  static __m256i add_limited(__m256i a, __m256i b) noexcept {
    return _mm256_max_epi8(_mm256_adds_epi8(a, b), _mm256_set1_epi8(-127));
  }
  static __m256i negate_if(__m256i value, __m256i condition) noexcept {
    return _mm256_sign_epi8(value, _mm256_or_si256(condition, _mm256_set1_epi8(1)));
  }

  static Narrow load_narrow(const int8_t* from) noexcept {
    return _mm256_loadu_si256(reinterpret_cast<const __m256i*>(from));
  }
  static void store_narrow(int8_t* to, Narrow value) noexcept {
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(to), value);
  }
  static Narrow f_narrow(Narrow a, Narrow b) noexcept { return f(a, b); }
  static Narrow add_narrow(Narrow a, Narrow b) noexcept { return add_limited(a, b); }

  // The missing ones of the four rows are 0.
  static Rows load(const int8_t* from, size_t rows) noexcept {
    if (rows == 4) {
      return _mm256_loadu_si256(reinterpret_cast<const __m256i*>(from));
    }
    const auto* half = reinterpret_cast<const __m128i*>(from);
    return _mm256_zextsi128_si256(rows == 2 ? _mm_loadu_si128(half) : _mm_loadl_epi64(half));
  }
  static void store(int8_t* to, Rows value, size_t rows) noexcept {
    auto* half = reinterpret_cast<__m128i*>(to);
    if (rows == 4) {
      _mm256_storeu_si256(reinterpret_cast<__m256i*>(to), value);
    } else if (rows == 2) {
      _mm_storeu_si128(half, _mm256_castsi256_si128(value));
    } else {
      _mm_storel_epi64(half, _mm256_castsi256_si128(value));
    }
  }
  static Rows widen(const int8_t* from, size_t rows) noexcept {
    uint32_t values = 0;
    if (rows == 4) {
      std::memcpy(&values, from, 4);
    } else if (rows == 2) {
      std::memcpy(&values, from, 2);
    } else {
      std::memcpy(&values, from, 1);
    }
    const __m256i spread = _mm256_setr_epi8(0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2,
                                            2, 2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 3, 3);
    return _mm256_shuffle_epi8(_mm256_set1_epi32(static_cast<int32_t>(values)), spread);
  }
  static Rows repeat(Bytes row) noexcept { return _mm256_broadcastq_epi64(row); }

  static Rows alternate(Bytes even, Bytes odd, size_t /*row*/) noexcept {
    return _mm256_broadcastsi128_si256(_mm_unpacklo_epi64(even, odd));
  }

  // The same exchange within each of the four rows.
  static __m256i row_map(const std::array<uint8_t, kPolarListSize>& lanes) noexcept {
    return row_map(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(lanes.data())));
  }
  static __m256i row_map(Bytes lanes) noexcept {
    return _mm256_add_epi8(_mm256_broadcastq_epi64(lanes), second_rows());
  }
  static __m256i second_rows() noexcept {
    return _mm256_setr_epi64x(0, 0x0808080808080808, 0, 0x0808080808080808);
  }
  static Rows permute(Rows value, __m256i lanes) noexcept {
    return _mm256_shuffle_epi8(value, lanes);
  }
  static Bytes permute_bytes(Bytes value, Bytes lanes) noexcept {
    return _mm_shuffle_epi8(value, lanes);
  }
  static Words permute_words(Words value, Bytes lanes) noexcept {
    const __m128i twice = _mm_add_epi8(lanes, lanes);
    return _mm_shuffle_epi8(value, _mm_unpacklo_epi8(twice, _mm_add_epi8(twice, _mm_set1_epi8(1))));
  }

  static Rows g(Rows a, Rows b, Rows left) noexcept { return add_limited(b, negate_if(a, left)); }
  static Rows exclusive_or(Rows a, Rows b) noexcept { return _mm256_xor_si256(a, b); }
  static Bytes exclusive_or(Bytes a, Bytes b) noexcept { return _mm_xor_si128(a, b); }
  static Rows is_negative(Rows value) noexcept {
    return _mm256_cmpgt_epi8(_mm256_setzero_si256(), value);
  }
  static Rows equal(Rows a, Rows b) noexcept { return _mm256_cmpeq_epi8(a, b); }
  static Rows penalty_of_zero(Rows llr) noexcept {
    return penalty_of_one(_mm256_sub_epi8(_mm256_setzero_si256(), llr));
  }
  static Rows penalty_of_one(Rows llr) noexcept {
    return _mm256_max_epi8(llr, _mm256_setzero_si256());
  }
  static Rows row_numbers(size_t row) noexcept {
    const __m256i offset =
        _mm256_setr_epi64x(0, 0x0101010101010101, 0x0202020202020202, 0x0303030303030303);
    return _mm256_add_epi8(_mm256_set1_epi8(static_cast<char>(row)), offset);
  }
  static Bytes sum_of_rows(Rows bits) noexcept {
    const __m128i pair =
        _mm_xor_si128(_mm256_castsi256_si128(bits), _mm256_extracti128_si256(bits, 1));
    return _mm_xor_si128(pair, _mm_unpackhi_epi64(pair, pair));
  }

  static Bytes identity() noexcept { return _mm_cvtsi64_si128(0x0706050403020100); }
  static Bytes zero_bytes() noexcept { return _mm_setzero_si128(); }
  static Words zero_words() noexcept { return _mm_setzero_si128(); }
  static Words first_path_only() noexcept {
    return _mm_insert_epi16(_mm_set1_epi16(kNoPath), 0, 0);
  }
  static void store_words(int16_t* to, Words value) noexcept {
    _mm_storeu_si128(reinterpret_cast<__m128i*>(to), value);
  }

  // A Repetition or Frozen subcode has at most 512 rows (K > 64 if N = 1024): each half adds 256
  // rows of at most 127, which 16 bits hold.
  class Sum {
   public:
    void add(Rows values) noexcept {
      const __m256i pairs = _mm256_setr_epi8(0, 8, 1, 9, 2, 10, 3, 11, 4, 12, 5, 13, 6, 14, 7, 15,
                                             0, 8, 1, 9, 2, 10, 3, 11, 4, 12, 5, 13, 6, 14, 7, 15);
      sum_ = _mm256_add_epi16(
          sum_, _mm256_maddubs_epi16(_mm256_shuffle_epi8(values, pairs), _mm256_set1_epi8(1)));
    }
    Words total() const noexcept {
      return _mm_adds_epi16(_mm256_castsi256_si128(sum_), _mm256_extracti128_si256(sum_, 1));
    }

   private:
    __m256i sum_ = _mm256_setzero_si256();
  };

  class SplitSum {
   public:
    void add(Rows values, size_t /*row*/) noexcept {
      const __m256i zero = _mm256_setzero_si256();
      even_ = _mm256_add_epi16(even_, _mm256_unpacklo_epi8(values, zero));
      odd_ = _mm256_add_epi16(odd_, _mm256_unpackhi_epi8(values, zero));
    }
    Words even() const noexcept { return total(even_); }
    Words odd() const noexcept { return total(odd_); }

   private:
    static Words total(__m256i sum) noexcept {
      return _mm_adds_epi16(_mm256_castsi256_si128(sum), _mm256_extracti128_si256(sum, 1));
    }

    __m256i even_ = _mm256_setzero_si256();
    __m256i odd_ = _mm256_setzero_si256();
  };

  static Words add_penalty(Words metric, Words penalty) noexcept {
    return _mm_min_epi16(_mm_adds_epi16(metric, penalty), _mm_set1_epi16(kMaxPenalty));
  }
  static Words add_signed(Words a, Words b, Bytes negative) noexcept {
    const __m128i mask = _mm_cvtepi8_epi16(negative);
    return _mm_add_epi16(a, _mm_sub_epi16(_mm_xor_si128(b, mask), mask));
  }
  static Words where(Bytes condition, Words value) noexcept {
    return _mm_and_si128(_mm_cvtepi8_epi16(condition), value);
  }
  static Words subtract_least(Words metric) noexcept {
    return _mm_sub_epi16(metric, _mm_broadcastw_epi16(_mm_minpos_epu16(metric)));
  }
  static bool all_not_above(Words a, Words b) noexcept {
    const __m128i ones = _mm_set1_epi16(-1);
    const int greatest_a = 0xFFFF - _mm_extract_epi16(_mm_minpos_epu16(_mm_xor_si128(a, ones)), 0);
    return greatest_a <= _mm_extract_epi16(_mm_minpos_epu16(b), 0);
  }

  static Bytes is_below(Words a, Words b) noexcept {
    const __m128i below = _mm_cmpgt_epi16(b, a);
    return _mm_packs_epi16(below, below);
  }

  static void make_keys(Rows llr, size_t row, Words* keys) noexcept {
    const __m256i magnitudes = _mm256_abs_epi8(llr);
    const __m256i numbers = row_numbers(row);
    const __m256i even = _mm256_unpacklo_epi8(numbers, magnitudes);
    const __m256i odd = _mm256_unpackhi_epi8(numbers, magnitudes);
    keys[0] = _mm256_castsi256_si128(even);
    keys[1] = _mm256_castsi256_si128(odd);
    keys[2] = _mm256_extracti128_si256(even, 1);
    keys[3] = _mm256_extracti128_si256(odd, 1);
  }
  static Words magnitude(Words keys) noexcept { return _mm_srli_epi16(keys, 8); }
  static Bytes row_or_none(Words keys, Bytes flips, size_t index) noexcept {
    const __m128i rows = _mm_shuffle_epi8(
        keys, _mm_setr_epi8(0, 2, 4, 6, 8, 10, 12, 14, -1, -1, -1, -1, -1, -1, -1, -1));
    const __m128i kept = _mm_cmpeq_epi8(_mm_and_si128(flips, single_bit(index)), zero_bytes());
    return _mm_or_si128(rows, kept);
  }
  static Bytes set_bit(Bytes value, size_t index, Bytes condition) noexcept {
    return _mm_or_si128(value, _mm_and_si128(condition, single_bit(index)));
  }
  static __m128i single_bit(size_t index) noexcept {
    return _mm_set1_epi8(static_cast<char>(1U << index));
  }
  static Words least(Words a, Words b) noexcept { return _mm_min_epi16(a, b); }
  static Words greatest(Words a, Words b) noexcept { return _mm_max_epi16(a, b); }

  struct Selection {
    Bytes parent, choice;
    Words metric;
  };
  // Eight sorted keys in each half, by the network of PolarListDecoder::sort_eight().
  static __m256i sort_halves(__m256i keys) noexcept {
    const auto exchange = [&keys]<int kUpper>(__m256i partner,
                                              std::integral_constant<int, kUpper>) noexcept {
      keys = _mm256_blend_epi16(_mm256_min_epu16(keys, partner), _mm256_max_epu16(keys, partner),
                                kUpper);
    };
    const __m256i inner_pairs = _mm256_broadcastsi128_si256(
        _mm_setr_epi8(0, 1, 4, 5, 2, 3, 6, 7, 8, 9, 12, 13, 10, 11, 14, 15));
    const __m256i last_pairs = _mm256_broadcastsi128_si256(
        _mm_setr_epi8(0, 1, 4, 5, 2, 3, 8, 9, 6, 7, 12, 13, 10, 11, 14, 15));
    exchange(_mm256_shufflehi_epi16(_mm256_shufflelo_epi16(keys, 0xB1), 0xB1),
             std::integral_constant<int, 0xAA>{});
    exchange(_mm256_shuffle_epi32(keys, 0xB1), std::integral_constant<int, 0xCC>{});
    exchange(_mm256_shuffle_epi8(keys, inner_pairs), std::integral_constant<int, 0x44>{});
    exchange(_mm256_shuffle_epi32(keys, 0x4E), std::integral_constant<int, 0xF0>{});
    exchange(_mm256_shuffle_epi32(keys, 0xD8), std::integral_constant<int, 0x30>{});
    exchange(_mm256_shuffle_epi8(keys, last_pairs), std::integral_constant<int, 0x54>{});
    return keys;
  }

  static Selection select(Words zero, Words one) noexcept {
    const __m128i least = _mm_broadcastw_epi16(_mm_minpos_epu16(_mm_min_epu16(zero, one)));
    const __m256i metric = _mm256_min_epu16(
        _mm256_sub_epi16(_mm256_set_m128i(one, zero), _mm256_broadcastsi128_si256(least)),
        _mm256_set1_epi16(kMaxKeyMetric));
    const __m256i numbers = _mm256_setr_epi16(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);
    const __m256i sorted = sort_halves(_mm256_or_si256(_mm256_slli_epi16(metric, 4), numbers));
    const __m128i descending =
        _mm_shuffle_epi8(_mm256_extracti128_si256(sorted, 1),
                         _mm_setr_epi8(14, 15, 12, 13, 10, 11, 8, 9, 6, 7, 4, 5, 2, 3, 0, 1));
    const __m128i keys = _mm_min_epu16(_mm256_castsi256_si128(sorted), descending);
    const __m128i chosen = _mm_and_si128(keys, _mm_set1_epi16(15));
    const __m128i candidates = _mm_packs_epi16(chosen, chosen);

    return {.parent = _mm_and_si128(candidates, _mm_set1_epi8(7)),
            .choice = _mm_cmpgt_epi8(candidates, _mm_set1_epi8(7)),
            .metric = _mm_srli_epi16(keys, 4)};
  }

  static __m128i* pointer(PolarSclState::Lanes& lanes) noexcept {
    return reinterpret_cast<__m128i*>(&lanes);
  }
  static __m128i both_identities() noexcept { return _mm_set1_epi64x(0x0706050403020100); }
  static void set_identity(std::array<PolarSclState::Lanes, 10>& lanes) noexcept {
    for (PolarSclState::Lanes& level : lanes) {
      reset_lanes(level);
    }
  }
  static void reset_lanes(PolarSclState::Lanes& lanes) noexcept {
    _mm_store_si128(pointer(lanes), both_identities());
  }
  static void permute_lanes(PolarSclState::Lanes& lanes, Bytes parent) noexcept {
    const __m128i twice =
        _mm_add_epi8(_mm_broadcastq_epi64(parent), _mm_set_epi64x(0x0808080808080808, 0));
    _mm_store_si128(pointer(lanes), _mm_shuffle_epi8(_mm_load_si128(pointer(lanes)), twice));
  }

  static uint32_t pack_four_rows(const int8_t* rows) noexcept {
    return static_cast<uint32_t>(_mm256_movemask_epi8(load(rows, 4)));
  }
  static uint64_t compress(uint64_t value, uint64_t mask) noexcept {
    return _pext_u64(value, mask);
  }
};

}  // namespace

namespace avx2 {
const PolarSclKernels kPolarScl{"avx2", polar_scl_run<Avx2>, polar_scl_path_bits<Avx2>};
}  // namespace avx2

}  // namespace gstack::phy::detail
