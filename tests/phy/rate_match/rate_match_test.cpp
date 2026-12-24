// rate_match() and rate_dematch() on every path this CPU runs: against the vectors of
// tests/reference, the transport blocks of Sionna and a walk through the circular buffer bit by bit
// as TS 38.212 V17.13.0 5.4.2 writes it down.

#include "phy/ldpc/rate_match.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "common/rt/guard.h"
#include "phy/common/limits.h"
#include "phy/crc/crc.h"
#include "phy/ldpc/encoder.h"
#include "phy/ldpc/rate_match_kernels.h"
#include "phy/ldpc/row_set.h"
#include "tests/common/rt_guard/require.h"
#include "tests/phy/ldpc_encoder/ldpc_test_util.h"
#include "tests/vectors/io/vector_file.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {

namespace detail {
void PrintTo(const RateMatchKernels* kernels, std::ostream* out) { *out << kernels->name; }
}  // namespace detail

namespace {

using detail::RateMatchKernels;
using test::Bits;
using vectors::VectorFile;

constexpr uint8_t kModulationOrders[] = {2, 4, 6, 8};

// The circular buffer as the standard describes it.
struct Buffer {
  uint32_t n_cb, null_begin, null_end, k0;
};

// The position in the buffer of every bit of f: selection, then interleaving.
std::vector<uint32_t> positions(const Buffer& buffer, size_t e, size_t qm) {
  std::vector<uint32_t> selected;
  for (uint32_t j = 0; selected.size() < e; ++j) {
    const uint32_t position = (buffer.k0 + j) % buffer.n_cb;
    if (position < buffer.null_begin || position >= buffer.null_end) {
      selected.push_back(position);
    }
  }
  std::vector<uint32_t> interleaved(e);
  for (size_t j = 0; j < e / qm; ++j) {
    for (size_t i = 0; i < qm; ++i) {
      interleaved[i + j * qm] = selected[i * (e / qm) + j];
    }
  }
  return interleaved;
}

// Table 5.4.2.1-2.
uint32_t start_position(uint8_t base_graph, uint32_t z, uint32_t n_cb, size_t rv) {
  constexpr uint32_t kNumerators[2][4] = {{0, 17, 33, 56}, {0, 13, 25, 43}};
  return kNumerators[base_graph - 1][rv] * n_cb / ((base_graph == 1 ? 66 : 50) * z) * z;
}

LdpcSegmentation make_code(uint8_t base_graph, uint32_t z, uint32_t n_cb, uint32_t filler) {
  LdpcSegmentation s{};
  s.base_graph = base_graph;
  s.n_blocks = 1;
  s.lifting_size = static_cast<uint16_t>(z);
  s.n_cb = static_cast<uint16_t>(n_cb);
  s.info_bits = static_cast<uint16_t>((base_graph == 1 ? 22 : 10) * z - filler);
  s.filler_bits = static_cast<uint16_t>(filler);
  return s;
}

class RateMatchPath : public testing::TestWithParam<const RateMatchKernels*> {
 protected:
  // f on its own, and once more behind and in front of other bits of g, which must survive.
  Bits match(const LdpcRateMatching& rm, const LdpcCodedBits& d, size_t e) const {
    Bits f;
    for (size_t at = 0; at < 8; ++at) {
      // Exactly the bytes that get a bit, so that ASan sees every write beyond them.
      std::vector<uint8_t> g((at + e + 7) / 8, 0xA5);
      {
        const rt::RtScope scope;
        detail::rate_match(*GetParam(), rm, d, e, g.data(), at);
      }
      Bits got(8 * g.size());
      for (size_t i = 0; i < got.size(); ++i) {
        got[i] = static_cast<uint8_t>(g[i / 8] >> (7 - i % 8) & 1);
      }
      for (size_t i = 0; i < at; ++i) {
        EXPECT_EQ(got[i], 0xA5 >> (7 - i) & 1) << "bit " << i << " before f";
      }
      for (size_t i = at + e; i < got.size(); ++i) {
        EXPECT_EQ(got[i], 0) << "bit " << i - at - e << " behind f";
      }
      const Bits part = test::slice(got, at, e);
      if (at == 0) {
        f = part;
      } else {
        EXPECT_EQ(part, f) << "at " << at;
      }
    }
    return f;
  }

