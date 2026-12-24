// The list decoder on every path this CPU runs: against the received blocks and codewords of
// tests/reference, against exhaustive searches written out here, and the paths against each other.
// Error rates are in polar_bler_test.cpp. The calls run inside an RtScope.

#include "phy/polar/polar_scl.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "common/rt/guard.h"
#include "phy/crc/crc.h"
#include "phy/polar/encoder_uci.h"
#include "phy/polar/polar_scl_kernels.h"
#include "phy/polar/rate_match.h"
#include "tests/common/rt_guard/require.h"
#include "tests/phy/polar/polar_test_util.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {

namespace detail {
void PrintTo(const PolarSclKernels* kernels, std::ostream* out) { *out << kernels->name; }
}  // namespace detail

namespace {

using detail::PolarSclKernels;
using detail::PolarSclState;
using test::Bits;
using vectors::VectorFile;

class PolarScl : public testing::TestWithParam<const PolarSclKernels*> {
 protected:
  bool decode(const PolarCode& code, const std::vector<int8_t>& llr, CrcType type,
              uint32_t remainder, std::vector<uint8_t>& c) {
    c.assign((size_t{code.params.k} + 7) / 8, 0xA5);
    const rt::RtScope scope;
    return detail::polar_scl_decode(*GetParam(), *state_, code, llr.data(), type, remainder,
                                    c.data());
  }
  void run(const PolarCode& code) {
    const rt::RtScope scope;
    GetParam()->run(*state_, code);
  }

