// What fixed-point min-sum costs against sum-product with the same number of iterations: the SNR by
// which the decoder needs more power until one block in 100 is lost (phy.md 8.2, "LDPC kaybı").

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "phy/ldpc/decoder.h"
#include "phy/modulation/demapper.h"
#include "phy/modulation/mapper.h"
#include "tests/common/tsan_scaled.h"
#include "tests/phy/ldpc_decoder/decoder_test_util.h"
#include "tests/phy/ldpc_decoder/sum_product.h"
#include "tests/vectors/io/vector_file.h"

namespace gstack::phy {
namespace {

using test::Bits;
using vectors::VectorFile;

constexpr uint8_t kIterations = 8;  // phy.md 4.1
constexpr double kTarget = 1e-2;

// Random code blocks over AWGN, with a whole buffer and e bits per transmission.
class Link {
 public:
  Link(const LdpcSegmentation& code, uint8_t qm, uint32_t e, uint64_t seed,
       const std::vector<uint8_t>& rvs = {0})
      : code_(code), qm_(qm), e_(e), random_(seed), buffer_(code) {
    for (const uint8_t rv : rvs) {
      transmissions_.push_back({rate_matching(code, rv, qm), {}, {}});
      buffer_.rows |= transmitted_rows(transmissions_.back().rm, e);
    }
  }

  void next_block() {
    info_ = test::random_info(random_, code_);
    d_ = test::encoded(code_, info_);
    for (Transmission& t : transmissions_) {
      std::vector<uint8_t> f(e_ / 8 + 1);
      rate_match(t.rm, d_, e_, f.data(), 0);
      t.sent.resize(e_ / qm_);
      map(qm_, f.data(), 0, 1, t.sent);
      t.noise.resize(t.sent.size());
      std::generate(t.noise.begin(), t.noise.end(),
                    [&] { return cf32(normal_(random_), normal_(random_)); });
    }
  }

  // The same noise at every SNR, in dB per symbol.
  void receive(double snr_db) {
    const auto variance = static_cast<float>(std::pow(10, -snr_db / 10));
    const float deviation = std::sqrt(variance / 2);
    bool new_data = true;
    for (const Transmission& t : transmissions_) {
      std::vector<cf32> symbols(t.sent.size());
      for (size_t i = 0; i < symbols.size(); ++i) {
        symbols[i] = t.sent[i] + deviation * t.noise[i];
      }
      std::vector<int8_t> llr(e_);
      demap(qm_, symbols, std::vector<float>(symbols.size(), variance), kLlrScale, llr);
      rate_dematch(t.rm, llr, new_data, buffer_.llr.data());
      new_data = false;
    }
  }

  // A wrong block with a valid CRC counts as lost. That happens: 851 patterns of 4 wrong bits in a
  // block of 112 are multiples of the generator of CRC24B, and one iteration before the last wrong
  // bits are few. That no bit may be unknown halves their number (CRC16: an eighth is left).
  [[nodiscard]] bool decoded(LdpcDecoder& decoder) {
    const test::Decoded result = test::decode(decoder, code_, buffer_, buffer_.rows, kIterations);
    const bool ok = result.status == CbStatus::Ok;
    const bool right = result.bits == test::pack(test::slice(info_, 0, code_.out_bits));
    ++decodings_;
    undetected_ += ok && !right ? 1 : 0;
    return ok && right;
  }
  // Measured: 9 in a million with the block of 112 bits near one lost block in 100, none in the
  // 122 000 decodings of all the others here. The limit is five times that, and none for those.
  void expect_few_undetected_errors() const {
    std::printf("%d wrong blocks with a valid CRC in %d decodings\n", undetected_, decodings_);
    EXPECT_LE(undetected_, decodings_ / 20000) << "of " << decodings_;
  }