  std::vector<int8_t> dematch(const LdpcRateMatching& rm, const std::vector<int8_t>& f,
                              bool new_data, std::vector<int8_t> llr) const {
    const rt::RtScope scope;
    detail::rate_dematch(*GetParam(), rm, f, new_data, llr.data());
    return llr;
  }
};
constexpr const auto path_name = [](const auto& info) { return std::string(info.param->name); };
INSTANTIATE_TEST_SUITE_P(Phy, RateMatchPath,
                         testing::ValuesIn(detail::runnable_rate_match_kernels()), path_name);

struct ReferenceCase {
  explicit ReferenceCase(const vectors::Case& c)
      : qm(static_cast<uint8_t>(c["qm"].integer())),
        rm(rate_matching(
            make_code(static_cast<uint8_t>(c["base_graph"].integer()),
                      static_cast<uint32_t>(c["z"].integer()),
                      static_cast<uint32_t>(c["n_cb"].integer()),
                      static_cast<uint32_t>(c["null_end"].integer() - c["null_begin"].integer())),
            static_cast<uint8_t>(c["rv"].integer()), qm)),
        d(c["d"].unpack_bits()),
        f(c["f"].unpack_bits()),
        hits(c["hits"].array<uint8_t>()) {
    EXPECT_EQ(rm.k0, c["k0"].integer());
    EXPECT_EQ(rm.filler_begin, c["null_begin"].integer());
    EXPECT_EQ(rm.filler_end, c["null_end"].integer());
  }

  // LLRs of the bits f, `size` each.
  std::vector<int8_t> llrs(int size) const {
    std::vector<int8_t> values(f.size());
    std::transform(f.begin(), f.end(), values.begin(),
                   [size](uint8_t bit) { return static_cast<int8_t>(bit != 0 ? -size : size); });
    return values;
  }

