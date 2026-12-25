// The decoding kernels against the arithmetic of kernels.h, written down check by check without any
// of the rotations and vectors: all lifting sizes, LLRs of every size.

#include "phy/ldpc/cpu/kernels.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "phy/ldpc/cpu/block_decoder.h"
#include "phy/ldpc/cpu/cost_model.h"
#include "phy/ldpc/row_set.h"
#include "tests/phy/ldpc_decoder/decoder_test_util.h"

namespace gstack::phy {
namespace {

using detail::BlockDecoder;
using detail::LdpcKernels;

constexpr int saturate(int value) { return std::clamp(value, -128, 127); }

class Textbook {
 public:
  Textbook(const LdpcJob& job, const std::vector<int8_t>& llr)
      : z_(job.lifting_size),
        rows_(job.active_rows),
        graph_(kBaseGraphs[job.base_graph - 1]),
        shift_(graph_.shift[lifting_index(job.lifting_size)]),
        order_(detail::kRowOrder.at(job.base_graph - 1U)),
        bits_(graph_.columns * z_),
        messages_(graph_.edges * z_) {
    std::copy_n(llr.begin(), job.n_cb, bits_.begin() + static_cast<ptrdiff_t>(2 * z_));
    std::fill_n(bits_.begin() + job.info_bits, job.filler_bits, 127);
    // More than one in seven of the values that are not 0 is 1 or -1: among the first 64 of every
    // column in use, 32 if there are not so many. Shorter columns are repeated.
    size_t weak = 0;
    size_t seen = 0;
    for (size_t column = 0; column < graph_.columns; ++column) {
      const size_t shared = graph_.info_columns + size_t{4};
      if (column >= shared && (rows_ >> (column - graph_.info_columns) & 1) == 0) {
        continue;
      }
      for (size_t i = 0; i < (z_ < 64 ? 32 : 64); ++i) {
        const int value = bits_[column * z_ + i % z_];
        seen += value != 0 ? 1U : 0U;
        weak += std::abs(value) == 1 ? 1U : 0U;
      }
    }
    weak_ = 7 * weak > seen;
  }

  bool weak() const { return weak_; }

  void iterate() {
    std::vector<int*> bit;
    std::vector<int> input;
    for (size_t i = 0; i < graph_.rows; ++i) {
      const size_t row = order_[i];
      if ((rows_ >> row & 1) == 0) {
        continue;
      }
      const size_t begin = graph_.row_begin[row];
      const size_t shared = graph_.row_begin[row + 1] - begin - (row >= 4 ? 1 : 0);
      // 2 steps, but 1 for the later rows from the third iteration on. If many LLRs are weak, 1 in
      // these rows and 0 from the fifth iteration on.
      const int offset = row < 4 ? 2 : weak_ ? (iteration_ < 4 ? 1 : 0) : iteration_ < 2 ? 2 : 1;
      for (size_t check = 0; check < z_; ++check) {
        bit.clear();
        input.clear();
        for (size_t e = 0; e < shared; ++e) {
          const size_t column = graph_.column[begin + e];
          bit.push_back(&bits_[column * z_ + (check + shift_[begin + e]) % z_]);
          input.push_back(saturate(*bit.back() - messages_[(begin + e) * z_ + check]));
        }
        // Behind the shared columns the one of the row itself, with shift 0.
        const int own = row >= 4 ? bits_[graph_.column[begin + shared] * z_ + check] : 127;
        const auto negative =
            std::count_if(input.begin(), input.end(), [](int q) { return q < 0; }) +
            (own < 0 ? 1 : 0);
        for (size_t e = 0; e < shared; ++e) {
          int least = std::min(31 + offset, std::abs(own));  // no message is larger than 31
          for (size_t other = 0; other < shared; ++other) {
            least = other == e ? least : std::min(least, std::abs(input[other]));
          }
          const bool minus = (negative - (input[e] < 0 ? 1 : 0)) % 2 != 0;
          const bool certain =
              negative % 2 == 0 ? input[e] == 127 : input[e] == -128;  // the exception
          const int size = certain ? 0 : std::max(least - offset, 0);
          const int message = minus ? -size : size;
          messages_[(begin + e) * z_ + check] = message;
          *bit[e] = saturate(input[e] + message);
        }
      }
    }
    ++iteration_;
  }

  int posterior(size_t bit) const { return bits_[bit]; }