  std::unique_ptr<PolarSclState> state_ = std::make_unique<PolarSclState>();
};
constexpr const auto path_name = [](const auto& info) { return std::string(info.param->name); };
INSTANTIATE_TEST_SUITE_P(Phy, PolarScl, testing::ValuesIn(detail::runnable_polar_scl_kernels()),
                         path_name);

std::vector<int8_t> llr_of(const Bits& bits, int magnitude) {
  std::vector<int8_t> llr(bits.size());
  for (size_t i = 0; i < bits.size(); ++i) {
    llr[i] = static_cast<int8_t>(bits[i] != 0 ? -magnitude : magnitude);
  }
  return llr;
}

// The successive cancellation decoder of tests/reference works with exact arithmetic. A list
// decoder must not lose a block that it decodes.
TEST_P(PolarScl, DecodesWhatTheReferenceDecodes) {
  const auto file = VectorFile::open("decoders/polar_sc.vec");
  EXPECT_EQ(file.cases().size(), 16U);
  for (const auto& c : file.cases()) {
    SCOPED_TRACE(c.name());
    PolarCode code;
    ASSERT_TRUE(make_polar_code(polar_uci_params(static_cast<size_t>(c["k"].integer()),
                                                 static_cast<size_t>(c["e"].integer())),
                                code));
    const auto received = c["received"].array<int16_t>();
    const auto ok = c["ok"].array<uint8_t>();
    const std::vector<uint8_t> sent = test::pack(c["c"].unpack_bits());
    for (size_t block = 0; block < ok.size(); ++block) {
      std::vector<int8_t> llr(code.params.e);
      for (size_t i = 0; i < llr.size(); ++i) {  // units of 1/64 to 1/8
        llr[i] = static_cast<int8_t>(std::clamp(received[block * llr.size() + i] / 8, -127, 127));
      }
      std::vector<uint8_t> decoded;
      const bool valid =
          decode(code, llr, test::crc_of_length(c["crc_length"].integer()), 0, decoded);
      if (ok[block] != 0) {
        EXPECT_TRUE(valid) << block;
        EXPECT_EQ(decoded, sent) << block;
      }
    }
  }
}

TEST_P(PolarScl, DecodesEveryReferenceCodeword) {
  const auto file = VectorFile::open("coding/polar.vec");
  for (const auto& c : file.cases()) {
    if (c.name() == "tables") {
      continue;
    }
    SCOPED_TRACE(c.name());
    PolarCode code;
    ASSERT_TRUE(make_polar_code(test::params_of(c), code));
    const CrcType type = test::crc_of_length(c["crc_length"].integer());
    uint32_t remainder = 0;
    if (c.name().starts_with("pdcch")) {
      // 24 ones precede the DCI in its CRC (TS 38.212 V17.13.0 7.3.2): what they add to the
      // remainder of the K bits behind them.
      Bits ones(24 + size_t{code.params.k}, 0);
      std::fill_n(ones.begin(), 24, uint8_t{1});
      remainder = crc(type, test::pack(ones).data(), ones.size());
      EXPECT_NE(remainder, 0U);
    }
    const std::vector<uint8_t> sent = test::pack(c["c"].unpack_bits());
    for (const int magnitude : {1, 127}) {
      const std::vector<int8_t> llr = llr_of(c["f"].unpack_bits(), magnitude);
      std::vector<uint8_t> decoded;
      EXPECT_TRUE(decode(code, llr, type, remainder, decoded));
      EXPECT_EQ(decoded, sent);
      // No path has this CRC: the most likely one is returned, but marked.
      const bool valid = decode(code, llr, type, remainder ^ 1, decoded);
      if (!valid) {
        EXPECT_EQ(decoded, sent);
      } else {
        EXPECT_EQ(crc(type, decoded.data(), code.params.k), remainder ^ 1);
      }
    }
  }
}

// The CRC24C of a DCI follows 24 ones and carries the RNTI in its last 16 bits (TS 38.212 V17.13.0
// 7.3.2). Both are part of the remainder that decode() compares with.
TEST_P(PolarScl, ChecksTheRntiOfADci) {
  const auto file = VectorFile::open("coding/polar.vec");
  constexpr uint32_t kRnti = 0x4601;
  for (const char* name : {"pdcch/a12_al1", "pdcch/a39_al4", "pdcch/a140_al16"}) {
    SCOPED_TRACE(name);
    PolarCode code;
    ASSERT_TRUE(make_polar_code(test::params_of(file[name]), code));
    const size_t k = code.params.k;
    Bits c = file[name]["c"].unpack_bits();  // with RNTI 0
    const auto remainder_for = [k](uint32_t rnti) {
      Bits bits(24 + k, 0);
      std::fill_n(bits.begin(), 24, uint8_t{1});
      for (size_t i = 0; i < 16; ++i) {
        bits[24 + k - 16 + i] = static_cast<uint8_t>(rnti >> (15 - i) & 1);
      }
      return crc(CrcType::Crc24C, test::pack(bits).data(), bits.size());
    };
    for (size_t i = 0; i < 16; ++i) {
      c[k - 16 + i] = static_cast<uint8_t>(c[k - 16 + i] ^ (kRnti >> (15 - i) & 1));
    }
    const std::vector<uint8_t> sent = test::pack(c);
    PolarBits d;
    polar_encode(code, sent.data(), d);
    std::vector<uint8_t> packed(code.params.e / 8U + 1U);
    polar_rate_match(code, d, packed.data());
    Bits f(code.params.e);
    for (size_t i = 0; i < f.size(); ++i) {
      f[i] = static_cast<uint8_t>(packed[i / 8] >> (7 - i % 8) & 1);
    }
    std::vector<uint8_t> decoded;
    EXPECT_TRUE(decode(code, llr_of(f, 9), CrcType::Crc24C, remainder_for(kRnti), decoded));
    EXPECT_EQ(decoded, sent);
    EXPECT_FALSE(decode(code, llr_of(f, 9), CrcType::Crc24C, remainder_for(kRnti ^ 1), decoded));
    EXPECT_FALSE(decode(code, llr_of(f, 9), CrcType::Crc24C, remainder_for(0), decoded));
  }
}

// All zeros is a codeword with a valid CRC, but nobody sent it.
TEST_P(PolarScl, FindsNothingWithoutEnergy) {
  const auto check = [this](const PolarParams& params, const std::vector<int8_t>& llr) {
    PolarCode code;
    ASSERT_TRUE(make_polar_code(params, code));
    std::vector<uint8_t> c;
    EXPECT_FALSE(decode(code, llr, CrcType::Crc11, 0, c));
    EXPECT_EQ(c, std::vector<uint8_t>(c.size()));
  };
  check(polar_uci_params(33, 128), std::vector<int8_t>(128));
  // Shortened: the bits known to be 0 are no energy either.
  check(polar_uci_params(51, 100), std::vector<int8_t>(100));
  // Two repetitions of all 512 code bits that contradict each other.
  std::vector<int8_t> llr(1024, 5);
  std::fill_n(llr.begin(), 512, int8_t{-5});
  check(polar_dl_params(36, 1024), llr);
}

struct Path {
  int32_t metric;
  Bits x;  // code bits before rate matching
};

std::vector<Path> paths_of(const PolarSclState& state, size_t n) {
  std::vector<Path> paths;
  for (size_t p = 0; p < detail::kPolarListSize; ++p) {
    // The paths that a code with less than three information bits lacks have a metric of 4095 at
    // least; the LLRs here add up to 96 at most.
    if (state.metric[p] >= 2048) {
      continue;
    }
    Path path{.metric = state.metric[p], .x = Bits(n)};
    for (size_t i = 0; i < n; ++i) {
      path.x[i] = static_cast<uint8_t>(state.packed[i / 4] >> (i % 4 * 8 + p) & 1);
    }
    paths.push_back(path);
  }
  return paths;
}

// Without saturation the penalty of a path is the sum of the LLR magnitudes that contradict its
// code bits, whatever subcodes the decoder has used, up to an offset common to all paths. Every
// path is a different codeword.
TEST_P(PolarScl, PenaltiesAreThoseOfTheCodewords) {
  std::mt19937_64 random(2);
  size_t blocks = 0;
  for (const size_t n : {size_t{32}, size_t{64}}) {
    for (size_t k = 1; k <= n; ++k) {
      for (const int parity : {0, 1, 2}) {  // n_PC = 0; 3; 3 with n_PC^wm = 1
        const PolarParams params{.k = static_cast<uint16_t>(k),
                                 .e = static_cast<uint16_t>(n),
                                 .n_max = static_cast<uint8_t>(std::countr_zero(n)),
                                 .i_il = false,
                                 .i_bil = false,
                                 .n_pc = static_cast<uint8_t>(parity == 0 ? 0 : 3),
                                 .n_pc_wm = static_cast<uint8_t>(parity == 2 ? 1 : 0)};
        PolarCode code;
        if (!make_polar_code(params, code) || code.n != n) {
          continue;
        }
        for (int repetition = 0; repetition < 20; ++repetition) {
          SCOPED_TRACE(testing::Message() << "N " << n << " K " << k << " parity " << parity);
          const int64_t largest = n == 32 ? 3 : 1;  // sums stay below 127
          for (size_t i = 0; i < n; ++i) {
            state_->channel[i] = static_cast<int8_t>(
                static_cast<int64_t>(random() % static_cast<uint64_t>(2 * largest + 1)) - largest);
          }
          run(code);
          const std::vector<Path> paths = paths_of(*state_, n);
          ASSERT_EQ(paths.size(), k >= 3 ? 8U : size_t{1} << k);
          std::set<Bits> different;
          std::set<int32_t> offsets;
          for (const Path& path : paths) {
            different.insert(path.x);
            int32_t penalty = 0;
            PolarBits u{};
            for (size_t i = 0; i < n; ++i) {
              const bool contradicts = (state_->channel[i] < 0) != (path.x[i] != 0);
              penalty += contradicts ? std::abs(state_->channel[i]) : 0;
              u[i / 64] |= uint64_t{path.x[i]} << (i % 64);
            }
            offsets.insert(penalty - path.metric);
            polar_transform(u, n);
            // The shift register of TS 38.212 V17.13.0 5.3.1.2, as written there.
            std::array<uint64_t, 5> y{};
            for (size_t i = 0; i < n; ++i) {
              std::rotate(y.begin(), y.begin() + 1, y.end());
              const uint64_t bit = u[i / 64] >> (i % 64) & 1;
              if ((code.parity[i / 64] >> (i % 64) & 1) != 0) {
                ASSERT_EQ(bit, y[0]) << i;
              } else if ((code.info[i / 64] >> (i % 64) & 1) != 0) {
                y[0] ^= bit;
              } else {
                ASSERT_EQ(bit, 0U) << i;
              }
            }
          }
          EXPECT_EQ(different.size(), paths.size());
          EXPECT_EQ(offsets.size(), 1U);
          EXPECT_EQ(
              std::min_element(paths.begin(), paths.end(),
                               [](const Path& a, const Path& b) { return a.metric < b.metric; })
                  ->metric,
              0);
          ++blocks;
        }
      }
    }
  }
  EXPECT_GT(blocks, 3000U);
}

// The eight smallest sums of magnitudes over the sets of positions with the wanted parity (2: any),
// relative to the smallest one. Only the nine smallest magnitudes can matter.
std::vector<int32_t> best_penalties(std::vector<int32_t> magnitudes, int parity) {
  std::sort(magnitudes.begin(), magnitudes.end());
  std::vector<int32_t> sums;
  for (uint32_t set = 0; set < 512; ++set) {
    if (parity != 2 && std::popcount(set) % 2 != parity) {
      continue;
    }
    int32_t sum = 0;
    for (size_t i = 0; i < 9; ++i) {
      sum += (set >> i & 1) != 0 ? magnitudes[i] : 0;
    }
    sums.push_back(sum);
  }
  std::sort(sums.begin(), sums.end());
  sums.resize(8);
  const int32_t least = sums[0];
  for (int32_t& sum : sums) {
    sum -= least;
  }
  return sums;
}

// With one rate-1 or single parity check subcode as the whole code the list is the exact result.
TEST_P(PolarScl, FindsTheBestEightOfASubcode) {
  std::mt19937_64 random(3);
  for (const size_t k : {size_t{32}, size_t{31}}) {
    PolarCode code;
    const PolarParams params{.k = static_cast<uint16_t>(k),
                             .e = 32,
                             .n_max = 5,
                             .i_il = false,
                             .i_bil = false,
                             .n_pc = 0,
                             .n_pc_wm = 0};
    ASSERT_TRUE(make_polar_code(params, code));
    for (int repetition = 0; repetition < 2000; ++repetition) {
      std::vector<int32_t> magnitudes(32);
      int negative = 0;
      const int range = repetition % 2 == 0 ? 128 : 12;  // the small one has many equal values
      for (size_t i = 0; i < 32; ++i) {
        magnitudes[i] = static_cast<int32_t>(random() % static_cast<uint64_t>(range));
        const bool minus = (random() & 1) != 0 && magnitudes[i] != 0;
        negative += minus ? 1 : 0;
        state_->channel[i] = static_cast<int8_t>(minus ? -magnitudes[i] : magnitudes[i]);
      }
      run(code);
      std::vector<int32_t> metrics(state_->metric.begin(), state_->metric.end());
      std::sort(metrics.begin(), metrics.end());
      ASSERT_EQ(metrics, best_penalties(magnitudes, k == 32 ? 2 : negative % 2))
          << "K " << k << ", repetition " << repetition;
    }
  }
}

// All paths of GSTACK_SIMD must end with the same list, also for LLRs that saturate.
TEST_P(PolarScl, AgreesWithTheScalarPath) {
  const PolarSclKernels& reference = *detail::runnable_polar_scl_kernels()[0];
  auto expected = std::make_unique<PolarSclState>();
  std::mt19937_64 random(4);
  std::vector<PolarParams> all;
  for (const size_t k : std::initializer_list<size_t>{18, 21, 25, 31, 33, 45, 64, 74, 111, 151, 211,
                                                      267, 311, 511, 864, 1023}) {
    for (const size_t e : std::initializer_list<size_t>{24, 32, 54, 64, 100, 128, 160, 200, 256,
                                                        300, 512, 700, 1024, 8192}) {
      all.push_back(polar_uci_params(k, e));
    }
  }
  for (const size_t k : std::initializer_list<size_t>{36, 56, 64, 100, 164}) {
    for (const size_t e : std::initializer_list<size_t>{108, 216, 432, 864, 1728}) {
      all.push_back(polar_dl_params(k, e));
    }
  }
  size_t codes = 0;
  for (const PolarParams& params : all) {
    PolarCode code;
    if (!make_polar_code(params, code)) {
      continue;
    }
    SCOPED_TRACE(testing::Message() << "K " << params.k << " E " << params.e);
    ++codes;
    for (const int range : {1, 6, 40, 127}) {
      for (int repetition = 0; repetition < 6; ++repetition) {
        for (size_t i = 0; i < code.n; ++i) {
          const auto value = static_cast<int>(random() % static_cast<uint64_t>(2 * range + 1));
          state_->channel[i] = static_cast<int8_t>(value - range);
        }
        expected->channel = state_->channel;
        reference.run(*expected, code);
        run(code);
        ASSERT_EQ(state_->metric, expected->metric);
        ASSERT_TRUE(std::equal(state_->packed.begin(), state_->packed.begin() + code.n / 4,
                               expected->packed.begin()));
        for (size_t path = 0; path < detail::kPolarListSize; ++path) {
          const size_t bytes = (size_t{params.k} + 7) / 8;
          std::vector<uint8_t> c(bytes);
          std::vector<uint8_t> expected_c(bytes);
          GetParam()->path_bits(*state_, code, path, c.data());
          reference.path_bits(*expected, code, path, expected_c.data());
          ASSERT_EQ(c, expected_c);
        }
      }
    }
  }
  EXPECT_GT(codes, 150U);
}

// The scale of the demodulator's LLRs is not part of the interface.
TEST_P(PolarScl, DecodesNoisyBlocksAtAnyScale) {
  std::mt19937_64 random(5);
  PolarCode code;
  ASSERT_TRUE(make_polar_code(polar_uci_params(33, 288), code));
  for (const double scale : {1.0, 4.0, 30.0}) {
    for (int block = 0; block < 100; ++block) {
      Bits a = test::random_bits(random, 22);
      std::vector<uint8_t> g(36);
      ASSERT_TRUE(uci_polar_encode(test::pack(a).data(), 22, 288, g.data()));
      Bits f(288);
      for (size_t i = 0; i < f.size(); ++i) {
        f[i] = static_cast<uint8_t>(g[i / 8] >> (7 - i % 8) & 1);
      }
      // 3 dB above the point where one block in a hundred fails.
      std::vector<uint8_t> c;
      EXPECT_TRUE(decode(code, test::receive(random, f, -2.3, scale), CrcType::Crc11, 0, c));
      std::vector<uint8_t> decoded(3);
      copy_bits(c.data(), 0, decoded.data(), 0, 22);
      EXPECT_EQ(decoded, test::pack(a));
    }
  }
}

class PolarUci : public testing::Test {
 protected:
  bool decode(size_t a_bits, const std::vector<int8_t>& llr, std::vector<uint8_t>& a) {
    a.assign((a_bits + 7) / 8, 0xA5);
    const rt::RtScope scope;
    return decoder_->decode_uci(a_bits, llr.size(), llr.data(), a.data());
  }