  uint8_t qm;
  LdpcRateMatching rm;
  Bits d, f;
  std::span<const uint8_t> hits;
};

TEST_P(RateMatchPath, ReferenceVectors) {
  const VectorFile file = VectorFile::open("coding/ldpc_rate_match.vec");
  ASSERT_EQ(file.cases().size(), 48);
  for (const auto& c : file.cases()) {
    SCOPED_TRACE(c.name());
    const ReferenceCase reference(c);
    LdpcCodedBits d{};
    test::to_words(reference.d, d.words);
    EXPECT_EQ(match(reference.rm, d, reference.f.size()), reference.f);
  }
}

// Every position gets the sum of the LLRs that carry it: one transmission after what random LLRs
// left behind, and all four redundancy versions of a code block after one another.
TEST_P(RateMatchPath, DematchingUndoesTheReferenceVectors) {
  const VectorFile file = VectorFile::open("coding/ldpc_rate_match.vec");
  std::mt19937_64 random(1);
  std::vector<int32_t> sums;
  std::vector<int8_t> combined;
  size_t repeated = 0;
  for (const auto& c : file.cases()) {
    SCOPED_TRACE(c.name());
    const ReferenceCase reference(c);
    std::vector<int8_t> old(reference.rm.n_cb);
    std::generate(old.begin(), old.end(), [&] { return static_cast<int8_t>(random()); });
    for (const int size : {1, 7, 90}) {
      const std::vector<int8_t> llr = dematch(reference.rm, reference.llrs(size), true, old);
      for (size_t i = 0; i < llr.size(); ++i) {
        const int sign = reference.d[i] != 0 ? -1 : 1;
        ASSERT_EQ(llr[i], std::clamp(sign * size * reference.hits[i], -128, 127)) << i;
      }
    }
    repeated +=
        *std::max_element(reference.hits.begin(), reference.hits.end()) > 1 ? size_t{1} : size_t{0};

    const bool first = c["rv"].integer() == 0;
    if (first) {
      sums.assign(reference.rm.n_cb, 0);
      combined = old;
    }
    ASSERT_EQ(sums.size(), reference.rm.n_cb);
    combined = dematch(reference.rm, reference.llrs(9), first, combined);
    for (size_t i = 0; i < sums.size(); ++i) {
      sums[i] += (reference.d[i] != 0 ? -9 : 9) * reference.hits[i];
      ASSERT_EQ(combined[i], std::clamp(sums[i], -128, 127)) << i;
    }
  }
  EXPECT_GT(repeated, 8);
}

// All base graphs, lifting sizes, redundancy versions and modulation orders, with and without
// filler bits and a limited buffer, from a single column to a buffer that is sent several times.
// LLRs of the whole range on top of LLRs of the whole range.
TEST_P(RateMatchPath, EqualsTheWalkThroughTheBuffer) {
  std::mt19937_64 random(2);
  size_t repeated = 0;
  for (const uint8_t base_graph : {uint8_t{1}, uint8_t{2}}) {
    const test::GraphSize& size = test::kGraphSizes[base_graph - 1];
    for (const uint16_t z : test::lifting_sizes()) {
      const uint32_t n = (size.columns - 2) * z;
      LdpcCodedBits d{};
      const Bits coded = test::random_bits(random, n);
      test::to_words(coded, d.words);
      for (uint8_t rv = 0; rv < 4; ++rv) {
        for (const uint8_t qm : kModulationOrders) {
          const bool limited = random() % 2 != 0;
          const uint32_t least = (size.info_columns + 2) * z;
          const auto n_cb = static_cast<uint32_t>(limited ? least + random() % (n - least) : n);
          const auto filler =
              static_cast<uint32_t>(random() % 3 == 0 ? 0 : random() % (size_t{2} * z));
          const uint32_t end = (size.info_columns - 2) * z;
          const Buffer buffer{n_cb, end - filler, end, start_position(base_graph, z, n_cb, rv)};
          const LdpcRateMatching rm = rate_matching(make_code(base_graph, z, n_cb, filler), rv, qm);
          ASSERT_EQ(rm.k0, buffer.k0);

          const size_t most = std::min<size_t>(kMaxRateMatchedBits, 5 * size_t{n_cb}) / qm;
          const size_t columns =
              std::array<size_t, 5>{1, 1 + random() % 40, 1 + random() % (n_cb / qm + 1),
                                    n_cb / (2U * qm) + 1, 1 + random() % most}[random() % 5];
          const size_t e = columns * qm;
          SCOPED_TRACE(testing::Message()
                       << "BG" << int{base_graph} << " Z " << z << " rv " << int{rv} << " Q_m "
                       << int{qm} << " N_cb " << n_cb << " F " << filler << " E " << e);
          const std::vector<uint32_t> position = positions(buffer, e, qm);
          repeated += e > n_cb ? size_t{1} : size_t{0};

          Bits expected(e);
          std::transform(position.begin(), position.end(), expected.begin(),
                         [&](uint32_t p) { return coded[p]; });
          ASSERT_EQ(match(rm, d, e), expected);

          std::vector<int8_t> f(e);
          std::generate(f.begin(), f.end(), [&] { return static_cast<int8_t>(random()); });
          std::vector<int8_t> old(n_cb);
          std::generate(old.begin(), old.end(), [&] { return static_cast<int8_t>(random()); });
          for (const bool new_data : {false, true}) {
            std::vector<int8_t> sums = new_data ? std::vector<int8_t>(n_cb) : old;
            // In the order of transmission: row by row of the interleaver.
            for (size_t i = 0; i < qm; ++i) {
              for (size_t j = 0; j < columns; ++j) {
                int8_t& sum = sums[position[i + j * qm]];
                sum = static_cast<int8_t>(std::clamp(sum + f[i + j * qm], -128, 127));
              }
            }
            ASSERT_EQ(dematch(rm, f, new_data, old), sums) << new_data;
          }
        }
      }
    }
  }
  EXPECT_GT(repeated, 50);
}

// Row numbers by looking at every single bit; a full set for the encoder is never needed.
TEST(RateMatch, TransmittedRowsAreTheOnesWithABit) {
  std::mt19937_64 random(3);
  for (const uint8_t base_graph : {uint8_t{1}, uint8_t{2}}) {
    const test::GraphSize& size = test::kGraphSizes[base_graph - 1];
    for (const uint16_t z : {uint16_t{3}, uint16_t{52}, uint16_t{384}}) {
      for (int repetition = 0; repetition < 200; ++repetition) {
        const uint32_t n = (size.columns - 2) * z;
        const uint32_t least = (size.info_columns + 2) * z;
        const auto n_cb = static_cast<uint32_t>(least + random() % (n - least + 1));
        const auto filler = static_cast<uint32_t>(random() % (size_t{2} * z));
        const auto rv = static_cast<uint8_t>(random() % 4);
        const uint32_t end = (size.info_columns - 2) * z;
        const LdpcRateMatching rm = rate_matching(make_code(base_graph, z, n_cb, filler), rv, 2);
        const auto e = static_cast<uint32_t>(2 * (random() % (n_cb * 3 / 4)));
        uint64_t expected = kCoreRows;
        for (const uint32_t p : positions({n_cb, end - filler, end, rm.k0}, e, 2)) {
          const uint32_t column = p / z + 2;
          if (column >= size.info_columns + 4) {
            expected |= uint64_t{1} << (column - size.info_columns);
          }
        }
        const rt::RtScope scope;
        ASSERT_EQ(transmitted_rows(rm, e), expected);
      }
    }
  }
}

// With fewer resource elements than code blocks, 5.4.2.1 gives the first ones E_r = 0. They write
// nothing, and a receiver without LLRs still opens or keeps its buffer.
TEST_P(RateMatchPath, CodeBlocksWithoutAnyBit) {
  const auto s = segment(1, 104496 / 8, 0);
  ASSERT_TRUE(s.has_value());
  ASSERT_EQ(s->n_blocks, 13);
  std::mt19937_64 random(6);
  LdpcCodedBits d{};
  test::to_words(test::random_bits(random, 25344), d.words);
  const std::vector<int8_t> old(s->n_cb, 33);
  for (const uint8_t qm : kModulationOrders) {
    for (uint8_t rv = 0; rv < 4; ++rv) {
      const LdpcRateMatching rm = rate_matching(*s, rv, qm);
      const uint32_t n_re = 5;
      std::vector<uint8_t> g((n_re * qm + 7) / 8, 0xA5);
      size_t at = 0;
      for (uint32_t r = 0; r < s->n_blocks; ++r) {
        const uint32_t e = rate_matched_bits(n_re * qm, qm, s->n_blocks, r);
        ASSERT_EQ(e, r < 8 ? 0U : qm) << r;
        EXPECT_EQ(transmitted_rows(rm, 0), kCoreRows);
        const std::vector<uint8_t> before = g;
        {
          const rt::RtScope scope;
          detail::rate_match(*GetParam(), rm, d, e, g.data(), at);
        }
        if (e == 0) {
          EXPECT_EQ(g, before) << r;
        }
        at += e;
      }
      EXPECT_EQ(at, n_re * qm);
      EXPECT_EQ(dematch(rm, {}, false, old), old);
      EXPECT_EQ(dematch(rm, {}, true, old), std::vector<int8_t>(old.size()));
    }
  }
}

// Every number of columns around the steps of the vector loops, unaligned.
TEST_P(RateMatchPath, KernelsForEveryLength) {
  std::mt19937_64 random(4);
  const RateMatchKernels& kernels = *GetParam();
  for (const size_t qm : kModulationOrders) {
    for (size_t columns = 1; columns < 600; ++columns) {
      const size_t e = columns * qm;
      const Bits selected = test::random_bits(random, e);
      std::vector<uint64_t> words((e + 63) / 64 + detail::kInterleaveReadAheadWords, ~uint64_t{0});
      for (size_t i = 0; i < e; ++i) {
        words[i / 64] &= ~(uint64_t{selected[i] ^ 1U} << (63 - i % 64));
      }
      std::vector<uint8_t> f((e + 7) / 8 + detail::kInterleavePadding);
      kernels.interleave(words.data(), columns, qm, f.data());
      std::vector<int8_t> llr(e);
      std::generate(llr.begin(), llr.end(), [&] { return static_cast<int8_t>(random()); });
      std::vector<int8_t> rows(e);
      kernels.deinterleave(llr.data(), columns, qm, rows.data());
      for (size_t j = 0; j < columns; ++j) {
        for (size_t i = 0; i < qm; ++i) {
          const size_t at = i + j * qm;
          ASSERT_EQ(f[at / 8] >> (7 - at % 8) & 1, selected[i * columns + j])
              << "Q_m " << qm << ", " << columns << " columns, bit " << at;
          ASSERT_EQ(rows[i * columns + j], llr[at]) << "Q_m " << qm << ", " << columns;
        }
      }
    }
  }
}

TEST_P(RateMatchPath, AddsEveryPairOfValues) {
  const RateMatchKernels& kernels = *GetParam();
  std::vector<int8_t> a;
  std::vector<int8_t> b;
  for (int x = -128; x < 128; ++x) {
    for (int y = -128; y < 128; ++y) {
      a.push_back(static_cast<int8_t>(x));
      b.push_back(static_cast<int8_t>(y));
    }
  }
  for (size_t n = 0; n < 150; ++n) {
    for (size_t begin = 0; begin + n <= a.size(); begin += 1 + n * 97) {
      const auto first = static_cast<ptrdiff_t>(begin);
      const std::vector<int8_t> e(a.begin() + first, a.begin() + first + static_cast<ptrdiff_t>(n));
      std::vector<int8_t> sum(b.begin() + first, b.begin() + first + static_cast<ptrdiff_t>(n));
      kernels.add(e.data(), n, sum.data());
      for (size_t i = 0; i < n; ++i) {
        ASSERT_EQ(sum[i], std::clamp(a[begin + i] + b[begin + i], -128, 127));
      }
    }
  }
  std::vector<int8_t> sum = b;
  kernels.add(a.data(), a.size(), sum.data());
  for (size_t i = 0; i < a.size(); ++i) {
    ASSERT_EQ(sum[i], std::clamp(a[i] + b[i], -128, 127));
  }
}

struct Coded {
  LdpcSegmentation s;
  Bits g;
  std::vector<Bits> d;  // with zeros for the rows that were not needed
};

// The whole chain as segmentation.h describes it.
Coded code(const RateMatchKernels& kernels, uint8_t base_graph, const Bits& tb, uint32_t tbs_lbrm,
           uint32_t g_bits, uint8_t qm, uint32_t layers, uint8_t rv) {
  const std::vector<uint8_t> packed = test::pack(tb);
  std::vector<uint8_t> g((g_bits + 7) / 8, 0xFF);
  std::vector<LdpcCodedBits> d(kMaxCb);
  const auto s = segment(base_graph, static_cast<uint32_t>(packed.size()), tbs_lbrm / 8);
  if (!s) {
    ADD_FAILURE() << "no segmentation";
    return {};
  }
  {
    const rt::RtScope scope;
    const LdpcRateMatching rm = rate_matching(*s, rv, qm);
    const uint32_t tb_crc = crc(tb_crc_type(s->tb_bits), packed.data(), s->tb_bits);
    LdpcInfoBits c{};
    size_t at = 0;
    for (uint32_t r = 0; r < s->n_blocks; ++r) {
      const uint32_t e = rate_matched_bits(g_bits, qm * layers, s->n_blocks, r);
      code_block(*s, packed.data(), tb_crc, r, c);
      encode(s->base_graph, s->lifting_size, transmitted_rows(rm, e), c, d[r]);
      detail::rate_match(kernels, rm, d[r], e, g.data(), at);
      at += e;
    }
  }
  Coded coded{*s, {}, {}};
  for (size_t i = 0; i < g_bits; ++i) {
    coded.g.push_back(static_cast<uint8_t>(g[i / 8] >> (7 - i % 8) & 1));
  }
  for (size_t r = 0; r < s->n_blocks; ++r) {
    coded.d.push_back(test::to_bits(d[r].words));
  }
  return coded;
}

TEST_P(RateMatchPath, TransportBlocksOfTheReference) {
  const VectorFile file = VectorFile::open("coding/shared_channel.vec");
  ASSERT_EQ(file.cases().size(), 39);
  for (const auto& c : file.cases()) {
    const auto value = [&c](const char* name) { return static_cast<uint32_t>(c[name].integer()); };
    const Bits tb = c["tb"].unpack_bits();
    const auto base_graph = static_cast<uint8_t>(value("base_graph"));
    const auto qm = static_cast<uint8_t>(value("qm"));

    const std::span<const uint32_t> sizes = c["e"].array<uint32_t>();
    ASSERT_EQ(sizes.size(), value("code_blocks"));
    for (uint32_t r = 0; r < sizes.size(); ++r) {
      EXPECT_EQ(rate_matched_bits(value("g_bits"), qm * value("layers"), value("code_blocks"), r),
                sizes[r]);
    }

    // The receiver: soft bits of the four redundancy versions, one after the other.
    std::vector<std::vector<int8_t>> llr;
    std::vector<uint64_t> rows;
    for (const uint8_t rv : {uint8_t{0}, uint8_t{2}, uint8_t{3}, uint8_t{1}}) {
      SCOPED_TRACE(std::string(c.name()) + " rv " + std::to_string(rv));
      const Coded coded = code(*GetParam(), base_graph, tb, value("tbs_lbrm"), value("g_bits"), qm,
                               value("layers"), rv);
      const Bits expected = c["g_rv" + std::to_string(rv)].unpack_bits();
      ASSERT_EQ(coded.g, expected);

      const LdpcRateMatching rm = rate_matching(coded.s, rv, qm);
      llr.resize(sizes.size(), std::vector<int8_t>(coded.s.n_cb, 55));
      size_t at = 0;
      for (size_t r = 0; r < sizes.size(); ++r) {
        std::vector<int8_t> f(sizes[r]);
        for (int8_t& value_of_bit : f) {
          value_of_bit = expected[at++] != 0 ? int8_t{-20} : int8_t{20};
        }
        llr[r] = dematch(rm, f, rv == 0, std::move(llr[r]));
        for (size_t i = 0; i < llr[r].size(); ++i) {
          // The parity bits of rows that this transmission left out are 0 in d.
          const size_t row = i / coded.s.lifting_size + 2 - (base_graph == 1 ? 22U : 10U);
          const bool known =
              i < rm.filler_end || row < 4 || (transmitted_rows(rm, sizes[r]) >> row & 1) != 0;
          if (known && llr[r][i] != 0) {
            ASSERT_EQ(llr[r][i] < 0, coded.d[r][i] != 0) << "code block " << r << " bit " << i;
          }
          if (i >= rm.filler_begin && i < rm.filler_end) {
            ASSERT_EQ(llr[r][i], 0);
          }
        }
      }
    }
  }
}

TEST_P(RateMatchPath, TransportBlocksOfSionna) {
  const VectorFile file = VectorFile::open("../phy/ldpc_encoder/sionna.vec");
  size_t blocks = 0;
  for (const auto& c : file.cases()) {
    if (!c.name().starts_with("tb/")) {
      continue;
    }
    SCOPED_TRACE(c.name());
    const Bits tb = c["tb"].unpack_bits();
    const Bits g = c["g"].unpack_bits();
    const uint8_t base_graph = select_base_graph(static_cast<uint32_t>(tb.size()),
                                                 static_cast<uint32_t>(c["rate_x10240"].integer()));
    EXPECT_EQ(code(*GetParam(), base_graph, tb, 0, static_cast<uint32_t>(g.size()),
                   static_cast<uint8_t>(c["qm"].integer()),
                   static_cast<uint32_t>(c["layers"].integer()), 0)
                  .g,
              g);
    ++blocks;
  }
  EXPECT_EQ(blocks, 5);
}

TEST(RateMatch, SplitsTheCodedBitsAmongTheCodeBlocks) {
  // 5.4.2.1: with G / (N_L Q_m) = 13992 REs and C = 13, 4 = 13992 mod 13 blocks get one RE more.
  static_assert(rate_matched_bits(111936, 8, 13, 0) == 8 * 1076);
  static_assert(rate_matched_bits(111936, 8, 13, 8) == 8 * 1076);
  static_assert(rate_matched_bits(111936, 8, 13, 9) == 8 * 1077);
  static_assert(rate_matched_bits(111936, 8, 13, 12) == 8 * 1077);
  for (uint32_t blocks = 1; blocks <= kMaxCb; ++blocks) {
    for (uint32_t n_re = blocks; n_re < 200; ++n_re) {
      uint32_t sum = 0;
      for (uint32_t r = 0; r < blocks; ++r) {
        sum += rate_matched_bits(6 * n_re, 6, blocks, r);
      }
      EXPECT_EQ(sum, 6 * n_re);
    }
  }
}

TEST(RateMatch, UsesTheFastestPath) {
  std::mt19937_64 random(5);
  const LdpcRateMatching rm = rate_matching(make_code(1, 384, 14189, 216), 2, 8);
  LdpcCodedBits d{};
  test::to_words(test::random_bits(random, 25344), d.words);
  const RateMatchKernels& fastest = *detail::runnable_rate_match_kernels().back();
  constexpr size_t kE = 8608;
  std::vector<uint8_t> g(kE / 8);
  std::vector<uint8_t> expected(kE / 8);
  std::vector<int8_t> f(kE);
  std::generate(f.begin(), f.end(), [&] { return static_cast<int8_t>(random()); });
  std::vector<int8_t> llr(14189);
  std::vector<int8_t> expected_llr(14189);
  {
    const rt::RtScope scope;
    rate_match(rm, d, kE, g.data(), 0);
    detail::rate_match(fastest, rm, d, kE, expected.data(), 0);
    rate_dematch(rm, f, true, llr.data());
    detail::rate_dematch(fastest, rm, f, true, expected_llr.data());
  }
  EXPECT_EQ(g, expected);
  EXPECT_EQ(llr, expected_llr);
}

}  // namespace
}  // namespace gstack::phy
