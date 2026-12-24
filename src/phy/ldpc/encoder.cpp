#include "phy/ldpc/encoder.h"

#include <algorithm>
#include <bit>

#include "phy/ldpc/encoder_bits.h"
#include "phy/ldpc/tables/base_graph.h"

namespace gstack::phy {
namespace {

constexpr size_t kCoreParityColumns = 4;
constexpr size_t kMaxKnownColumns = 22 + kCoreParityColumns;

// The Z_c bits of a row or a parity column, then anything up to bit 64 * kWords, then zeros.
template <size_t kWords>
struct alignas(32) Bits {
  uint64_t words[kWords + 4];
};

// The Z_c bits of a column twice in a row, then anything: the column rotated by a shift is what
// stands from bit `shift` on.
struct alignas(kCacheLine) Column {
  uint64_t words[16];
};

// kWords: 4 for Z_c <= 256, else 8. The constant length lets the compiler unroll and vectorize.
template <size_t kWords>
class Encoder {
 public:
  // Every column is written before it is read; clearing them would only cost time.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-member-init)
  Encoder(const BaseGraph& graph, uint16_t lifting_size) noexcept
      : graph_(graph),
        shifts_(graph.shift[lifting_index(lifting_size)]),
        z_(lifting_size),
        info_columns_(graph.info_columns) {}

  void run(uint64_t rows, const LdpcInfoBits& c, LdpcCodedBits& d) noexcept {
    for (size_t column = 0; column < info_columns_; ++column) {
      set_column(column, c.words.data(), column * z_);
    }
    d = {};
    detail::add_bits(c.words.data(), 2 * z_, (info_columns_ - 2) * z_, d.words.data(), 0);
    core_parity(d);
    for (uint64_t rest = rows & ~uint64_t{0xF}; rest != 0; rest &= rest - 1) {
      const auto row = static_cast<size_t>(std::countr_zero(rest));
      // The last entry of the row is its own parity column, not rotated.
      Bits<kWords> parity{};
      add_entries(graph_.row_begin[row], graph_.row_begin[row + 1] - 1U, parity);
      put_parity(row, parity, d);
    }
  }

 private:
  // The Z_c bits of from that start at bit `at`.
  void set_column(size_t column, const uint64_t* from, size_t at) noexcept {
    uint64_t* const twice = columns_[column].words;
    // The second time starts at bit `used` of word z_ / 64. From the next word on, the bits before
    // it are those of the first word again.
    const size_t used = z_ % 64;
    uint64_t* const again = twice + z_ / 64;
    copy_words(from, at, twice);
    copy_words(from, at + 64 - used, again + 1);
    const uint64_t end = detail::bits_at(from, at + z_ - used) & ~(~uint64_t{0} >> used);
    again[0] = end | detail::bits_at(from, at) >> used;
  }

  // 64 * kWords bits from bit `at` on.
  static void copy_words(const uint64_t* __restrict from, size_t at,
                         uint64_t* __restrict to) noexcept {
    from += at / 64;
    const size_t left = at % 64;
    for (size_t i = 0; i < kWords; ++i) {
      to[i] = from[i] << left | from[i + 1] >> 1 >> (63 - left);
    }
  }

  void add_rotated(size_t column, size_t shift, Bits<kWords>& sum) const noexcept {
    const uint64_t* const from = columns_[column].words + shift / 64;
    const size_t left = shift % 64;
    for (size_t i = 0; i < kWords; ++i) {
      sum.words[i] ^= from[i] << left | from[i + 1] >> 1 >> (63 - left);
    }
  }

  void add_entries(size_t begin, size_t end, Bits<kWords>& sum) const noexcept {
    Bits<kWords> local = sum;
    for (size_t entry = begin; entry < end; ++entry) {
      add_rotated(graph_.column[entry], shifts_[entry], local);
    }
    sum = local;
  }

  // First entry of a row that does not belong to an information column.
  size_t parity_begin(size_t row) const noexcept {
    size_t entry = graph_.row_begin[row];
    while (graph_.column[entry] < info_columns_) {
      ++entry;
    }
    return entry;
  }

  // Rows 0 to 3. The first parity column has three entries there, two of them with the same shift;
  // the other three columns have two each, without a shift. The sum of the four rows leaves the
  // first column alone, and rows 0, 1 and 2 then give one more column each.
  void core_parity(LdpcCodedBits& d) noexcept {
    Bits<kWords> sums[kCoreParityColumns];
    Bits<kWords> total{};
    size_t shift = 0;
    for (size_t row = 0; row < kCoreParityColumns; ++row) {
      const size_t parity = parity_begin(row);
      sums[row] = {};
      add_entries(graph_.row_begin[row], parity, sums[row]);
      for (size_t i = 0; i < kWords; ++i) {
        total.words[i] ^= sums[row].words[i];
      }
      if (graph_.column[parity] == info_columns_) {
        shift ^= shifts_[parity];
      }
    }
    set_column(info_columns_, total.words, 0);
    Bits<kWords> parity{};
    add_rotated(info_columns_, shift == 0 ? 0 : z_ - shift, parity);
    set_column(info_columns_, parity.words, 0);
    put_parity(0, parity, d);
    for (size_t row = 0; row + 1 < kCoreParityColumns; ++row) {
      const size_t next = info_columns_ + row + 1;
      size_t end = parity_begin(row);
      const size_t begin = end;
      while (graph_.column[end] < next) {
        ++end;
      }
      add_entries(begin, end, sums[row]);
      set_column(next, sums[row].words, 0);
      put_parity(row + 1, sums[row], d);
    }
  }

  // Parity column number `index`: 0 to 3 are the core, every other one belongs to the row of that
  // number.
  void put_parity(size_t index, const Bits<kWords>& bits, LdpcCodedBits& d) const noexcept {
    detail::add_bits(bits.words, 0, z_, d.words.data(), (info_columns_ - 2 + index) * z_);
  }

  const BaseGraph& graph_;
  const uint16_t* const shifts_;
  const size_t z_, info_columns_;
  Column columns_[kMaxKnownColumns];
};

}  // namespace

void encode(uint8_t base_graph, uint16_t lifting_size, uint64_t rows, const LdpcInfoBits& c,
            LdpcCodedBits& d) noexcept {
  const BaseGraph& graph = kBaseGraphs[base_graph - 1];
  if (lifting_size <= 256) {
    Encoder<4>(graph, lifting_size).run(rows, c, d);
  } else {
    Encoder<8>(graph, lifting_size).run(rows, c, d);
  }
}

}  // namespace gstack::phy
