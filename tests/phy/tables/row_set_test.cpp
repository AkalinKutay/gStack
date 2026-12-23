// received_rows() against a walk through the circular buffer that marks every single bit.

#include "phy/ldpc/row_set.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "common/rt/guard.h"
#include "tests/common/rt_guard/require.h"
#include "tests/vectors/io/vector_file.h"

// For the whole program, that is all files of this directory.
GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {
namespace {

// BG1, Z_c = 384: row r >= 4 has the buffer positions (20 + r) * 384 to (21 + r) * 384 - 1.
static_assert(received_rows(1, 384, 25344, 0, 24 * 384) == 0xF);
static_assert(received_rows(1, 384, 25344, 0, 24 * 384 + 1) == 0x1F);
static_assert(received_rows(1, 384, 25344, 25343, 1) == (0xF | uint64_t{1} << 45));
static_assert(received_rows(1, 384, 25344, 25343, 2) == (0xF | uint64_t{1} << 45));  // to 0
static_assert(received_rows(1, 384, 25344, 25 * 384 - 1, 1) == (0xF | 1 << 4));
static_assert(received_rows(1, 384, 25344, 25 * 384, 1) == (0xF | 1 << 5));
static_assert(received_rows(1, 384, 25344, 25 * 384 + 5, 0) == 0xF);
static_assert(received_rows(1, 384, 25344, 9000, 25344) == (uint64_t{1} << 46) - 1);
// LBRM: N_cb = 14189 ends within the column of row 16, 14189 = 36 * 384 + 365.
static_assert(received_rows(1, 384, 14189, 3456, 14189) == (1 << 17) - 1);
static_assert(received_rows(2, 2, 100, 0, 100) == (uint64_t{1} << 42) - 1);
static_assert(received_rows(2, 2, 100, 24, 1) == (0xF | 1 << 4));

static_assert(count_rows(1, 0xF).rows == 4 && count_rows(1, 0xF).edges == 76);
static_assert(count_rows(2, 0xF).rows == 4 && count_rows(2, 0xF).edges == 36);
static_assert(count_rows(1, (uint64_t{1} << 46) - 1).edges == 316);
static_assert(count_rows(2, (uint64_t{1} << 42) - 1).edges == 197);
static_assert(count_rows(1, 0).rows == 0 && count_rows(1, 0).edges == 0);

struct Code {
  uint8_t base_graph;
  uint16_t z;
  uint32_t n_cb;
  uint32_t null_begin, null_end;  // filler positions in the buffer

  uint32_t info_columns() const { return base_graph == 1 ? 22 : 10; }
  uint32_t rows() const { return base_graph == 1 ? 46 : 42; }
};

// Marks the bits of one transmission as TS 38.212 V17.13.0 5.4.2.1 selects them. Returns the number
// of positions it ran through.
uint32_t mark(const Code& code, uint32_t k0, uint32_t e, std::vector<uint8_t>& received) {
  uint32_t j = 0;
  for (uint32_t k = 0; k < e; ++j) {
    const uint32_t position = (k0 + j) % code.n_cb;
    if (position < code.null_begin || position >= code.null_end) {
      received[position] = 1;
      ++k;
    }
  }
  return j;
}

uint64_t rows_with_a_marked_bit(const Code& code, const std::vector<uint8_t>& received) {
  uint64_t rows = 0xF;
  for (uint32_t position = 0; position < code.n_cb; ++position) {
    const uint32_t column = position / code.z + 2;
    if (received[position] != 0 && column >= code.info_columns() + 4) {
      rows |= uint64_t{1} << (column - code.info_columns());
    }
  }
  return rows;
}

// Table 5.4.2.1-2.
uint32_t start_position(const Code& code, int rv) {
  constexpr uint32_t kNumerator[2][4] = {{0, 17, 33, 56}, {0, 13, 25, 43}};
  const uint32_t n = (code.base_graph == 1 ? 66U : 50U) * code.z;
  return kNumerator[code.base_graph - 1][rv] * code.n_cb / n * code.z;
}

// TS 38.214 V17.16.0 Table 5.1.3.1-2: Q_m, R * 1024.
struct Mcs {
  uint32_t qm;
  double rate_x1024;
};
constexpr Mcs kMcs[28] = {{2, 120}, {2, 193}, {2, 308}, {2, 449}, {2, 602}, {4, 378},   {4, 434},
                          {4, 490}, {4, 553}, {4, 616}, {4, 658}, {6, 466}, {6, 517},   {6, 567},
                          {6, 616}, {6, 666}, {6, 719}, {6, 772}, {6, 822}, {6, 873},   {8, 682.5},
                          {8, 711}, {8, 754}, {8, 797}, {8, 841}, {8, 885}, {8, 916.5}, {8, 948}};

// TS 38.214 V17.16.0 5.1.3.2. Below 3824 bits without the last step, the choice of the next size in
// Table 5.1.3.2-1: the size only has to be a realistic one here.
uint32_t transport_block_size(uint32_t n_re, const Mcs& mcs) {
  const double rate = mcs.rate_x1024 / 1024;
  const double n_info = n_re * rate * mcs.qm;
  if (n_info <= 3824) {
    const double step = std::exp2(std::max(3.0, std::floor(std::log2(n_info)) - 6));
    return static_cast<uint32_t>(std::max(24.0, step * std::floor(n_info / step)));
  }
  const double step = std::exp2(std::floor(std::log2(n_info - 24)) - 5);
  const double quantized = std::max(3840.0, step * std::floor((n_info - 24) / step + 0.5));
  double blocks = 1;
  if (rate <= 0.25) {
    blocks = std::ceil((quantized + 24) / 3816);
  } else if (quantized > 8424) {
    blocks = std::ceil((quantized + 24) / 8424);
  }
  return static_cast<uint32_t>(8 * blocks * std::ceil((quantized + 24) / (8 * blocks)) - 24);
}

struct Block {
  Code code;
  uint32_t e;  // the largest E_r of the transport block
};

// Segmentation, TS 38.212 V17.13.0 5.2.2 and 5.4.2.1. tbs_lbrm = 0: the whole buffer.
Block make_block(uint8_t base_graph, uint32_t n_re, const Mcs& mcs, uint32_t tbs_lbrm) {
  const uint32_t a = transport_block_size(n_re, mcs);
  const uint32_t b = a + (a > 3824 ? 24 : 16);
  const uint32_t largest = base_graph == 1 ? 8448 : 3840;
  const uint32_t blocks = b <= largest ? 1 : (b + largest - 24 - 1) / (largest - 24);
  const uint32_t k_prime = (b + (blocks > 1 ? blocks * 24 : 0) + blocks - 1) / blocks;
  uint32_t k_b = 22;
  if (base_graph == 2) {
    k_b = b > 640 ? 10 : b > 560 ? 9 : b > 192 ? 8 : 6;
  }
  uint16_t z = kMaxLiftingSize;
  for (const auto& set : ts38212::kLiftingSets) {
    for (const uint16_t candidate : set) {
      if (k_b * candidate >= k_prime) {
        z = std::min(z, candidate);
      }
    }
  }
  const uint32_t n = (base_graph == 1 ? 66U : 50U) * z;
  const uint32_t n_cb = tbs_lbrm == 0 ? n : std::min(n, tbs_lbrm * 3 / (2 * blocks));
  const Code code{base_graph, z, n_cb, k_prime - 2 * z, (base_graph == 1 ? 20U : 8U) * z};
  return {code, (n_re + blocks - 1) / blocks * mcs.qm};
}

constexpr uint32_t kRePerPrb = 144;  // 14 symbols, 2 of them DMRS
constexpr int kRvOrder[4] = {0, 2, 3, 1};

TEST(RowSet, EqualsBitwiseCountForEveryMcsAndRv) {
  int cases = 0;
  for (const uint8_t base_graph : {uint8_t{1}, uint8_t{2}}) {
    for (const Mcs& mcs : kMcs) {
      for (const uint32_t prbs : {1U, 6U, 25U, 51U, 106U}) {
        for (const uint32_t tbs_lbrm : {0U, 122976U}) {  // 106 PRB, one layer, 256QAM: phy.md 4.1
          const auto [code, e] = make_block(base_graph, prbs * kRePerPrb, mcs, tbs_lbrm);
          std::vector<uint8_t> all(code.n_cb);
          uint64_t combined = 0;
          for (const int rv : kRvOrder) {
            const uint32_t k0 = start_position(code, rv);
            std::vector<uint8_t> received(code.n_cb);
            const uint32_t span = mark(code, k0, e, received);
            static_cast<void>(mark(code, k0, e, all));
            uint64_t rows = 0;
            {
              const rt::RtScope scope;
              rows = received_rows(code.base_graph, code.z, code.n_cb, k0, span);
            }
            combined |= rows;
            ASSERT_EQ(rows, rows_with_a_marked_bit(code, received))
                << "BG" << int{base_graph} << " Z " << code.z << " N_cb " << code.n_cb << " E " << e
                << " rv " << rv;
            ASSERT_EQ(combined, rows_with_a_marked_bit(code, all));
            ++cases;
          }
        }
      }
    }
  }
  EXPECT_EQ(cases, 2 * 28 * 5 * 2 * 4);
}

// The table for MCS 27 in phy.md 4.1.
TEST(RowSet, CombinedTransmissionsOfMcs27) {
  struct Expected {
    uint32_t prbs;
    RowCount count[4];
  };
  constexpr Expected kExpected[2] = {{106, {{4, 76}, {27, 202}, {37, 248}, {46, 316}}},
                                     {51, {{4, 76}, {26, 197}, {36, 243}, {45, 311}}}};
  for (const auto& [prbs, count] : kExpected) {
    const auto [code, e] = make_block(1, prbs * kRePerPrb, kMcs[27], 0);
    ASSERT_EQ(code.z, 384);
    uint64_t rows = 0;
    for (size_t i = 0; i < 4; ++i) {
      std::vector<uint8_t> received(code.n_cb);
      const uint32_t k0 = start_position(code, kRvOrder[i]);
      rows |= received_rows(1, code.z, code.n_cb, k0, mark(code, k0, e, received));
      RowCount counted{};
      {
        const rt::RtScope scope;
        counted = count_rows(1, rows);
      }
      EXPECT_EQ(counted.rows, count[i].rows) << prbs << " PRB, transmission " << i + 1;
      EXPECT_EQ(counted.edges, count[i].edges) << prbs << " PRB";
    }
  }
}

// hits: how often the reference rate matcher sent each position of the buffer.
TEST(RowSet, EqualsReferenceRateMatcher) {
  const auto file = vectors::VectorFile::open("coding/ldpc_rate_match.vec");
  ASSERT_EQ(file.cases().size(), 48);
  for (const auto& c : file.cases()) {
    const auto value = [&c](const char* name) { return static_cast<uint32_t>(c[name].integer()); };
    const Code code{static_cast<uint8_t>(value("base_graph")), static_cast<uint16_t>(value("z")),
                    value("n_cb"), value("null_begin"), value("null_end")};
    const auto hits = c["hits"].array<uint8_t>();
    ASSERT_EQ(hits.size(), code.n_cb);
    std::vector<uint8_t> received(code.n_cb);
    const uint32_t span = mark(code, value("k0"), static_cast<uint32_t>(c["f"].size()), received);
    EXPECT_EQ(received_rows(code.base_graph, code.z, code.n_cb, value("k0"), span),
              rows_with_a_marked_bit(code, {hits.begin(), hits.end()}))
        << c.name();
  }
}

TEST(RowSet, CountsTheEntriesOfEveryRow) {
  std::vector<uint32_t> entries[2] = {std::vector<uint32_t>(46), std::vector<uint32_t>(42)};
  for (const auto& entry : ts38212::kBaseGraph1) {
    ++entries[0][entry[0]];
  }
  for (const auto& entry : ts38212::kBaseGraph2) {
    ++entries[1][entry[0]];
  }
  for (uint8_t base_graph : {uint8_t{1}, uint8_t{2}}) {
    const std::vector<uint32_t>& expected = entries[base_graph - 1];
    uint64_t rows = 0;
    uint32_t sum = 0;
    for (size_t row = 0; row < expected.size(); ++row) {
      EXPECT_EQ(count_rows(base_graph, uint64_t{1} << row).edges, expected[row]) << row;
      rows |= uint64_t{1} << row;
      sum += expected[row];
      EXPECT_EQ(count_rows(base_graph, rows).rows, row + 1);
      EXPECT_EQ(count_rows(base_graph, rows).edges, sum);
    }
  }
}

}  // namespace
}  // namespace gstack::phy
