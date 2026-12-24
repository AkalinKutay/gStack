// Reads every decoder vector as a consumer does and checks the relations the file descriptions
// promise. The decoders themselves are tested in tests/reference/decoders/test_decoders.py.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "tests/vectors/io/vector_file.h"

namespace gstack::vectors {
namespace {

// Remainder of TS 38.212 5.1 over the bits with their CRC: zero for a valid block.
uint32_t crc_remainder(std::span<const uint8_t> bits, uint32_t poly, uint32_t length) {
  uint32_t value = 0;
  for (const uint8_t bit : bits) {
    const uint32_t feedback = ((value >> (length - 1)) ^ bit) & 1;
    value = (value << 1) & ((1U << length) - 1);
    value ^= feedback != 0 ? poly : 0;
  }
  return value;
}

// TS 38.212 Table 5.4.2.1-2.
size_t start_position(int64_t graph, size_t z, size_t n_cb, size_t rv) {
  constexpr size_t kFactors[2][4] = {{0, 17, 33, 56}, {0, 13, 25, 43}};
  const size_t columns = graph == 1 ? 66 : 50;
  return kFactors[graph == 1 ? 0 : 1][rv] * n_cb / (columns * z) * z;
}

// Builds the circular buffer as the file description says; its signs must fit the sent bits.
TEST(DecoderVectors, LdpcBuffersHoldTheSentBits) {
  const VectorFile file = VectorFile::open("decoders/ldpc_decode.vec");
  EXPECT_EQ(file.cases().size(), 11U);
  for (const Case& c : file.cases()) {
    SCOPED_TRACE(c.name());
    const std::vector<uint8_t> info = c["info"].unpack_bits();
    EXPECT_EQ(crc_remainder(info, static_cast<uint32_t>(c["crc_poly"].integer()),
                            static_cast<uint32_t>(c["crc_length"].integer())),
              0U);

    const auto n_cb = static_cast<size_t>(c["n_cb"].integer());
    const auto null_begin = static_cast<size_t>(c["null_begin"].integer());
    const auto null_end = static_cast<size_t>(c["null_end"].integer());
    const auto qm = static_cast<size_t>(c["qm"].integer());
    const auto z = static_cast<size_t>(c["z"].integer());
    const std::span<const uint8_t> rv = c["rv"].array<uint8_t>();
    const size_t blocks = c["iterations"].size();

    std::vector<int32_t> buffer(blocks * n_cb, 0);
    for (size_t i = 0; i < rv.size(); ++i) {
      const std::span<const int16_t> received = c["received" + std::to_string(i)].array<int16_t>();
      const size_t e = c["e"].array<uint32_t>()[i];
      ASSERT_EQ(received.size(), blocks * e);
      size_t position = start_position(c["base_graph"].integer(), z, n_cb, rv[i]);
      for (size_t j = 0; j < e; ++j, position = (position + 1) % n_cb) {
        while (position >= null_begin && position < null_end) {
          position = (position + 1) % n_cb;
        }
        const size_t sent = j / (e / qm) + j % (e / qm) * qm;  // 5.4.2.2
        for (size_t block = 0; block < blocks; ++block) {
          buffer[block * n_cb + position] += received[block * e + sent];
        }
      }
    }

    // Every systematic bit was received at least once at the first SNR, so the share of wrong signs
    // is at most Q(1/sigma) of a single observation, up to five standard deviations.
    const double wrong =
        0.5 * std::erfc(std::sqrt(std::pow(10.0, c["snr_db"].array<double>()[0] / 10) / 2));
    const size_t systematic = std::min(null_begin, n_cb);
    const auto count = static_cast<double>(systematic);
    for (size_t block = 0; block < blocks; ++block) {
      size_t agree = 0;
      for (size_t j = 0; j < systematic; ++j) {
        agree += (buffer[block * n_cb + j] < 0) == (info[j + 2 * z] != 0) ? 1U : 0U;
      }
      EXPECT_GE(static_cast<double>(agree),
                count * (1 - wrong) - 5 * std::sqrt(count * wrong * (1 - wrong)))
          << "block " << block;
    }
  }
}

TEST(DecoderVectors, LdpcErrorRatesFall) {
  const VectorFile file = VectorFile::open("decoders/ldpc_bler.vec");
  EXPECT_EQ(file.cases().size(), 6U);
  for (const Case& c : file.cases()) {
    SCOPED_TRACE(c.name());
    const std::span<const double> snr = c["snr_db"].array<double>();
    const std::span<const uint32_t> blocks = c["blocks"].array<uint32_t>();
    const std::span<const uint32_t> errors = c["errors"].array<uint32_t>();
    const size_t iterations = c["errors"].shape()[1];
    ASSERT_EQ(iterations, 50U);
    EXPECT_TRUE(std::ranges::is_sorted(snr));
    for (size_t i = 0; i < snr.size(); ++i) {
      const std::span<const uint32_t> row = errors.subspan(i * iterations, iterations);
      EXPECT_TRUE(std::ranges::is_sorted(row, std::ranges::greater{}));
      EXPECT_LE(row.front(), blocks[i]);
    }
  }
}

TEST(DecoderVectors, PolarBlocksAgreeWithTheirMarks) {
  const VectorFile file = VectorFile::open("decoders/polar_sc.vec");
  for (const Case& c : file.cases()) {
    SCOPED_TRACE(c.name());
    const std::vector<uint8_t> sent = c["c"].unpack_bits();
    const std::vector<uint8_t> decoded = c["decoded"].unpack_bits();
    const std::vector<uint8_t> known_zero = c["known_zero"].unpack_bits();
    const std::span<const uint8_t> ok = c["ok"].array<uint8_t>();
    const std::span<const int16_t> llr = c["llr"].array<int16_t>();
    const std::span<const int16_t> received = c["received"].array<int16_t>();
    const size_t length = known_zero.size();
    const size_t e = c["received"].shape()[1];
    ASSERT_EQ(llr.size(), ok.size() * length);
    ASSERT_EQ(decoded.size(), ok.size() * sent.size());
    for (size_t block = 0; block < ok.size(); ++block) {
      const auto first = decoded.begin() + static_cast<std::ptrdiff_t>(block * sent.size());
      EXPECT_EQ(std::equal(sent.begin(), sent.end(), first), ok[block] != 0) << "block " << block;
      int64_t in = 0;
      int64_t out = 0;
      for (const int16_t value : received.subspan(block * e, e)) {
        in += value;
      }
      for (size_t i = 0; i < length; ++i) {
        const int16_t value = llr[block * length + i];
        out += value;
        if (known_zero[i] != 0) {
          EXPECT_EQ(value, 0);
        }
      }
      EXPECT_EQ(in, out) << "block " << block;  // rate matching only moves and adds LLRs
    }
  }
}

TEST(DecoderVectors, PolarErrorRatesFall) {
  const VectorFile file = VectorFile::open("decoders/polar_bler.vec");
  EXPECT_EQ(file.cases().size(), 6U);
  for (const Case& c : file.cases()) {
    SCOPED_TRACE(c.name());
    const std::span<const uint32_t> blocks = c["blocks"].array<uint32_t>();
    const std::span<const uint32_t> errors = c["errors"].array<uint32_t>();
    for (size_t i = 0; i + 1 < blocks.size(); ++i) {
      EXPECT_GT(static_cast<double>(errors[i]) / blocks[i],
                static_cast<double>(errors[i + 1]) / blocks[i + 1]);
    }
  }
}

}  // namespace
}  // namespace gstack::vectors
