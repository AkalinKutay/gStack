// All PUCCHs of tests/vectors/uplink/pucch.vec (T3), which come from an independent model of the
// UE. They pass through a channel with a delay and little noise, and the receiver has to return
// the bits that the model sent. The transmitter of the other tests has to make the same signals.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "tests/common/rt_guard/require.h"
#include "tests/phy/pucch/pucch_simulation.h"
#include "tests/vectors/io/vector_file.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {
namespace {

using vectors::Case;
using vectors::VectorFile;

constexpr uint16_t kCarrierRbs = 116;  // the vectors go up to CRB 115

struct Vector {
  PucchPdu pdu{};
  uint16_t offset_to_carrier = 0;
  uint32_t slot = 0;
  test::Uci uci;
  std::vector<cf32> elements;  // [symbol][subcarrier]
};

std::vector<uint8_t> bits_of(const Case& c, const char* name) {
  const vectors::Field* const field = c.find(name);
  return field == nullptr ? std::vector<uint8_t>{} : field->unpack_bits();
}

Vector read(const Case& c) {
  Vector v;
  const auto field = [&](const char* name) { return c[name].integer(); };
  PucchPdu& pdu = v.pdu;
  pdu.handle = 77;
  pdu.format = static_cast<uint8_t>(c.name()[1] - '0');
  pdu.bwp_size = kCarrierRbs;
  pdu.start_symbol = static_cast<uint8_t>(field("start_symbol"));
  pdu.n_symbols = static_cast<uint8_t>(field("n_symbols"));
  v.slot = static_cast<uint32_t>(field("slot"));
  const std::span<const cf32> re = c["re"].array<cf32>();
  v.elements.assign(re.begin(), re.end());
  if (pdu.format == 2) {
    const std::span<const uint16_t> crb = c["crb"].array<uint16_t>();
    // The sequences count from CRB 0, the grid from the start of the carrier.
    v.offset_to_carrier = std::min<uint16_t>(2, std::min(crb[0], crb[crb.size() - 1]));
    pdu.bwp_start_crb = v.offset_to_carrier;
    pdu.bwp_size = static_cast<uint16_t>(kCarrierRbs - v.offset_to_carrier);
    pdu.start_prb = static_cast<uint16_t>(crb[0] - v.offset_to_carrier);
    pdu.n_rb = static_cast<uint16_t>(field("n_rb"));
    pdu.freq_hopping = crb.size() == 2 && crb[1] != crb[0];
    pdu.second_hop_prb = static_cast<uint16_t>(crb[crb.size() - 1] - v.offset_to_carrier);
    pdu.rnti = static_cast<uint16_t>(field("rnti"));
    pdu.data_scrambling_id = static_cast<uint16_t>(field("data_scrambling_id"));
    pdu.dmrs_scrambling_id = static_cast<uint16_t>(field("dmrs_scrambling_id"));
    pdu.harq_bits = static_cast<uint16_t>(field("harq_bits"));
    pdu.sr_bits = static_cast<uint8_t>(field("sr_bits"));
    pdu.csi1_bits = static_cast<uint16_t>(field("csi1_bits"));
    const std::vector<uint8_t> uci = bits_of(c, "uci");
    const auto sr = uci.begin() + pdu.harq_bits;
    v.uci.harq.assign(uci.begin(), sr);
    v.uci.sr.assign(sr, sr + pdu.sr_bits);
    v.uci.csi1.assign(sr + pdu.sr_bits, uci.end());
    return v;
  }
  pdu.start_prb = 40;
  pdu.second_hop_prb = 5;
  pdu.n_rb = 1;
  pdu.freq_hopping = field("freq_hopping") != 0;
  pdu.group_hopping = static_cast<uint8_t>(field("group_hopping"));
  pdu.hopping_id = static_cast<uint16_t>(field("hopping_id"));
  pdu.initial_cyclic_shift = static_cast<uint8_t>(field("initial_cyclic_shift"));
  if (pdu.format == 0) {
    v.uci.harq = bits_of(c, "harq");
    v.uci.positive_sr = field("positive_sr") != 0;
    pdu.sr_bits = v.uci.positive_sr ? 1 : 0;
  } else {
    pdu.occ_index = static_cast<uint8_t>(field("occ_index"));
    v.uci.harq = bits_of(c, "bits");
  }
  pdu.harq_bits = static_cast<uint16_t>(v.uci.harq.size());
  return v;
}

std::vector<Vector> read_all() {
  const VectorFile file = VectorFile::open("uplink/pucch.vec");
  std::vector<Vector> vectors;
  for (const Case& c : file.cases()) {
    vectors.push_back(read(c));
  }
  return vectors;
}

// A delay and a phase that differ between the antennas, a level of its own and 30 dB SNR.
void put(const Vector& v, std::mt19937_64& random, ResourceGrid& grid) {
  constexpr double kLevel = 1e-3;
  for (size_t a = 0; a < grid.n_antennas(); ++a) {
    for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
      for (cf32& value : grid.symbol(a, l)) {
        value = cf32(test::complex_normal(random, 1e-3 * kLevel * kLevel));
      }
    }
    const double turn = -2 * std::numbers::pi * test::kSubcarrierHz * 300e-9;
    const size_t width = v.elements.size() / v.pdu.n_symbols;
    for (size_t l = 0; l < v.pdu.n_symbols; ++l) {
      const size_t first = (test::first_crb_of(v.pdu, l) - v.offset_to_carrier) * kSubcarriersPerRb;
      const std::span<cf32> to = grid.symbol(a, v.pdu.start_symbol + l).subspan(first, width);
      for (size_t k = 0; k < width; ++k) {
        const double phase = turn * static_cast<double>(first + k) + 1.0 + static_cast<double>(a);
        to[k] += cf32(std::polar(kLevel, phase) * test::cf64(v.elements[l * width + k]));
      }
    }
  }
}

