// Reads every uplink vector as a consumer does and checks the relations the file descriptions
// promise. The model itself is tested in tests/reference/uplink/test_uplink.py.

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <numbers>
#include <span>
#include <string>
#include <vector>

#include "tests/vectors/io/vector_file.h"

namespace gstack::vectors {
namespace {

enum Owner : uint8_t { kNone, kDmrs, kUlSch, kHarqAck, kCsi1, kCsi2 };

// TS 38.211 5.2.1; bit i of a register is x(n + i).
std::vector<uint8_t> gold(uint32_t c_init, size_t length) {
  uint32_t x1 = 1;
  uint32_t x2 = c_init;
  std::vector<uint8_t> c;
  c.reserve(length);
  for (size_t n = 0; n < 1600 + length; ++n) {
    if (n >= 1600) {
      c.push_back(static_cast<uint8_t>((x1 ^ x2) & 1));
    }
    x1 = (x1 >> 1) | ((((x1 >> 3) ^ x1) & 1) << 30);
    x2 = (x2 >> 1) | ((((x2 >> 3) ^ (x2 >> 2) ^ (x2 >> 1) ^ x2) & 1) << 30);
  }
  return c;
}

// Q_m decisions of TS 38.211 5.1, axis by axis.
void append_hard_bits(cf32 symbol, int64_t qm, std::vector<uint8_t>& bits) {
  const float scale = std::sqrt(qm == 2 ? 2.0F : qm == 4 ? 10.0F : qm == 6 ? 42.0F : 170.0F);
  float in_phase = symbol.real() * scale;
  float quadrature = symbol.imag() * scale;
  for (int64_t level = qm / 2 - 1; level >= 0; --level) {
    bits.push_back(in_phase < 0 ? 1 : 0);
    bits.push_back(quadrature < 0 ? 1 : 0);
    const auto threshold = static_cast<float>(int64_t{1} << level);
    in_phase = threshold - std::abs(in_phase);
    quadrature = threshold - std::abs(quadrature);
  }
}

uint32_t scrambling_init(const Case& c) {
  return static_cast<uint32_t>((c["rnti"].integer() << 15) + c["data_scrambling_id"].integer());
}

void check_pusch(const Case& c) {
  const std::span<const cf32> re = c["re"].array<cf32>();
  const std::span<const uint8_t> owner = c["owner"].array<uint8_t>();
  const Field* const before_field = c.find("owner_rate_matched");
  const std::span<const uint8_t> before =
      before_field != nullptr ? before_field->array<uint8_t>() : owner;
  const int64_t qm = c["qam_order"].integer();
  const size_t width = 12 * static_cast<size_t>(c["carrier_n_rb"].integer());
  ASSERT_EQ(owner.size(), 14 * width);
  ASSERT_EQ(before.size(), owner.size());
  const std::vector<uint8_t> scrambled = c["scrambled"].unpack_bits();
  const std::vector<uint8_t> ul_sch = c["g_ul_sch"].unpack_bits();
  const std::vector<uint8_t> sequence = gold(scrambling_init(c), scrambled.size());

  const float dmrs_power = c["n_cdm_groups_no_data"].integer() == 2 ? 1.99526F : 1.0F;
  std::array<int64_t, 6> count{};
  std::vector<uint8_t> bits;
  bits.reserve(scrambled.size());
  size_t ul_sch_position = 0;
  size_t mismatches = 0;
  size_t next = 0;
  for (size_t i = 0; i < owner.size(); ++i) {
    ASSERT_LE(owner[i], kCsi2);
    ++count[owner[i]];
    if (owner[i] == kNone) {
      continue;
    }
    ASSERT_LT(next, re.size());
    const cf32 value = re[next++];
    if (owner[i] == kDmrs) {
      ASSERT_NEAR(std::norm(value), dmrs_power, 1e-4F);
      ASSERT_NE((c["dmrs_symbol_mask"].integer() >> (i / width)) & 1, 0);
    } else {
      const size_t first = bits.size();
      append_hard_bits(value, qm, bits);
      if (before[i] == kUlSch) {
        for (size_t j = first; j < bits.size() && owner[i] == kUlSch; ++j) {
          mismatches += (bits[j] ^ sequence[j]) != ul_sch[ul_sch_position + j - first] ? 1U : 0U;
        }
        ul_sch_position += bits.size() - first;
      }
    }
  }
  EXPECT_EQ(next, re.size());
  EXPECT_EQ(bits, scrambled);
  EXPECT_EQ(mismatches, 0U);
  EXPECT_EQ(ul_sch_position, ul_sch.size());
  EXPECT_EQ(count[kHarqAck], c["q_harq"].integer());
  EXPECT_EQ(count[kCsi1], c["q_csi1"].integer());
  if (before_field == nullptr) {
    EXPECT_EQ(count[kCsi2], c["q_csi2"].integer());
  }
  for (const auto& [part, symbols] : {std::pair{"g_harq", "q_harq"}, std::pair{"g_csi1", "q_csi1"},
                                      std::pair{"g_csi2", "q_csi2"}}) {
    const Field* const coded = c.find(part);
    EXPECT_EQ(coded == nullptr ? 0 : static_cast<int64_t>(coded->size()),
              qm * c[symbols].integer());
  }
}

TEST(UplinkVectors, Pusch) {
  size_t cases = 0;
  for (const char* name : {"uplink/pusch.vec", "uplink/pusch_uci.vec"}) {
    const VectorFile file = VectorFile::open(name);
    for (const Case& c : file.cases()) {
      SCOPED_TRACE(std::string(name) + " " + std::string(c.name()));
      check_pusch(c);
      ++cases;
    }
  }
  EXPECT_GT(cases, 60U);
}

TEST(UplinkVectors, UciMapping) {
  const VectorFile file = VectorFile::open("uplink/uci_mapping.vec");
  for (const Case& c : file.cases()) {
    SCOPED_TRACE(c.name());
    std::array<int64_t, 6> final{};
    std::array<int64_t, 6> rate_matched{};
    for (const uint8_t value : c["owner"].array<uint8_t>()) {
      ++final.at(value);
    }
    const int64_t harq_bits = c["harq_bits"].integer();
    const Field* const before = c.find("owner_rate_matched");
    EXPECT_EQ(before != nullptr, harq_bits == 1 || harq_bits == 2);
    for (const uint8_t value : (before != nullptr ? *before : c["owner"]).array<uint8_t>()) {
      ++rate_matched.at(value);
    }
    EXPECT_EQ(final[kNone], 0);
    EXPECT_EQ(final[kHarqAck], c["q_harq"].integer());
    EXPECT_EQ(final[kCsi1], c["q_csi1"].integer());
    EXPECT_EQ(rate_matched[kCsi2], c["q_csi2"].integer());
    EXPECT_EQ(rate_matched[kUlSch], c["n_ul_sch"].integer());
    if (const Field* const order = c.find("order"); order != nullptr) {
      EXPECT_EQ(order->array<int16_t>().size(), c["owner"].size());
    }
  }
}

TEST(UplinkVectors, Pucch) {
  const VectorFile file = VectorFile::open("uplink/pucch.vec");
  std::array<int, 3> formats{};
  for (const Case& c : file.cases()) {
    SCOPED_TRACE(c.name());
    const std::span<const cf32> re = c["re"].array<cf32>();
    for (const cf32 value : re) {
      ASSERT_NEAR(std::norm(value), 1.0F, 1e-5F);
    }
    const auto format = static_cast<size_t>(c.name()[1] - '0');
    ++formats.at(format);
    const auto symbols = static_cast<size_t>(c["n_symbols"].integer());
    if (format != 2) {
      EXPECT_EQ(re.size(), 12 * symbols);
      continue;
    }
    const std::vector<uint8_t> coded = c["coded"].unpack_bits();
    const std::vector<uint8_t> sequence = gold(scrambling_init(c), coded.size());
    EXPECT_EQ(coded.size(), 16 * symbols * static_cast<size_t>(c["n_rb"].integer()));
    std::vector<uint8_t> bits;
    for (size_t i = 0; i < re.size(); ++i) {
      if (i % 3 != 1) {
        append_hard_bits(re[i], 2, bits);
      }
    }
    ASSERT_EQ(bits.size(), coded.size());
    for (size_t i = 0; i < bits.size(); ++i) {
      bits[i] ^= sequence[i];
    }
    EXPECT_EQ(bits, coded);
  }
  // f0: SR alone, 6 HARQ-ACK values with and without SR, 3 hopping modes * 4 identities * 4 slots.
  EXPECT_EQ(formats[0], 1 + 6 * 2 + 3 * 4 * 4);
  // f1: every orthogonal sequence without (47) and with hopping (21), 6 bit values, 4 identities.
  EXPECT_EQ(formats[1], 47 + 21 + 6 + 4);
  EXPECT_EQ(formats[2], 10 * 2 + 3);
}

// One DFT bin of the first repetition, evaluated directly.
std::complex<double> bin(std::span<const cf32> samples, int64_t subcarrier) {
  const auto size = static_cast<int64_t>(samples.size());
  std::complex<double> sum = 0;
  for (int64_t n = 0; n < size; ++n) {
    const double angle = -2 * std::numbers::pi * static_cast<double>(subcarrier * n % size) /
                         static_cast<double>(size);
    sum += std::complex<double>(samples[static_cast<size_t>(n)]) * std::polar(1.0, angle);
  }
  return sum / static_cast<double>(size);
}

TEST(UplinkVectors, Prach) {
  const VectorFile file = VectorFile::open("uplink/prach.vec");
  size_t signals = 0;
  for (const Case& c : file.cases()) {
    SCOPED_TRACE(c.name());
    if (c.find("samples") == nullptr) {
      EXPECT_EQ(c["slot"].size(), c["start_sample"].size());
      continue;
    }
    ++signals;
    const std::span<const cf32> samples = c["samples"].array<cf32>();
    const auto cp = static_cast<size_t>(c["cp"].integer());
    const auto fft = static_cast<size_t>(c["sample_rate_hz"].integer() / 30000);
    ASSERT_EQ(samples.size(), cp + static_cast<size_t>(c["useful"].integer()));
    ASSERT_EQ((samples.size() - cp) % fft, 0U);
    for (size_t i = 0; i + fft < samples.size(); ++i) {
      ASSERT_EQ(samples[i], samples[i + fft]) << "sample " << i;
    }
    // 139 occupied subcarriers with unit amplitude and empty neighbours.
    const int64_t first = c["first_subcarrier"].integer();
    const std::span<const cf32> body = samples.subspan(cp, fft);
    for (const int64_t k : {0, 1, 69, 138}) {
      EXPECT_NEAR(std::abs(bin(body, first + k)), 1.0, 1e-5) << "k = " << k;
    }
    EXPECT_NEAR(std::abs(bin(body, first - 1)), 0.0, 1e-5);
    EXPECT_NEAR(std::abs(bin(body, first + 139)), 0.0, 1e-5);
  }
  EXPECT_EQ(signals, 11U);
}

}  // namespace
}  // namespace gstack::vectors
