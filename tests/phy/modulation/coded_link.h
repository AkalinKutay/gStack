#pragma once

// LDPC-coded transmission over AWGN, to express the error of the LLRs as a loss
// in SNR. Independent of the coding modules of src/phy apart from the base graph tables.

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <random>
#include <span>
#include <vector>

#include "common/types.h"
#include "phy/ldpc/tables/base_graph.h"
#include "tests/phy/modulation/modulation_test_util.h"

namespace gstack::phy::test {

// One code block, rv 0, without limited buffer.
struct Code {
  uint8_t base_graph;
  uint16_t z;
  uint16_t info_bits;  // K' = K - F
  uint32_t e;
};

// The decoder computes with integers, LLRs in steps of 1/128: fine enough to pass for exact and
// much faster than floating point in the emulated aarch64 build.
inline constexpr int32_t kLlrUnit = 128;

// ln(1 + e^-x), x >= 0; zero from x = 16 on.
inline const std::vector<int32_t> kJacobian = [] {
  std::vector<int32_t> table;
  for (int32_t x = 0; x <= 16 * kLlrUnit; ++x) {
    const double exact = std::log1p(std::exp(-static_cast<double>(x) / kLlrUnit));
    table.push_back(static_cast<int32_t>(std::lrint(kLlrUnit * exact)));
  }
  return table;
}();
inline int32_t jacobian(int32_t x) {
  return kJacobian[static_cast<size_t>(std::min(x, 16 * kLlrUnit))];
}

// LLR of the sum of two bits; (|a + b| - |a - b|) / 2 is the smaller magnitude with both signs.
inline int32_t box_plus(int32_t a, int32_t b) {
  const int32_t sum = std::abs(a + b);
  const int32_t difference = std::abs(a - b);
  return (sum - difference) / 2 + jacobian(sum) - jacobian(difference);
}

// Row-serial sum-product decoder with the exact check node rule.
class SumProductDecoder {
 public:
  SumProductDecoder(const Code& code, size_t iterations)
      : code_(code), graph_(kBaseGraphs[code.base_graph - 1]), iterations_(iterations) {
    const size_t z = code.z;
    const size_t filler = graph_.info_columns * z - code.info_bits;
    const size_t sent = std::min<size_t>(code.e, (graph_.columns - 2U) * z - filler);
    // The last column that got a bit; the parity column of row r is info_columns + r.
    const size_t columns = 2 + (sent + filler + z - 1) / z;
    rows_ = std::max<size_t>(4, columns - graph_.info_columns);
    a_posteriori_.resize(graph_.columns * z);
    messages_.resize(graph_.edges * z);
    constexpr size_t kMaxDegree = 19;
    input_.resize(kMaxDegree * z);
    before_.resize((kMaxDegree + 1) * z);
    behind_.resize(z);
  }

  // llr: e LLRs in the order of TS 38.212 5.4.2.1. True if the all-zero information comes
  // out of one of the iterations.
  bool decodes_zeros(std::span<const float> llr) {
    const size_t z = code_.z;
    const size_t buffer = (graph_.columns - 2U) * z;
    const size_t filler_end = (graph_.info_columns - 2U) * z;
    const size_t filler_begin = code_.info_bits - 2 * z;
    std::fill(a_posteriori_.begin(), a_posteriori_.end(), 0);
    std::fill(messages_.begin(), messages_.end(), 0);
    size_t position = 0;
    for (const float value : llr) {
      if (position == filler_begin) {
        position = filler_end;
      }
      a_posteriori_[2 * z + position] +=
          static_cast<int32_t>(std::lrint(std::clamp(value, -1e3F, 1e3F) * kLlrUnit));
      position = position + 1 == buffer ? 0 : position + 1;
    }
    std::fill(a_posteriori_.begin() + code_.info_bits,
              a_posteriori_.begin() + static_cast<ptrdiff_t>(graph_.info_columns * z),
              1000 * kLlrUnit);
    for (size_t i = 0; i < iterations_; ++i) {
      for (size_t row = 0; row < rows_; ++row) {
        update_row(row);
      }
      // Stands for the CRC.
      if (std::all_of(a_posteriori_.begin(), a_posteriori_.begin() + code_.info_bits,
                      [](int32_t value) { return value > 0; })) {
        return true;
      }
    }
    return false;
  }

 private:
  // All z checks of a row in step: a chain of dependent sums for each of them would be slower.
  void update_row(size_t row) {
    const size_t z = code_.z;
    const uint16_t* const shifts = graph_.shift[lifting_index(code_.z)];
    const size_t begin = graph_.row_begin[row];
    const size_t degree = graph_.row_begin[row + 1] - begin;
    const auto input = [&](size_t i) { return input_.data() + i * z; };
    const auto before = [&](size_t i) { return before_.data() + i * z; };  // inputs 0 ... i - 1
    for (size_t i = 0; i < degree; ++i) {
      int32_t* const bits = a_posteriori_.data() + graph_.column[begin + i] * z;
      const int32_t* const message = messages_.data() + (begin + i) * z;
      const size_t shift = shifts[begin + i];
      for (size_t check = 0; check < z; ++check) {
        const size_t bit = check + shift < z ? check + shift : check + shift - z;
        input(i)[check] = bits[bit] - message[check];
      }
      for (size_t check = 0; check < z; ++check) {
        before(i + 1)[check] =
            i == 0 ? input(0)[check] : box_plus(before(i)[check], input(i)[check]);
      }
    }
    for (size_t i = degree; i-- > 0;) {
      int32_t* const bits = a_posteriori_.data() + graph_.column[begin + i] * z;
      int32_t* const message = messages_.data() + (begin + i) * z;
      const size_t shift = shifts[begin + i];
      for (size_t check = 0; check < z; ++check) {
        const int32_t own = input(i)[check];
        int32_t& behind = behind_[check];
        const int32_t others = i == 0            ? behind
                               : i + 1 == degree ? before(i)[check]
                                                 : box_plus(before(i)[check], behind);
        behind = i + 1 == degree ? own : box_plus(behind, own);
        message[check] = others;
        bits[check + shift < z ? check + shift : check + shift - z] = own + others;
      }
    }
  }