  std::unique_ptr<PolarSclDecoder> decoder_ = std::make_unique<PolarSclDecoder>();
};

TEST_F(PolarUci, DecodesTheReference) {
  const auto file = VectorFile::open("coding/uci_polar.vec");
  for (const auto& c : file.cases()) {
    SCOPED_TRACE(c.name());
    const Bits a = c["a"].unpack_bits();
    std::vector<int8_t> llr = llr_of(c["g"].unpack_bits(), 20);
    std::vector<uint8_t> decoded;
    EXPECT_TRUE(decode(a.size(), llr, decoded));
    EXPECT_EQ(decoded, test::pack(a));
    if (c["code_blocks"].integer() == 2) {
      // One lost block is enough.
      std::mt19937_64 random(6);
      const size_t half = llr.size() / 2;
      for (const size_t first : {size_t{0}, half}) {
        std::vector<int8_t> damaged = llr;
        for (size_t i = first; i < first + half; ++i) {
          damaged[i] = static_cast<int8_t>(static_cast<int>(random() % 41) - 20);
        }
        EXPECT_FALSE(decode(a.size(), damaged, decoded));
      }
    }
  }
}

TEST_F(PolarUci, DecodesTheLongestBlockAndTheFirstPairForTheSameE) {
  std::mt19937_64 random(8);
  for (const size_t a_bits : {size_t{1012}, size_t{1013}}) {
    const Bits a = test::random_bits(random, a_bits);
    std::vector<uint8_t> packed(136);
    ASSERT_TRUE(uci_polar_encode(test::pack(a).data(), a_bits, 1087, packed.data()));
    Bits g(1087);
    for (size_t i = 0; i < g.size(); ++i) {
      g[i] = static_cast<uint8_t>(packed[i / 8] >> (7 - i % 8) & 1);
    }
    std::vector<uint8_t> decoded;
    EXPECT_TRUE(decode(a_bits, llr_of(g, 20), decoded)) << a_bits;
    EXPECT_EQ(decoded, test::pack(a)) << a_bits;
  }
}

TEST_F(PolarUci, FindsNothingWithoutEnergy) {
  std::vector<uint8_t> a;
  EXPECT_FALSE(decode(12, std::vector<int8_t>(64), a));
  EXPECT_FALSE(decode(40, std::vector<int8_t>(160), a));
  // Energy in one of two blocks is not enough.
  std::vector<int8_t> llr(1088, 1);
  EXPECT_TRUE(decode(360, llr, a));
  std::fill_n(llr.begin(), 544, int8_t{0});
  EXPECT_FALSE(decode(360, llr, a));
}

TEST_F(PolarUci, ChecksTheFillerBit) {
  // 362 bits need no filler; the same blocks read as 361 bits have a filler that is not 0.
  std::mt19937_64 random(7);
  Bits a = test::random_bits(random, 362);
  for (const uint8_t first : {uint8_t{0}, uint8_t{1}}) {
    a[0] = first;
    Bits g(1090);
    std::vector<uint8_t> packed(137);
    ASSERT_TRUE(uci_polar_encode(test::pack(a).data(), a.size(), g.size(), packed.data()));
    for (size_t i = 0; i < g.size(); ++i) {
      g[i] = static_cast<uint8_t>(packed[i / 8] >> (7 - i % 8) & 1);
    }
    std::vector<uint8_t> decoded;
    EXPECT_TRUE(decode(362, llr_of(g, 20), decoded));
    EXPECT_EQ(decode(361, llr_of(g, 20), decoded), first == 0);
  }
}

TEST_F(PolarUci, RejectsSizesWithoutACode) {
  std::vector<uint8_t> a;
  EXPECT_FALSE(decode(11, std::vector<int8_t>(64, 1), a));
  EXPECT_FALSE(decode(12, std::vector<int8_t>(20, 1), a));
  EXPECT_TRUE(decode(12, std::vector<int8_t>(21, 1), a));  // all zeros is a codeword
  EXPECT_FALSE(decode(12, std::vector<int8_t>(8193, 1), a));
  EXPECT_FALSE(decode(1707, std::vector<int8_t>(16384, 1), a));
  EXPECT_FALSE(decode(200, std::vector<int8_t>(200, 1), a));
}

}  // namespace
}  // namespace gstack::phy
