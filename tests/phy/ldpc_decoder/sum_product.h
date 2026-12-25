#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "phy/ldpc/tables/base_graph.h"

namespace gstack::phy::test {

// Row-serial sum-product decoder with the exact check node rule, the reference of phy.md 8.2, for
// the codes that tests/vectors/decoders/ldpc_bler.vec does not have. Shares only the tables of the
// standard with src/phy/ldpc.
class SumProduct {
 public:
  // rows: the active ones.
  SumProduct(uint8_t base_graph, uint16_t z, uint64_t rows)
      : z_(z),
        rows_(rows),
        graph_(kBaseGraphs[base_graph - 1]),
        shift_(graph_.shift[lifting_index(z)]) {}

  // llr: all bits of the code word, the first two columns included; natural units. sent: their
  // values. True if one of the iterations ends with the first info_bits bits right.
  bool decodes(std::span<const float> llr, std::span<const uint8_t> sent, size_t info_bits,
               int iterations) {
    bits_.assign(llr.begin(), llr.end());
    messages_.assign(graph_.edges * z_, 0);
    for (int i = 0; i < iterations; ++i) {
      for (size_t row = 0; row < graph_.rows; ++row) {
        if ((rows_ >> row & 1) != 0) {
          update(row);
        }
      }
      size_t right = 0;
      while (right < info_bits && (bits_[right] < 0) == (sent[right] != 0)) {
        ++right;
      }
      if (right == info_bits) {
        return true;
      }
    }
    return false;
  }

 private:
  // ln(1 + e^-x) for x >= 0, from a table with steps of 1/64.
  static float correction(float x) {
    static const std::vector<float> table = [] {
      std::vector<float> values(kCorrections);
      for (size_t i = 0; i < values.size(); ++i) {
        values[i] = std::log1p(std::exp(-static_cast<float>(i) / 64));
      }
      return values;
    }();
    return table[static_cast<size_t>(std::min(std::lrint(x * 64), long{kCorrections - 1}))];
  }

  // LLR of the sum of two bits: the smaller magnitude with both signs, corrected.
  static float box_plus(float a, float b) {
    const float sum = std::abs(a + b);
    const float difference = std::abs(a - b);
    return (sum - difference) / 2 + correction(sum) - correction(difference);
  }

  void update(size_t row) {
    const size_t begin = graph_.row_begin[row];
    const size_t degree = graph_.row_begin[row + 1] - begin;
    std::vector<float*> bit(degree);
    std::vector<float> input(degree);
    std::vector<float> before(degree);  // box-plus of the inputs before this one
    for (size_t check = 0; check < z_; ++check) {
      for (size_t e = 0; e < degree; ++e) {
        bit[e] = &bits_[graph_.column[begin + e] * z_ + (check + shift_[begin + e]) % z_];
        input[e] = *bit[e] - messages_[(begin + e) * z_ + check];
        before[e] = e == 0 ? kCertain : box_plus(before[e - 1], input[e - 1]);
      }
      float behind = kCertain;
      for (size_t e = degree; e-- > 0;) {
        const float message = box_plus(before[e], behind);
        behind = box_plus(behind, input[e]);
        messages_[(begin + e) * z_ + check] = message;
        *bit[e] = input[e] + message;
      }
    }
  }

  static constexpr float kCertain = 1000;
  static constexpr size_t kCorrections = 1024;  // up to x = 16, where it is 10^-7

  size_t z_;
  uint64_t rows_;
  const BaseGraph& graph_;
  const uint16_t* shift_;
  std::vector<float> bits_, messages_;
};

}  // namespace gstack::phy::test