  Code code_;
  const BaseGraph& graph_;
  size_t iterations_, rows_ = 0;
  std::vector<int32_t> a_posteriori_, messages_;
  std::vector<int32_t> input_, before_, behind_;  // of one row
};

// Bits of one axis of all 2^(Q_m / 2) levels, to demap both axes apart.
struct AxisLevels {
  explicit AxisLevels(uint8_t qam_order) : axis_bits(qam_order / 2U) {
    for (size_t index = 0; index < size_t{1} << axis_bits; ++index) {
      Bits bits(qam_order);
      for (size_t k = 0; k < axis_bits; ++k) {
        bits[2 * k] = static_cast<uint8_t>(index >> (axis_bits - 1 - k) & 1);
      }
      level.push_back(modulate(bits).real());
    }
  }
  size_t axis_bits;
  std::vector<double> level;  // the first bit is the most significant one of the index
};

// Exact LLRs ln(P(0) / P(1)).
inline void log_map(const AxisLevels& axis, std::span<const cf32> symbols, double noise_var,
                    std::span<float> llr) {
  const size_t order = 2 * axis.axis_bits;
  for (size_t i = 0; i < symbols.size(); ++i) {
    for (size_t part = 0; part < 2; ++part) {
      const auto x = static_cast<double>(part == 0 ? symbols[i].real() : symbols[i].imag());
      double nearest = 1e9;
      for (const double level : axis.level) {
        nearest = std::min(nearest, (x - level) * (x - level));
      }
      std::array<std::array<double, 2>, 4> sum{};
      for (size_t index = 0; index < axis.level.size(); ++index) {
        const double distance = (x - axis.level[index]) * (x - axis.level[index]);
        const double p = std::exp((nearest - distance) / noise_var);
        for (size_t k = 0; k < axis.axis_bits; ++k) {
          sum[k][index >> (axis.axis_bits - 1 - k) & 1] += p;
        }
      }
      for (size_t k = 0; k < axis.axis_bits; ++k) {
        // 1e-300 only where the exact value is far beyond every LLR that matters.
        llr[order * i + 2 * k + part] = static_cast<float>(std::log(std::max(sum[k][0], 1e-300)) -
                                                           std::log(std::max(sum[k][1], 1e-300)));
      }
    }
  }
}

// A block sent with random scrambling. The code is linear, so the all-zero word stands for all.
class CodedLink {
 public:
  CodedLink(uint8_t qam_order, const Code& code, size_t iterations, uint64_t seed)
      : order_(qam_order),
        code_(code),
        decoder_(code, iterations),
        points_(constellation(qam_order)),
        random_(seed),
        scrambling_(code.e),
        sent_(code.e / qam_order),
        noise_(sent_.size()),
        symbols_(sent_.size()),
        llr_(code.e),
        deinterleaved_(code.e) {}

  void next_block() {
    for (size_t i = 0; i < sent_.size(); ++i) {
      size_t label = 0;
      for (size_t k = 0; k < order_; ++k) {
        const auto bit = static_cast<uint8_t>(random_() & 1);
        scrambling_[order_ * i + k] = bit;
        label = 2 * label + bit;
      }
      sent_[i] = points_[label];
      const double re = normal_(random_);
      const double im = normal_(random_);
      noise_[i] = {re, im};
    }
  }

  // Transmits the current block at E_s/N_0 = snr_db; demap(symbols, noise_var, llr) returns LLRs in
  // natural units. True if the block arrives.
  template <class Demap>
  bool transmit(double snr_db, const Demap& demap) {
    const double noise_var = std::pow(10.0, -snr_db / 10);
    for (size_t i = 0; i < sent_.size(); ++i) {
      symbols_[i] = cf32(sent_[i] + std::sqrt(noise_var / 2) * noise_[i]);
    }
    demap(std::span<const cf32>(symbols_), noise_var, std::span<float>(llr_));
    // TS 38.212 V17.13.0 5.4.2.2 backwards.
    const size_t columns = sent_.size();
    for (size_t j = 0; j < columns; ++j) {
      for (size_t i = 0; i < order_; ++i) {
        const float value = llr_[i + j * order_];
        deinterleaved_[i * columns + j] = scrambling_[i + j * order_] != 0 ? -value : value;
      }
    }
    return decoder_.decodes_zeros(deinterleaved_);
  }

 private:
  size_t order_;
  Code code_;
  SumProductDecoder decoder_;
  std::vector<std::complex<double>> points_;
  std::mt19937_64 random_;
  std::normal_distribution<double> normal_;
  Bits scrambling_;
  std::vector<std::complex<double>> sent_, noise_;
  std::vector<cf32> symbols_;
  std::vector<float> llr_, deinterleaved_;
};

}  // namespace gstack::phy::test