TEST(PucchVectors, TransmitterOfTheTestsMakesThem) {
  size_t formats[3] = {};
  for (const Vector& v : read_all()) {
    const std::vector<test::SymbolElements> sent = test::transmit(v.pdu, v.slot, v.uci);
    ASSERT_EQ(sent.size(), v.pdu.n_symbols);
    const size_t width = v.elements.size() / sent.size();
    for (size_t l = 0; l < sent.size(); ++l) {
      ASSERT_EQ(sent[l].values.size(), width);
      for (size_t k = 0; k < width; ++k) {
        ASSERT_LT(std::abs(sent[l].values[k] - v.elements[l * width + k]), 1e-5F)
            << "format " << int{v.pdu.format} << " symbol " << l << " subcarrier " << k;
      }
    }
    ++formats[v.pdu.format];
  }
  EXPECT_EQ(formats[0], 61U);
  EXPECT_EQ(formats[1], 78U);
  EXPECT_EQ(formats[2], 23U);
}

class PucchVectorsRx : public testing::TestWithParam<size_t> {};
INSTANTIATE_TEST_SUITE_P(Phy, PucchVectorsRx, testing::Values(1, 2));

TEST_P(PucchVectorsRx, AllBitsArrive) {
  std::mt19937_64 random(3);
  ResourceGrid grid(GetParam(), kCarrierRbs);
  PucchReceiver& receiver = test::shared_receiver();
  const VectorFile file = VectorFile::open("uplink/pucch.vec");
  for (const Case& c : file.cases()) {
    SCOPED_TRACE(std::string(c.name()));
    const Vector v = read(c);
    put(v, random, grid);
    ASSERT_TRUE(is_valid(v.pdu, v.offset_to_carrier, kCarrierRbs));
    UciEntry entry{};
    {
      const rt::RtScope scope;
      receiver.start(grid, v.offset_to_carrier, {0, 0, static_cast<uint8_t>(v.slot)}, {&v.pdu, 1});
      entry = receiver.receive(0);
    }
    EXPECT_EQ(entry.handle, 77U);
    EXPECT_EQ(static_cast<int>(entry.source), v.pdu.format);
    EXPECT_EQ(test::payload_bits(entry, entry.harq), v.uci.harq);
    const std::vector<uint8_t> sr = v.pdu.format == 2   ? v.uci.sr
                                    : v.uci.positive_sr ? std::vector<uint8_t>{1}
                                                        : std::vector<uint8_t>{};
    EXPECT_EQ(test::payload_bits(entry, entry.sr), sr);
    EXPECT_EQ(test::payload_bits(entry, entry.csi1), v.uci.csi1);
    const CrcStatus crc = v.uci.size() >= 12 ? CrcStatus::Ok : CrcStatus::NotPresent;
    for (const UciPart* part : {&entry.harq, &entry.sr, &entry.csi1}) {
      if (part->n_bits != 0) {
        EXPECT_EQ(part->detection.state, DetState::Present);
        EXPECT_GT(part->detection.margin_db, 0);
        EXPECT_EQ(part->crc, crc);
      }
    }
    EXPECT_EQ(entry.csi2.n_bits, 0);
    // 30 dB SNR; the level is -60 dBFS per element. One symbol of format 0 has 10 values with
    // noise per antenna, which is known to 1.4 dB from them, and the curvature that the delay
    // gives to the signal adds 1.6 dB. Few DM-RS of format 2 are not better.
    EXPECT_NEAR(static_cast<double>(entry.sinr_db), 30, v.pdu.format == 1 ? 3 : 6);
    EXPECT_NEAR(static_cast<double>(entry.rssi_dbfs), -60 + 10 * std::log10(12.0 * v.pdu.n_rb),
                0.3);
    EXPECT_NEAR(entry.timing_offset_ns, 300, 60);
  }
}

}  // namespace
}  // namespace gstack::phy
