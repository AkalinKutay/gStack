// Whole code blocks through LdpcDecoder: reference code words of tests/reference and Sionna, all
// codes without noise, and the choice of the rows (phy.md 8.2).

#include "phy/ldpc/decoder.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "common/rt/guard.h"
#include "phy/ldpc/cpu/block_decoder.h"
#include "phy/ldpc/tables/base_graph.h"
#include "tests/common/rt_guard/require.h"
#include "tests/common/tsan_scaled.h"
#include "tests/phy/ldpc_decoder/decoder_test_util.h"
#include "tests/vectors/io/vector_file.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {
namespace {

using test::Bits;
using test::code_of;
using test::Decoded;
using test::kGraphSizes;
using test::SoftBuffer;
using test::SteppedDecoder;
using vectors::VectorFile;

constexpr uint8_t kLimit = 8;  // phy.md 4.1

Decoded run(LdpcDecoder& decoder, const LdpcSegmentation& code, const SoftBuffer& buffer,
            uint64_t rows, uint8_t limit = kLimit) {
  return test::decode(decoder, code, buffer, rows, limit);
}

// Whole bytes only: some codes of this test do not have K' of a TB, which is a multiple of 8.
std::vector<uint8_t> sent_bits(const LdpcSegmentation& code, const Bits& info) {
  return test::pack(test::slice(info, 0, code.out_bits / size_t{8} * 8));
}

// --- Reference vectors ---------------------------------------------------------------------------

// Noisy blocks that the sum-product decoder of tests/reference corrects, some of them only after 10
// iterations and close to the limit of the code.
TEST(LdpcDecoder, CorrectsTheBlocksOfTheReferenceDecoder) {
  const VectorFile file = VectorFile::open("decoders/ldpc_decode.vec");
  ASSERT_EQ(file.cases().size(), 11);
  SteppedDecoder decoder;
  for (const auto& c : file.cases()) {
    SCOPED_TRACE(c.name());
    const auto value = [&c](const char* name) { return static_cast<uint32_t>(c[name].integer()); };
    const Bits info = c["info"].unpack_bits();
    const CbCrc crc = value("crc_length") == 16       ? CbCrc::Crc16
                      : value("crc_poly") == 0x800063 ? CbCrc::Crc24B
                                                      : CbCrc::Crc24A;
    const LdpcSegmentation code =
        code_of(static_cast<uint8_t>(value("base_graph")), static_cast<uint16_t>(value("z")),
                static_cast<uint16_t>(value("filler")), crc, static_cast<uint16_t>(value("n_cb")));
    ASSERT_EQ(code.info_bits, info.size());
    const auto rv = c["rv"].array<uint8_t>();
    const auto e = c["e"].array<uint32_t>();
    const auto reference = c["iterations"].array<uint8_t>();
    for (size_t block = 0; block < reference.size(); ++block) {
      SoftBuffer buffer(code);
      for (size_t t = 0; t < rv.size(); ++t) {
        const auto received = c["received" + std::to_string(t)].array<int16_t>();
        std::vector<int8_t> llr(e[t]);
        for (size_t i = 0; i < llr.size(); ++i) {
          // From steps of 1/64 to kLlrScale = 4 steps per unit.
          const int step = (received[block * e[t] + i] + 8) >> 4;
          llr[i] = static_cast<int8_t>(std::clamp(step, -127, 127));
        }
        const LdpcRateMatching rm = rate_matching(code, rv[t], static_cast<uint8_t>(value("qm")));
        rate_dematch(rm, llr, t == 0, buffer.llr.data());
        buffer.rows |= transmitted_rows(rm, e[t]);
      }
      // Min-sum may take longer than sum-product.
      const Decoded result = run(*decoder, code, buffer, buffer.rows, 20);
      EXPECT_EQ(result.status, CbStatus::Ok) << "block " << block;
      EXPECT_EQ(result.bits, sent_bits(code, info)) << "block " << block;
      EXPECT_LE(result.iterations, reference[block] + 5) << "block " << block;
    }
  }
}

// Transport blocks and coded bits of Sionna, with noise added here: every code block of a TB.
TEST(LdpcDecoder, DecodesTransportBlocksOfSionna) {
  const VectorFile file = VectorFile::open("../phy/ldpc_encoder/sionna.vec");
  SteppedDecoder decoder;
  std::mt19937_64 random(5);
  std::normal_distribution<float> normal;
  size_t tbs = 0;
  for (const auto& c : file.cases()) {
    if (!c.name().starts_with("tb/")) {
      continue;
    }
    SCOPED_TRACE(c.name());
    ++tbs;
    const Bits tb = c["tb"].unpack_bits();
    const Bits g = c["g"].unpack_bits();
    const auto tb_bits = static_cast<uint32_t>(tb.size());
    const auto rate = static_cast<uint32_t>(c["rate_x10240"].integer());
    const auto qm = static_cast<uint8_t>(c["qm"].integer());
    const auto re_bits = qm * static_cast<uint32_t>(c["layers"].integer());
    const auto s = segment(select_base_graph(tb_bits, rate), tb_bits / 8, 0);
    ASSERT_TRUE(s.has_value());
    // The TB with its own CRC, as the code blocks of a TB of several join up to it.
    Bits sent = tb;
    const uint32_t parity = crc(tb_crc_type(tb_bits), test::pack(tb).data(), tb_bits);
    for (size_t i = crc_length(tb_crc_type(tb_bits)); i-- > 0;) {
      sent.push_back(static_cast<uint8_t>(parity >> i & 1));
    }
    ASSERT_EQ(sent.size(), size_t{s->n_blocks} * s->out_bits);

    const LdpcRateMatching rm = rate_matching(*s, 0, qm);
    // E_s/N_0 of one bit per axis: 3 dB above the capacity of a binary input is plenty here.
    const float deviation = rate > 6000 ? 0.4F : 0.6F;
    size_t at = 0;
    for (uint32_t r = 0; r < s->n_blocks; ++r) {
      const uint32_t e =
          rate_matched_bits(static_cast<uint32_t>(g.size()), re_bits, s->n_blocks, r);
      std::vector<int8_t> llr(e);
      for (size_t i = 0; i < e; ++i) {
        const float y = (g[at + i] != 0 ? -1.0F : 1.0F) + deviation * normal(random);
        const float value = 4 * 2 * y / (deviation * deviation);
        llr[i] = static_cast<int8_t>(std::lrint(std::clamp(value, -127.0F, 127.0F)));
      }
      at += e;
      SoftBuffer buffer(*s);
      rate_dematch(rm, llr, true, buffer.llr.data());
      const Decoded result = run(*decoder, *s, buffer, transmitted_rows(rm, e));
      EXPECT_EQ(result.status, CbStatus::Ok) << "code block " << r;
      EXPECT_EQ(result.bits, test::pack(test::slice(sent, size_t{r} * s->out_bits, s->out_bits)))
          << "code block " << r;
    }
  }
  EXPECT_EQ(tbs, 5);
}

// --- All codes without noise ---------------------------------------------------------------------

// Two base graphs, all lifting sizes, the HARQ buffers of one to four transmissions, with and
// without filler bits, whole and limited buffer.
TEST(LdpcDecoder, DecodesEveryCodeWithoutNoise) {
  constexpr std::array<uint8_t, 4> kRvs = {0, 2, 3, 1};
  SteppedDecoder decoder;
  std::mt19937_64 random(11);
  size_t blocks = 0;
  for (const uint8_t base_graph : {uint8_t{1}, uint8_t{2}}) {
    const test::GraphSize size = kGraphSizes[base_graph - 1];
    for (const uint16_t z : test::lifting_sizes()) {
      for (const bool filler : {false, true}) {
        for (const bool limited : {false, true}) {
          // At least 8 bits of information besides the CRC, all of them whole bytes.
          const size_t columns = size.info_columns * size_t{z};
          size_t info = columns / 8 * 8 - (filler ? std::min<size_t>(z / 2U + 8, z) / 8 * 8 : 0);
          const CbCrc crc = columns > 64 ? CbCrc::Crc24B : CbCrc::Crc16;
          info = std::max<size_t>(info, columns > 64 ? 32 : 24);
          if (info > columns || info <= size_t{2} * z) {
            continue;  // too small for a CRC
          }
          const auto n_cb = static_cast<uint16_t>(limited ? (size.info_columns + 9) * z + z / 2
                                                          : (size.columns - 2) * z);
          const LdpcSegmentation code =
              code_of(base_graph, z, static_cast<uint16_t>(columns - info), crc, n_cb);
          const Bits word = test::random_info(random, code);
          const LdpcCodedBits d = test::encoded(code, word);
          SoftBuffer buffer(code);
          // Enough for the information columns and four of parity in the first transmission.
          const uint32_t e = (size.info_columns + 2U) * z / 2 * 2;
          for (size_t t = 0; t < kRvs.size(); ++t) {
            test::receive(code, d, kRvs[t], 2, e, t == 0, test::noiseless, buffer);
            const Decoded result = run(*decoder, code, buffer, buffer.rows);
            ASSERT_EQ(result.status, CbStatus::Ok)
                << "base graph " << int{base_graph} << ", Z_c " << z << ", " << t + 1
                << " transmissions, n_cb " << n_cb << ", filler " << code.filler_bits;
            ASSERT_EQ(result.bits, sent_bits(code, word));
            ++blocks;
          }
        }
      }
    }
  }
  EXPECT_GT(blocks, 1500);
}

// --- Rows ----------------------------------------------------------------------------------------

// A row whose own parity bit was not received says nothing: with all rows the result is the same,
// down to the number of iterations.
TEST(LdpcDecoder, InactiveRowsChangeNothing) {
  constexpr std::array<uint8_t, 4> kRvs = {0, 2, 3, 1};
  SteppedDecoder decoder;
  std::mt19937_64 random(17);
  std::normal_distribution<float> normal;
  size_t fewer = 0;
  size_t failed = 0;
  size_t several = 0;
  for (const uint8_t base_graph : {uint8_t{1}, uint8_t{2}}) {
    const test::GraphSize size = kGraphSizes[base_graph - 1];
    const uint64_t all = (uint64_t{1} << size.rows) - 1;
    for (const uint16_t z : {uint16_t{384}, uint16_t{208}, uint16_t{60}, uint16_t{22}}) {
      const LdpcSegmentation code = code_of(base_graph, z, z, CbCrc::Crc16);
      const uint32_t e = (size.info_columns + 1U) * z / 2 * 2;
      for (size_t transmissions = 1; transmissions <= kRvs.size(); ++transmissions) {
        for (int block = 0; block < 12; ++block) {
          const Bits word = test::random_info(random, code);
          const LdpcCodedBits d = test::encoded(code, word);
          // Around the SNR where the blocks begin to arrive.
          const float deviation =
              0.42F + 0.1F * static_cast<float>(transmissions) + 0.02F * static_cast<float>(block);
          const auto awgn = [&](uint8_t bit) {
            const float y = (bit != 0 ? -1.0F : 1.0F) + deviation * normal(random);
            const float llr = 8 * y / (deviation * deviation);
            return static_cast<int8_t>(std::lrint(std::clamp(llr, -127.0F, 127.0F)));
          };
          SoftBuffer buffer(code);
          for (size_t t = 0; t < transmissions; ++t) {
            test::receive(code, d, kRvs[t], 2, e, t == 0, awgn, buffer);
          }
          const Decoded some = run(*decoder, code, buffer, buffer.rows);
          const Decoded every = run(*decoder, code, buffer, all);
          ASSERT_EQ(some.status, every.status);
          ASSERT_EQ(some.iterations, every.iterations);
          if (some.status == CbStatus::Ok) {
            ASSERT_EQ(some.bits, every.bits);
            ASSERT_EQ(some.bits, sent_bits(code, word));
          }
          fewer += buffer.rows != all ? 1 : 0;
          failed += some.status != CbStatus::Ok ? 1 : 0;
          several += some.status == CbStatus::Ok && some.iterations > 1 ? 1 : 0;
        }
      }
    }
  }
  std::printf("%zu blocks with inactive rows, %zu failed, %zu took several iterations\n", fewer,
              failed, several);
  EXPECT_GT(fewer, 250);
  EXPECT_GT(failed, 10);
  EXPECT_GT(several, 100);
}

// --- Blocks that are none ------------------------------------------------------------------------

// The code word of zeros is valid and so is its CRC, but nothing says that it was sent.
TEST(LdpcDecoder, RefusesABlockOfWhichNothingWasReceived) {
  SteppedDecoder decoder;
  for (const uint16_t z : {uint16_t{384}, uint16_t{36}}) {
    const LdpcSegmentation code = code_of(1, z, 0, CbCrc::Crc24B);
    SoftBuffer buffer(code);
    const Decoded nothing = run(*decoder, code, buffer, kCoreRows);
    EXPECT_EQ(nothing.status, CbStatus::CrcFail);
    EXPECT_EQ(nothing.iterations, kLimit);
    // Received zeros are a block like any other.
    std::fill(buffer.llr.begin(), buffer.llr.end(), test::kStrong);
    const Decoded zeros = run(*decoder, code, buffer, (uint64_t{1} << 46) - 1);
    EXPECT_EQ(zeros.status, CbStatus::Ok);
    EXPECT_EQ(zeros.bits, std::vector<uint8_t>(code.out_bits / 8U));
  }
}

// The same if only the 40 bits in the last column of the information are missing, which filler bits
// complete. Rows 6 and 4 give back the two columns that are never sent. No active row says anything
// of the last column: the core rows have parity columns that were not received either.
TEST(LdpcDecoder, RefusesABlockWithoutItsLastBits) {
  constexpr uint16_t kZ = 64;
  constexpr size_t kLastColumn = 21;
  const BaseGraph& graph = kBaseGraphs[0];
  for (const size_t row : {size_t{4}, size_t{6}}) {
    ASSERT_EQ(std::count(graph.column + graph.row_begin[row],
                         graph.column + graph.row_begin[row + 1], kLastColumn),
              0);
  }
  SteppedDecoder decoder;
  const LdpcSegmentation code = code_of(1, kZ, 24, CbCrc::Crc24B);
  SoftBuffer buffer(code);
  const auto receive_column = [&](size_t column) {
    std::fill_n(buffer.llr.begin() + static_cast<ptrdiff_t>((column - 2) * kZ), kZ, test::kStrong);
  };
  for (size_t column = 2; column < kLastColumn; ++column) {
    receive_column(column);
  }
  receive_column(22 + 4);
  receive_column(22 + 6);
  const uint64_t rows = kCoreRows | uint64_t{1} << 4 | uint64_t{1} << 6;
  EXPECT_EQ(run(*decoder, code, buffer, rows).status, CbStatus::CrcFail);
  receive_column(kLastColumn);
  EXPECT_EQ(run(*decoder, code, buffer, rows).status, CbStatus::Ok);
}

// One transmission of redundancy version 1 or 2 at a high rate, because the first one was lost: it
// brings parity bits, and of most information bits nothing is known. Taken as zeros they may have a
// valid CRC, so Ok must say more than that. The first transmission then completes the block.
TEST(LdpcDecoder, ParityBitsAloneAreNoBlockOfZeros) {
  SteppedDecoder decoder;
  std::mt19937_64 random(29);
  struct Tb {
    uint8_t base_graph;
    uint32_t bytes;
    uint32_t n_blocks;
    CbCrc crc;
  };
  for (const Tb& tb :
       {Tb{1, 400, 1, CbCrc::Crc16}, Tb{1, 1000, 1, CbCrc::Crc24A}, Tb{1, 3099, 3, CbCrc::Crc24B},
        Tb{1, 13997, 14, CbCrc::Crc24B}, Tb{2, 14, 1, CbCrc::Crc16}, Tb{2, 100, 1, CbCrc::Crc16},
        Tb{2, 477, 1, CbCrc::Crc16}, Tb{2, 479, 2, CbCrc::Crc24B}, Tb{2, 1200, 3, CbCrc::Crc24B}}) {
    const auto code = segment(tb.base_graph, tb.bytes, 0);
    ASSERT_TRUE(code.has_value());
    ASSERT_EQ(code->n_blocks, tb.n_blocks);
    ASSERT_EQ(code->crc, tb.crc);
    for (const uint8_t rv : {uint8_t{1}, uint8_t{2}}) {
      for (const uint32_t tenths : {11U, 15U}) {  // coded bits per information bit
        SCOPED_TRACE("base graph " + std::to_string(tb.base_graph) + ", " +
                     std::to_string(tb.bytes) + " bytes, RV " + std::to_string(rv) + ", rate " +
                     std::to_string(100 / tenths) + " %");
        const uint32_t e = code->info_bits * tenths / 20 * 2;
        for (uint32_t block = 0; block < tb.n_blocks; ++block) {
          const Bits word = test::random_info(random, *code);
          const LdpcCodedBits d = test::encoded(*code, word);
          SoftBuffer buffer(*code);
          test::receive(*code, d, rv, 2, e, true, test::noiseless, buffer);
          const Decoded alone = run(*decoder, *code, buffer, buffer.rows);
          // 1.5 coded bits per information bit may be enough.
          ASSERT_TRUE(alone.status == CbStatus::CrcFail ||
                      (tenths == 15 && alone.bits == sent_bits(*code, word)));
          test::receive(*code, d, 0, 2, e, false, test::noiseless, buffer);
          const Decoded both = run(*decoder, *code, buffer, buffer.rows);
          ASSERT_EQ(both.status, CbStatus::Ok);
          ASSERT_EQ(both.bits, sent_bits(*code, word));
        }
      }
    }
  }
}

// What the rule costs an ordinary block: next to nothing. The first iteration after which all bits
// are right is the last one, except if a bit of which nothing is known yet is right by chance.
TEST(LdpcDecoder, OrdinaryBlocksEndWithTheirLastWrongBit) {
  struct Case {
    LdpcSegmentation code;
    uint32_t e;
    float deviation;  // near one lost block in 100
  };
  std::mt19937_64 random(31);
  std::normal_distribution<float> normal;
  const auto decoder = std::make_unique<detail::BlockDecoder>();
  int blocks = 0;
  int iterations = 0;
  int later = 0;
  int lost = 0;
  for (const Case& c : {Case{code_of(1, 384, 0, CbCrc::Crc24B), 9088, 0.43F},
                        Case{code_of(1, 208, 200, CbCrc::Crc24B), 14688, 1.12F},
                        Case{code_of(2, 104, 40, CbCrc::Crc16), 2200, 0.86F},
                        Case{code_of(2, 20, 88, CbCrc::Crc16), 528, 1.20F}}) {
    for (int block = 0; block < tsan_scaled(300); ++block) {
      const Bits word = test::random_info(random, c.code);
      SoftBuffer buffer(c.code);
      test::receive(
          c.code, test::encoded(c.code, word), 0, 2, c.e, true,
          [&](uint8_t bit) {
            const float y = (bit != 0 ? -1.0F : 1.0F) + c.deviation * normal(random);
            const float llr = 8 * y / (c.deviation * c.deviation);
            return static_cast<int8_t>(std::lrint(std::clamp(llr, -127.0F, 127.0F)));
          },
          buffer);
      LdpcJob job{};
      test::describe(c.code, buffer.rows, job);
      decoder->start(job, buffer.llr.data());
      int right = 0;  // iterations until all bits are, 0: never
      int ended = 0;
      for (int i = 1; i <= kLimit && ended == 0; ++i) {
        decoder->iterate();
        ended = decoder->crc_holds() ? i : 0;
        bool all = right == 0;
        for (size_t bit = 0; bit < word.size() && all; ++bit) {
          all = (decoder->posterior(bit) < 0) == (word[bit] != 0);
        }
        right = all ? i : right;
      }
      ASSERT_TRUE(ended == 0 || (right != 0 && right <= ended));
      ++blocks;
      iterations += right;
      later += ended != 0 ? ended - right : 0;
      lost += right != 0 && ended == 0 ? 1 : 0;
    }
  }
  std::printf("%d blocks, %d iterations, %d more until no bit is unknown, %d blocks lost by it\n",
              blocks, iterations, later, lost);
  EXPECT_GT(iterations, 3 * blocks);
  EXPECT_LE(later, blocks / 20);
  EXPECT_LE(lost, 1);
}

TEST(LdpcDecoder, ReportsNoiseAsAnError) {
  SteppedDecoder decoder;
  std::mt19937_64 random(23);
  const LdpcSegmentation code = code_of(1, 384, 0, CbCrc::Crc24B);
  for (int block = 0; block < 20; ++block) {
    SoftBuffer buffer(code);
    std::generate(buffer.llr.begin(), buffer.llr.end(),
                  [&] { return static_cast<int8_t>(static_cast<int>(random() % 41) - 20); });
    const Decoded result = run(*decoder, code, buffer, (uint64_t{1} << 46) - 1);
    EXPECT_EQ(result.status, CbStatus::CrcFail);
    EXPECT_EQ(result.iterations, kLimit);
  }
}

}  // namespace
}  // namespace gstack::phy