 private:
  size_t z_;
  uint64_t rows_;
  const BaseGraph& graph_;
  const uint16_t* shift_;
  std::array<uint8_t, kMaxGraphRows> order_;
  int iteration_ = 0;
  bool weak_ = false;
  std::vector<int> bits_, messages_;
};

class LdpcKernelTest : public testing::TestWithParam<const LdpcKernels*> {};
constexpr const auto path_name = [](const auto& info) { return std::string(info.param->name); };
INSTANTIATE_TEST_SUITE_P(Phy, LdpcKernelTest, testing::ValuesIn(detail::runnable_ldpc_kernels()),
                         path_name);

// What the received LLRs look like. The last three are close to the limit between the two sets of
// offsets, or on either side of it in different places.
enum class Llrs : uint8_t {
  Any,  // as large as they get
  Small,
  MostlyNone,     // and many weak ones
  SomeWeak,       // a little more than one in seven
  WeakBehind,     // from the 33rd value of each column on
  WeakExtension,  // in the parity columns of rows 4 and up
};
constexpr size_t kLlrKinds = 6;

std::vector<int8_t> random_llr(std::mt19937_64& random, const LdpcJob& job, Llrs kind) {
  const size_t z = job.lifting_size;
  const size_t extension = (test::kGraphSizes[job.base_graph - 1].info_columns + size_t{2}) * z;
  std::vector<int8_t> llr(job.n_cb);
  for (size_t i = 0; i < llr.size(); ++i) {
    const int value = static_cast<int>(random() % 256) - 128;
    const int sign = value % 2 == 0 ? 1 : -1;
    int result = 0;
    switch (kind) {
      case Llrs::Any:
        result = value;
        break;
      case Llrs::Small:
        result = value / 8;
        break;
      case Llrs::MostlyNone:
        result = value > 100 ? 9 : value < -90 ? -1 : 0;
        break;
      case Llrs::SomeWeak:
        result = std::abs(value) < 20 ? sign : 9 * sign;
        break;
      case Llrs::WeakBehind:
        result = i % z >= 32 ? sign : 9 * sign;
        break;
      case Llrs::WeakExtension:
        result = i >= extension ? sign : 9 * sign;
        break;
    }
    llr[i] = static_cast<int8_t>(result);
  }
  return llr;
}

TEST_P(LdpcKernelTest, ComputesWhatItsHeaderSays) {
  std::mt19937_64 random(3);
  const auto decoder = std::make_unique<BlockDecoder>(*GetParam());
  std::array<size_t, 2> blocks{};  // by the choice of the offsets
  size_t next = 0;
  for (const uint8_t base_graph : {uint8_t{1}, uint8_t{2}}) {
    const test::GraphSize size = test::kGraphSizes[base_graph - 1];
    for (const uint16_t z : test::lifting_sizes()) {
      SCOPED_TRACE("base graph " + std::to_string(base_graph) + ", Z_c " + std::to_string(z));
      const std::array<uint64_t, kCostRowSets> sets = cost_row_sets(base_graph);
      for (size_t set = 0; set < sets.size(); ++set, ++next) {
        const uint64_t rows = sets[set];
        LdpcJob job{};
        const auto filler = static_cast<uint16_t>(random() % (size_t{2} * z));
        // A limited buffer that ends within a column.
        const size_t whole = (size.columns - 2) * size_t{z};
        const auto n_cb =
            static_cast<uint16_t>(whole - (set == 2 ? random() % (size_t{3} * z) : 0));
        test::describe(test::code_of(base_graph, z, filler, CbCrc::Crc16, n_cb), rows, job);
        // Every kind meets every set of rows, at one lifting size or another.
        // On both sides of Z_c = 64, how many values of a column count has to make the difference.
        const auto kind = z == 60 || z == 64
                              ? Llrs::WeakBehind
                              : static_cast<Llrs>((next + next / sets.size()) % kLlrKinds);
        const std::vector<int8_t> llr = random_llr(random, job, kind);
        Textbook expected(job, llr);
        ++blocks.at(expected.weak() ? 1 : 0);
        decoder->start(job, llr.data());
        for (int iteration = 0; iteration < 6; ++iteration) {
          expected.iterate();
          decoder->iterate();
          size_t wrong = 0;
          for (size_t bit = 0; bit < (size.info_columns + size_t{4}) * z; ++bit) {
            wrong += expected.posterior(bit) != decoder->posterior(bit) ? 1U : 0U;
          }
          ASSERT_EQ(wrong, 0) << "iteration " << iteration << ", rows " << rows;
        }
        // The hard decisions, by way of write().
        static_cast<void>(decoder->crc_holds());
        std::vector<uint8_t> packed(job.out_bits / 8U + 1);
        decoder->write(packed.data());
        test::Bits bits;
        for (size_t bit = 0; bit < job.out_bits / size_t{8} * 8; ++bit) {
          bits.push_back(expected.posterior(bit) < 0 ? 1 : 0);
        }
        bits.resize(packed.size() * 8);
        ASSERT_EQ(packed, test::pack(bits));
      }
    }
  }
  EXPECT_GT(blocks[0], 50);
  EXPECT_GT(blocks[1], 50);
}

// The largest and the smallest value in all places: nothing may wrap around.
TEST_P(LdpcKernelTest, SaturatesInsteadOfWrapping) {
  const auto decoder = std::make_unique<BlockDecoder>(*GetParam());
  for (const int8_t value : {int8_t{127}, int8_t{-128}}) {
    LdpcJob job{};
    const LdpcSegmentation code = test::code_of(1, 384, 0, CbCrc::Crc24B);
    test::describe(code, (uint64_t{1} << 46) - 1, job);
    const std::vector<int8_t> llr(code.n_cb, value);
    Textbook expected(job, llr);
    decoder->start(job, llr.data());
    for (int iteration = 0; iteration < 8; ++iteration) {
      expected.iterate();
      decoder->iterate();
      for (size_t bit = 0; bit < size_t{26} * 384; ++bit) {
        ASSERT_EQ(decoder->posterior(bit), expected.posterior(bit)) << iteration << " " << bit;
      }
    }
  }
}

}  // namespace
}  // namespace gstack::phy