  // The same LLRs in the reference decoder.
  [[nodiscard]] bool decoded_by_sum_product() const {
    const size_t unsent = size_t{2} * code_.lifting_size;
    Bits sent = info_;
    sent.resize(size_t{code_.info_bits} + code_.filler_bits);
    std::vector<float> llr(unsent + code_.n_cb);
    std::transform(buffer_.llr.begin(), buffer_.llr.end(),
                   llr.begin() + static_cast<ptrdiff_t>(unsent),
                   [](int8_t step) { return static_cast<float>(step) / kLlrScale; });
    std::fill_n(llr.begin() + code_.info_bits, code_.filler_bits, 100.0F);
    return test::SumProduct(code_.base_graph, code_.lifting_size, buffer_.rows)
        .decodes(llr, sent, code_.info_bits, kIterations);
  }

 private:
  struct Transmission {
    LdpcRateMatching rm;
    std::vector<cf32> sent, noise;
  };

  LdpcSegmentation code_;
  uint8_t qm_;
  uint32_t e_;
  std::vector<Transmission> transmissions_;
  std::mt19937_64 random_;
  std::normal_distribution<float> normal_;
  Bits info_;
  LdpcCodedBits d_{};
  test::SoftBuffer buffer_;
  int decodings_ = 0, undetected_ = 0;
};

struct Point {
  double snr_db;
  double lost;  // share of the blocks
};

// log-linear between two points. Without a loss at the second one: half a block of `blocks`.
std::optional<double> crossing(const std::vector<Point>& points, double blocks) {
  for (size_t i = 0; i + 1 < points.size(); ++i) {
    const double above = points[i].lost;
    const double below = std::max(points[i + 1].lost, 0.5 / blocks);
    if (above > kTarget && below <= kTarget) {
      return points[i].snr_db + std::log(above / kTarget) / std::log(above / below) *
                                    (points[i + 1].snr_db - points[i].snr_db);
    }
  }
  return std::nullopt;
}

// --- The codes of the reference curves, QPSK
// ------------------------------------------------------

struct ReferenceCase {
  const char* name;
  int blocks;
  double max_loss_db;  // phy.md 8.2 permits 0.3; the decoder is better, and this keeps it there
};

class LdpcLoss : public testing::TestWithParam<ReferenceCase> {};
constexpr const auto case_name = [](const auto& info) { return std::string(info.param.name); };
INSTANTIATE_TEST_SUITE_P(Phy, LdpcLoss,
                         testing::Values(ReferenceCase{"a9_4_rate_0p93", 4000, 0.2},
                                         ReferenceCase{"a4_12", 4000, 0.2},
                                         ReferenceCase{"a1_5", 4000, 0.2},
                                         ReferenceCase{"tbs984_rate_0p46", 10000, 0.2},
                                         ReferenceCase{"tbs96_rate_0p21", 40000, 0.2},
                                         ReferenceCase{"a3_12", 4000, 0.2}),
                         case_name);

TEST_P(LdpcLoss, StaysBelowTheLimit) {
  const ReferenceCase& c = GetParam();
  const VectorFile file = VectorFile::open("decoders/ldpc_bler.vec");
  const auto& reference = file[c.name];
  const auto value = [&](const char* name) {
    return static_cast<uint32_t>(reference[name].integer());
  };
  const auto snr_db = reference["snr_db"].array<double>();
  const auto blocks = reference["blocks"].array<uint32_t>();
  const auto errors = reference["errors"].array<uint32_t>();  // [snr][iterations - 1]
  const size_t max_iterations = errors.size() / snr_db.size();
  std::vector<Point> curve;
  for (size_t i = 0; i < snr_db.size(); ++i) {
    curve.push_back(
        {snr_db[i], static_cast<double>(errors[i * max_iterations + kIterations - 1]) / blocks[i]});
  }
  const std::optional<double> sum_product = crossing(curve, 1000);
  ASSERT_TRUE(sum_product.has_value());

  const LdpcSegmentation code =
      test::code_of(static_cast<uint8_t>(value("base_graph")), static_cast<uint16_t>(value("z")),
                    static_cast<uint16_t>(value("filler")), CbCrc::Crc24B);
  ASSERT_EQ(code.info_bits, value("info_bits"));
  Link link(code, 2, value("e"), 1);
  test::SteppedDecoder decoder;
  std::vector<double> losses;  // offsets from the reference
  for (double loss = -0.1; loss < c.max_loss_db + 0.05; loss += 0.1) {
    losses.push_back(loss);
  }
  const int blocks_here = tsan_scaled(c.blocks);
  std::vector<int> lost(losses.size());
  for (int block = 0; block < blocks_here; ++block) {
    link.next_block();
    for (size_t i = 0; i < losses.size(); ++i) {
      link.receive(*sum_product + losses[i]);
      lost[i] += link.decoded(*decoder) ? 0 : 1;
    }
  }
  std::vector<Point> own;
  for (size_t i = 0; i < losses.size(); ++i) {
    own.push_back({losses[i], static_cast<double>(lost[i]) / blocks_here});
  }
  const std::optional<double> loss = crossing(own, blocks_here);
  const size_t last = losses.size() - 1;
  std::printf("%s: sum-product %.2f dB, loss %.2f dB, %d of %d blocks lost at %.1f dB more\n",
              c.name, *sum_product, loss.value_or(NAN), lost.at(last), blocks_here,
              losses.at(last));
  EXPECT_LE(own.at(last).lost, kTarget);
  link.expect_few_undetected_errors();
}

// --- Higher modulations, against the sum-product decoder with the same LLRs ----------------------

struct ModulationCase {
  const char* name;
  uint8_t qm;
  uint8_t base_graph;
  uint16_t z, info_bits;
  uint32_t e;
  double snr_db;  // where sum-product loses about one block in 100
};

class LdpcModulationLoss : public testing::TestWithParam<ModulationCase> {};
INSTANTIATE_TEST_SUITE_P(Phy, LdpcModulationLoss,
                         testing::Values(ModulationCase{"qam16_0p33", 4, 2, 104, 1000, 3012, 4.3},
                                         ModulationCase{"qam16_0p64", 4, 2, 104, 1000, 1556, 9.4},
                                         ModulationCase{"qam64_0p43", 6, 2, 104, 1000, 2340, 10.0},
                                         ModulationCase{"qam64_0p93", 6, 1, 48, 1056, 1140, 20.5},
                                         ModulationCase{"qam256_0p67", 8, 2, 104, 1000, 1504, 19.5},
                                         ModulationCase{"qam256_0p92", 8, 1, 48, 1056, 1144, 26.2}),
                         case_name);

TEST_P(LdpcModulationLoss, StaysBelowTheLimit) {
  const ModulationCase& c = GetParam();
  constexpr int kBlocks = tsan_scaled(3000);
  constexpr double kMaxLossDb = 0.25;
  const auto filler =
      static_cast<uint16_t>(test::kGraphSizes[c.base_graph - 1].info_columns * c.z - c.info_bits);
  const LdpcSegmentation code = test::code_of(c.base_graph, c.z, filler, CbCrc::Crc24B);
  Link link(code, c.qm, c.e, 2);
  test::SteppedDecoder decoder;
  int lost_sum_product = 0;
  int lost = 0;
  for (int block = 0; block < kBlocks; ++block) {
    link.next_block();
    link.receive(c.snr_db);
    lost_sum_product += link.decoded_by_sum_product() ? 0 : 1;
    link.receive(c.snr_db + kMaxLossDb);
    lost += link.decoded(*decoder) ? 0 : 1;
  }
  std::printf("%s: %d of %d blocks lost at %.2f dB with sum-product, %d at %.2f dB\n", c.name,
              lost_sum_product, kBlocks, c.snr_db, lost, c.snr_db + kMaxLossDb);
  // The comparison says something only near one block in 100.
  EXPECT_GE(lost_sum_product, kBlocks / 300);
  EXPECT_LE(lost_sum_product, kBlocks / 30);
  EXPECT_LE(lost, lost_sum_product);
  link.expect_few_undetected_errors();
}

// Far above the SNR that it needs no block may fail: if the messages were larger than they are, the
// LLRs would saturate, and one block in 75 would be lost here.
TEST(LdpcHighSnr, LosesNoBlock) {
  const LdpcSegmentation code = test::code_of(1, 384, 0, CbCrc::Crc24B);
  Link link(code, 2, 12800, 3);
  test::SteppedDecoder decoder;
  constexpr int kBlocks = tsan_scaled(1000);
  int lost = 0;
  for (int block = 0; block < kBlocks; ++block) {
    link.next_block();
    link.receive(8);
    lost += link.decoded(*decoder) ? 0 : 1;
  }
  EXPECT_EQ(lost, 0) << "of " << kBlocks;
}

// The third retransmission of a TB with 256QAM leaves many LLRs of 1 and -1. With the offsets for
// such blocks (kernels.h) the decoder is better than sum-product in the order of the rows; with
// those for other blocks it would lose more.
TEST(LdpcRetransmissionLoss, IsNoneWith256Qam) {
  constexpr int kBlocks = tsan_scaled(600);
  constexpr double kSnrDb = 6.45;
  Link link(test::code_of(2, 384, 0, CbCrc::Crc24B), 8, 5736, 4, {0, 2, 3, 1});
  test::SteppedDecoder decoder;
  int lost_sum_product = 0;
  int lost = 0;
  for (int block = 0; block < kBlocks; ++block) {
    link.next_block();
    link.receive(kSnrDb);
    lost_sum_product += link.decoded_by_sum_product() ? 0 : 1;
    lost += link.decoded(*decoder) ? 0 : 1;
  }
  std::printf("%d of %d blocks lost with sum-product, %d by the decoder\n", lost_sum_product,
              kBlocks, lost);
  EXPECT_GE(lost_sum_product, kBlocks / 300);
  EXPECT_LE(lost_sum_product, kBlocks / 30);
  EXPECT_LE(lost, lost_sum_product);
}

// The sum-product decoder of this test against the one of tests/reference.
TEST(SumProductTest, MatchesTheReferenceCurve) {
  const VectorFile file = VectorFile::open("decoders/ldpc_bler.vec");
  const auto& c = file["tbs984_rate_0p46"];
  const auto snr_db = c["snr_db"].array<double>();
  const auto blocks = c["blocks"].array<uint32_t>();
  const auto errors = c["errors"].array<uint32_t>();
  const size_t max_iterations = errors.size() / snr_db.size();
  const LdpcSegmentation code =
      test::code_of(2, 104, static_cast<uint16_t>(c["filler"].integer()), CbCrc::Crc24B);
  size_t checked = 0;
  for (size_t point = 0; point < snr_db.size(); ++point) {
    const double expected =
        static_cast<double>(errors[point * max_iterations + kIterations - 1]) / blocks[point];
    if (expected < 0.02 || expected > 0.5) {
      continue;
    }
    constexpr int kBlocks = tsan_scaled(1000);
    Link link(code, 2, static_cast<uint32_t>(c["e"].integer()), point);
    int lost = 0;
    for (int block = 0; block < kBlocks; ++block) {
      link.next_block();
      link.receive(snr_db[point]);
      lost += link.decoded_by_sum_product() ? 0 : 1;
    }
    // Four standard deviations of the difference of two binomial estimates.
    const double deviation =
        std::sqrt(expected * (1 - expected) * (1.0 / kBlocks + 1.0 / blocks[point]));
    EXPECT_NEAR(static_cast<double>(lost) / kBlocks, expected, 4 * deviation) << snr_db[point];
    ++checked;
  }
  EXPECT_GE(checked, 3U);
}

}  // namespace
}  // namespace gstack::phy
