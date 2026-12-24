// Code construction, encoder and rate matching against the vectors of tests/reference; the calls
// run inside an RtScope.

#include "phy/polar/encoder.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "common/rt/guard.h"
#include "phy/crc/crc.h"
#include "phy/polar/encoder_uci.h"
#include "phy/polar/rate_match.h"
#include "tests/phy/polar/polar_test_util.h"

namespace gstack::phy {
namespace {

using test::Bits;
using vectors::VectorFile;

bool make(const PolarParams& params, PolarCode& code) {
  const rt::RtScope scope;
  return make_polar_code(params, code);
}

TEST(PolarEncoder, EqualsTheReference) {
  const auto file = VectorFile::open("coding/polar.vec");
  size_t cases = 0;
  for (const auto& c : file.cases()) {
    if (c.name() == "tables") {
      continue;
    }
    SCOPED_TRACE(c.name());
    ++cases;
    const PolarParams params = test::params_of(c);
    const PolarParams expected = c.name().starts_with("uci") ? polar_uci_params(params.k, params.e)
                                                             : polar_dl_params(params.k, params.e);
    EXPECT_EQ(params.n_max, expected.n_max);
    EXPECT_EQ(params.i_il, expected.i_il);
    EXPECT_EQ(params.i_bil, expected.i_bil);
    EXPECT_EQ(params.n_pc, expected.n_pc);
    EXPECT_EQ(params.n_pc_wm, expected.n_pc_wm);

    PolarCode code;
    ASSERT_TRUE(make(params, code));
    ASSERT_EQ(code.n, c["n"].integer());
    const auto info = c["info_set"].array<uint16_t>();
    EXPECT_EQ(test::indices(code.info), std::vector<uint32_t>(info.begin(), info.end()));
    std::vector<uint32_t> parity;
    if (const auto* field = c.find("parity_set"); field != nullptr) {
      parity.assign(field->array<uint16_t>().begin(), field->array<uint16_t>().end());
      std::sort(parity.begin(), parity.end());
    }
    EXPECT_EQ(parity.size(), params.n_pc);
    EXPECT_EQ(test::indices(code.parity), parity);

    const std::vector<uint8_t> packed = test::pack(c["c"].unpack_bits());
    PolarBits d;
    std::vector<uint8_t> f((size_t{params.e} + 7) / 8, 0xA5);
    {
      const rt::RtScope scope;
      polar_encode(code, packed.data(), d);
      polar_rate_match(code, d, f.data());
    }
    EXPECT_EQ(test::unpack(d, code.n), c["d"].unpack_bits());
    EXPECT_EQ(f, test::pack(c["f"].unpack_bits()));

    PolarBits u = d;
    polar_transform(u, code.n);
    EXPECT_EQ(test::unpack(u, code.n), c["u"].unpack_bits());
  }
  EXPECT_EQ(cases, 364U);
}

struct Sets {
  size_t n;
  std::vector<uint32_t> info, parity;  // in increasing index order
};

// TS 38.212 V17.13.0 5.3.1, 5.3.1.2 and 5.4.1.1 step by step as they are written, with fractions.
// The tables come from the reference.
Sets sets_of_the_standard(const PolarParams& p, std::span<const uint16_t> sequence,
                          std::span<const uint8_t> sub_block) {
  const double k = p.k;
  const double e = p.e;
  const auto log2_up = [](double value) { return static_cast<int>(std::ceil(std::log2(value))); };
  const int n1 =
      e <= 9.0 / 8 * std::pow(2, log2_up(e) - 1) && k / e < 9.0 / 16 ? log2_up(e) - 1 : log2_up(e);
  const int n2 = log2_up(k / (1.0 / 8));
  const int exponent = std::max(std::min({n1, n2, int{p.n_max}}), 5);
  const size_t n = size_t{1} << exponent;

  std::vector<bool> frozen(n);
  const auto j_of = [&](size_t i) { return sub_block[32 * i / n] * (n / 32) + i % (n / 32); };
  if (p.e < n) {
    if (k / e <= 7.0 / 16) {
      for (size_t i = 0; i < n - p.e; ++i) {
        frozen[j_of(i)] = true;
      }
      const auto size = static_cast<double>(n);
      const double end =
          e >= 3 * size / 4 ? std::ceil(3 * size / 4 - e / 2) : std::ceil(9 * size / 16 - e / 4);
      for (size_t i = 0; static_cast<double>(i) < end; ++i) {
        frozen[i] = true;
      }
    } else {
      for (size_t i = p.e; i < n; ++i) {
        frozen[j_of(i)] = true;
      }
    }
  }
  std::vector<uint32_t> chosen;  // most reliable first
  for (size_t i = sequence.size(); i-- > 0 && chosen.size() < size_t{p.k} + p.n_pc;) {
    if (sequence[i] < n && !frozen[sequence[i]]) {
      chosen.push_back(sequence[i]);
    }
  }

  Sets sets{.n = n, .info = chosen, .parity = {}};
  for (int i = 0; i < p.n_pc - p.n_pc_wm; ++i) {
    sets.parity.push_back(chosen[chosen.size() - 1 - static_cast<size_t>(i)]);
  }
  if (p.n_pc_wm == 1) {
    uint32_t best = chosen[0];
    for (size_t i = 1; i < p.k; ++i) {
      if (std::popcount(chosen[i]) < std::popcount(best)) {
        best = chosen[i];
      }
    }
    sets.parity.push_back(best);
  }
  std::sort(sets.info.begin(), sets.info.end());
  std::sort(sets.parity.begin(), sets.parity.end());
  return sets;
}

TEST(PolarEncoder, FollowsTheStandardForEverySize) {
  const auto file = VectorFile::open("coding/polar.vec");
  const auto sequence = file["tables"]["sequence"].array<uint16_t>();
  const auto sub_block = file["tables"]["sub_block"].array<uint8_t>();
  size_t codes = 0;
  const auto check = [&](const PolarParams& params) {
    PolarCode code;
    const bool made = make(params, code);
    ASSERT_EQ(made, params.k + params.n_pc <= params.e) << params.k << " " << params.e;
    if (made) {
      ++codes;
      const Sets expected = sets_of_the_standard(params, sequence, sub_block);
      ASSERT_EQ(code.n, expected.n) << params.k << " " << params.e;
      ASSERT_EQ(test::indices(code.info), expected.info) << params.k << " " << params.e;
      ASSERT_EQ(test::indices(code.parity), expected.parity) << params.k << " " << params.e;
    }
  };
  // 26 to 30 bits do not occur, 6.3.1.3.1. Odd sizes round where even ones do not.
  for (size_t k = 18; k <= 1023; k += k == 25 ? 6 : k < 40 ? 1 : 31) {
    for (size_t e = 18; e <= kMaxPolarE; e += e < 1100 ? 1 : 151) {
      check(polar_uci_params(k, e));
    }
  }
  for (size_t k = 36; k <= 164; ++k) {
    for (size_t e = 108; e <= 1728; e *= 2) {
      check(polar_dl_params(k, e));
    }
  }
  EXPECT_GT(codes, 30000U);
}

TEST(PolarEncoder, RejectsSizesWithoutACode) {
  PolarCode code;
  EXPECT_FALSE(make(polar_uci_params(18, 20), code));  // K + n_PC = 21
  EXPECT_TRUE(make(polar_uci_params(18, 21), code));
  EXPECT_FALSE(make(polar_uci_params(31, 30), code));
  EXPECT_FALSE(make(polar_uci_params(0, 64), code));
  EXPECT_FALSE(make(polar_uci_params(100, 8193), code));
  EXPECT_FALSE(make(polar_dl_params(165, 864), code));
  PolarParams params = polar_uci_params(600, 2000);
  EXPECT_TRUE(make(params, code));
  params.n_max = 9;
  EXPECT_FALSE(make(params, code));
}

TEST(UciPolarEncoder, EqualsTheReference) {
  const auto file = VectorFile::open("coding/uci_polar.vec");
  EXPECT_EQ(file.cases().size(), 18U);
  for (const auto& c : file.cases()) {
    SCOPED_TRACE(c.name());
    const auto a_bits = static_cast<size_t>(c["a_bits"].integer());
    const auto e_uci = static_cast<size_t>(c["e_uci"].integer());
    const UciPolarLayout layout = uci_polar_layout(a_bits, e_uci);
    EXPECT_EQ(layout.code_blocks, c["code_blocks"].integer());
    EXPECT_EQ(layout.k, c["c"].shape()[1]);
    std::vector<uint8_t> g((e_uci + 7) / 8, 0xA5);
    ASSERT_TRUE(uci_polar_encode(test::pack(c["a"].unpack_bits()).data(), a_bits, e_uci, g.data()));
    EXPECT_EQ(g, test::pack(c["g"].unpack_bits()));
  }
}

// From 1013 bits on there are two blocks whatever E is; coding/uci_polar.vec has this only with
// E >= 1088, where 360 bits are enough.
TEST(UciPolarEncoder, SplitsLongPayloadsForEveryE) {
  constexpr size_t kE = 1087;
  const UciPolarLayout one = uci_polar_layout(1012, kE);
  EXPECT_EQ(one.code_blocks, 1);
  EXPECT_EQ(one.k, 1023);
  EXPECT_EQ(one.e, kE);
  const UciPolarLayout two = uci_polar_layout(1013, kE);
  EXPECT_EQ(two.code_blocks, 2);
  EXPECT_EQ(two.filler_bits, 1);
  EXPECT_EQ(two.k, 518);  // ceil(1013 / 2) + 11
  EXPECT_EQ(two.e, 543U);

  // TS 38.212 V17.13.0 5.2.1 and 6.3.1.5 bit by bit.
  std::mt19937_64 random(2);
  const Bits a = test::random_bits(random, 1013);
  Bits padded(1014);
  std::copy(a.begin(), a.end(), padded.begin() + 1);
  Bits expected;
  PolarCode code;
  ASSERT_TRUE(make(polar_uci_params(518, 543), code));
  for (size_t block = 0; block < 2; ++block) {
    const auto first = padded.begin() + static_cast<ptrdiff_t>(block * 507);
    Bits c(first, first + 507);
    const uint32_t parity = crc(CrcType::Crc11, test::pack(c).data(), c.size());
    for (size_t i = 0; i < 11; ++i) {
      c.push_back(static_cast<uint8_t>(parity >> (10 - i) & 1));
    }
    PolarBits d;
    polar_encode(code, test::pack(c).data(), d);
    std::vector<uint8_t> f(68);
    polar_rate_match(code, d, f.data());
    for (size_t i = 0; i < 543; ++i) {
      expected.push_back(static_cast<uint8_t>(f[i / 8] >> (7 - i % 8) & 1));
    }
  }
  expected.push_back(0);
  std::vector<uint8_t> g(136, 0xA5);
  ASSERT_TRUE(uci_polar_encode(test::pack(a).data(), a.size(), kE, g.data()));
  EXPECT_EQ(g, test::pack(expected));
}

TEST(UciPolarEncoder, RejectsSizesWithoutACode) {
  const std::vector<uint8_t> a(300);
  std::vector<uint8_t> g(5000);
  EXPECT_FALSE(uci_polar_encode(a.data(), 11, 64, g.data()));
  EXPECT_FALSE(uci_polar_encode(a.data(), 1707, 16384, g.data()));
  EXPECT_FALSE(uci_polar_encode(a.data(), 12, 20, g.data()));
  EXPECT_FALSE(uci_polar_encode(a.data(), 12, 8193, g.data()));
  EXPECT_FALSE(uci_polar_encode(a.data(), 400, 16386, g.data()));
}

// received = 256 * high + low with two int8 parts; the sums of LLRs are linear in them.
TEST(PolarRateDematch, EqualsTheReference) {
  const auto file = VectorFile::open("decoders/polar_sc.vec");
  for (const auto& c : file.cases()) {
    SCOPED_TRACE(c.name());
    PolarCode code;
    ASSERT_TRUE(make(polar_uci_params(static_cast<size_t>(c["k"].integer()),
                                      static_cast<size_t>(c["e"].integer())),
                     code));
    ASSERT_EQ(code.n, c["n"].integer());
    const auto received = c["received"].array<int16_t>();
    const auto expected = c["llr"].array<int16_t>();
    const Bits known_zero = c["known_zero"].unpack_bits();
    const size_t e = code.params.e;
    const size_t n = code.n;
    for (size_t block = 0; block < received.size() / e; ++block) {
      std::vector<int8_t> low(e);
      std::vector<int8_t> high(e);
      for (size_t i = 0; i < e; ++i) {
        const int value = received[block * e + i];
        low[i] = static_cast<int8_t>(static_cast<uint8_t>(value & 0xFF));
        high[i] = static_cast<int8_t>((value - low[i]) / 256);
      }
      std::vector<int16_t> low_sums(n);
      std::vector<int16_t> high_sums(n);
      {
        const rt::RtScope scope;
        polar_rate_dematch(code, low.data(), low_sums.data());
        polar_rate_dematch(code, high.data(), high_sums.data());
      }
      for (size_t i = 0; i < n; ++i) {
        if (known_zero[i] != 0) {
          ASSERT_EQ(low_sums[i], kPolarKnownZero) << i;
          ASSERT_EQ(high_sums[i], kPolarKnownZero) << i;
        } else {
          ASSERT_EQ(high_sums[i] * 256 + low_sums[i], expected[block * n + i]) << i;
        }
      }
    }
  }
}

// Every LLR must reach the bit that polar_rate_match() put into its place: with LLR signs that fit
// f, all contributions to a bit of d have its sign and none cancel.
TEST(PolarRateDematch, InvertsRateMatching) {
  const auto file = VectorFile::open("coding/polar.vec");
  std::mt19937_64 random(1);
  for (const auto& c : file.cases()) {
    if (c.name() == "tables") {
      continue;
    }
    SCOPED_TRACE(c.name());
    PolarCode code;
    ASSERT_TRUE(make(test::params_of(c), code));
    const Bits d = c["d"].unpack_bits();
    const Bits f = c["f"].unpack_bits();
    std::vector<int8_t> llr(f.size());
    int64_t sent = 0;
    for (size_t i = 0; i < f.size(); ++i) {
      const int magnitude = 1 + static_cast<int>(random() % 127);
      sent += magnitude;
      llr[i] = static_cast<int8_t>(f[i] != 0 ? -magnitude : magnitude);
    }
    std::vector<int16_t> sums(d.size());
    polar_rate_dematch(code, llr.data(), sums.data());
    int64_t arrived = 0;
    size_t missing = 0;
    for (size_t i = 0; i < d.size(); ++i) {
      if (sums[i] == kPolarKnownZero) {
        EXPECT_EQ(d[i], 0) << i;
        ++missing;
        continue;
      }
      arrived += d[i] != 0 ? -sums[i] : sums[i];
      missing += sums[i] == 0 ? 1U : 0U;
    }
    EXPECT_EQ(arrived, sent);
    EXPECT_EQ(missing, d.size() - std::min(d.size(), f.size()));
  }
}

}  // namespace
}  // namespace gstack::phy
