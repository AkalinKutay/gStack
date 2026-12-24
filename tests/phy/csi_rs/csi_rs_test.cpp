#include "phy/downlink/csi_rs.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "common/rt/guard.h"
#include "tests/common/rt_guard/require.h"
#include "tests/phy/pdsch/grid_test_util.h"
#include "tests/phy/sequences/gold_reference.h"
#include "tests/vectors/io/vector_file.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {
namespace {

using test::count_written;
using test::untouched_grid;
using vectors::Case;
using vectors::VectorFile;

ConfigRequest make_cell(uint16_t offset_to_carrier, uint16_t n_rb) {
  ConfigRequest cell{};
  cell.offset_to_carrier = offset_to_carrier;
  cell.carrier_n_rb = n_rb;
  return cell;
}

CsiRsPdu make_trs() {
  return {.start_crb = 0,
          .n_rb = 51,
          .type = kCsiRsTracking,
          .row = 1,
          .freq_bitmap = 1,
          .l0 = 4,
          .l1 = 0,
          .cdm_type = kCdmNone,
          .density = kDensityThree,
          .scrambling_id = 41,
          .power_offset_db = 0};
}

CsiRsPdu make_cqi() {
  CsiRsPdu pdu = make_trs();
  pdu.type = kCsiRsNonZeroPower;
  pdu.row = 2;
  pdu.freq_bitmap = 1 << 3;
  pdu.l0 = 13;
  pdu.density = kDensityOne;
  return pdu;
}

SlotPoint slot_of(int64_t count) { return slot_point(count); }

// --- Vectors ----------------------------------------------------------------------------------

TEST(CsiRs, Vectors) {
  const VectorFile file = VectorFile::open("downlink/csi_rs.vec");
  EXPECT_EQ(file.cases().size(), 8U);
  for (const Case& c : file.cases()) {
    SCOPED_TRACE(std::string(c.name()));
    const auto value = [&c](const char* name) { return c[name].integer(); };
    const double density = c["density"].real();
    const auto n_rb = static_cast<uint16_t>(value("n_rb"));
    CsiRsPdu pdu{};
    pdu.start_crb = static_cast<uint16_t>(value("start_rb"));
    pdu.n_rb = static_cast<uint16_t>(value("n_rb_csi"));
    pdu.type = value("row") == 1 ? kCsiRsTracking : kCsiRsNonZeroPower;
    pdu.row = static_cast<uint8_t>(value("row"));
    pdu.freq_bitmap = static_cast<uint16_t>(value("freq_bitmap"));
    pdu.l0 = static_cast<uint8_t>(value("l0"));
    pdu.density = density > 2              ? kDensityThree
                  : density > 0.75         ? kDensityOne
                  : value("odd_prbs") != 0 ? kDensityHalfOdd
                                           : kDensityHalfEven;
    pdu.scrambling_id = static_cast<uint16_t>(value("scrambling_id"));
    pdu.power_offset_db = static_cast<float>(c["power_offset_db"].real());

    const auto generator =
        CsiRsGenerator::create(make_cell(static_cast<uint16_t>(value("offset_to_carrier")), n_rb));
    ASSERT_TRUE(generator);
    ResourceGrid grid(1, n_rb);
    {
      const rt::RtScope scope;
      ASSERT_TRUE(generator->write(slot_of(value("slot")), pdu, grid));
    }
    const std::span<const cf32> expected = c["grid"].array<cf32>();
    ASSERT_EQ(expected.size(), grid.n_subcarriers());
    double error = 0;
    for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
      for (size_t k = 0; k < grid.n_subcarriers(); ++k) {
        const cf32 reference =
            static_cast<int64_t>(l) == value("first_symbol") ? expected[k] : cf32{};
        error = std::max(error, static_cast<double>(std::abs(grid.symbol(0, l)[k] - reference)));
      }
    }
    EXPECT_LT(error, 1e-5);
  }
}

// --- Every place ------------------------------------------------------------------------------

// All bits of freq_bitmap, densities and symbols, against the formula of
// TS 38.211 V15.8.0 7.4.1.5.3 for one port: a_k = r(floor(n rho) + floor(k rho
// / 12)), k from CRB n on.
TEST(CsiRs, EveryPlace) {
  constexpr uint32_t kOffset = 3, kRbs = 51, kSlot = 13;
  const auto generator = CsiRsGenerator::create(make_cell(kOffset, kRbs));
  ASSERT_TRUE(generator);
  size_t resources = 0;
  for (const uint8_t density : {kDensityHalfEven, kDensityHalfOdd, kDensityOne, kDensityThree}) {
    for (uint32_t bit = 0; bit < (density == kDensityThree ? 4U : 12U); ++bit) {
      for (uint8_t l0 = 0; l0 < kSymbolsPerSlot; ++l0) {
        for (const auto& [start, size] :
             {std::pair{3U, 51U}, std::pair{8U, 1U}, std::pair{9U, 1U}, std::pair{9U, 24U}}) {
          CsiRsPdu pdu = density == kDensityThree ? make_trs() : make_cqi();
          pdu.density = density;
          pdu.start_crb = static_cast<uint16_t>(start);
          pdu.n_rb = static_cast<uint16_t>(size);
          pdu.freq_bitmap = static_cast<uint16_t>(1U << bit);
          pdu.l0 = l0;
          pdu.scrambling_id = static_cast<uint16_t>(1023 - 7 * bit);
          pdu.power_offset_db = -3;
          ResourceGrid grid = untouched_grid(kRbs);
          ASSERT_TRUE(generator->write(slot_of(kSlot), pdu, grid));
          ++resources;

          const uint64_t id = pdu.scrambling_id;
          const uint64_t c_init =
              (((uint64_t{14} * kSlot + l0 + 1) * (2 * id + 1) << 10) + id) % (uint64_t{1} << 31);
          const std::vector<uint8_t> c =
              gold_reference(static_cast<uint32_t>(c_init), 0, size_t{6} * (kOffset + kRbs));
          const double amplitude = std::pow(10.0, -0.15) / std::sqrt(2.0);
          size_t written = 0;
          for (uint32_t n = start; n < start + size; ++n) {
            const uint32_t twice_rho = density == kDensityThree ? 6
                                       : density == kDensityOne ? 2
                                                                : 1;
            if (twice_rho == 1 && n % 2 != (density == kDensityHalfOdd ? 1U : 0U)) {
              continue;
            }
            for (uint32_t k = bit; k < (twice_rho == 6 ? 12U : bit + 1); k += 4) {
              const size_t m = n * twice_rho / 2 + k * twice_rho / 24;
              const cf32 x = grid.symbol(0, l0)[size_t{12} * (n - kOffset) + k];
              ASSERT_NEAR(x.real(), amplitude * (1 - 2 * c.at(2 * m)), 1e-6);
              ASSERT_NEAR(x.imag(), amplitude * (1 - 2 * c.at(2 * m + 1)), 1e-6);
              ++written;
            }
          }
          ASSERT_EQ(count_written(grid), written);
        }
      }
    }
  }
  EXPECT_EQ(resources, size_t{3 * 12 + 4} * 14 * 4);
}

// --- Validity ---------------------------------------------------------------------------------

struct Change {
  const char* what;
  std::function<void(CsiRsPdu&)> apply;
};

TEST(CsiRs, InvalidPdus) {
  const auto generator = CsiRsGenerator::create(make_cell(2, 51));
  ASSERT_TRUE(generator);
  const auto is_sent = [&](const CsiRsPdu& pdu) {
    ResourceGrid grid = untouched_grid(51);
    const bool sent = generator->write(slot_of(0), pdu, grid);
    EXPECT_EQ(count_written(grid) != 0, sent);
    return sent;
  };
  CsiRsPdu trs = make_trs();
  trs.start_crb = 2;
  CsiRsPdu cqi = make_cqi();
  cqi.start_crb = 2;
  ASSERT_TRUE(is_sent(trs));
  ASSERT_TRUE(is_sent(cqi));
  const std::vector<Change> both = {
      {"no bit", [](CsiRsPdu& p) { p.freq_bitmap = 0; }},
      {"two bits", [](CsiRsPdu& p) { p.freq_bitmap = 3; }},
      {"row 3", [](CsiRsPdu& p) { p.row = 3; }},
      {"CDM", [](CsiRsPdu& p) { p.cdm_type = kCdmFd2; }},
      {"symbol", [](CsiRsPdu& p) { p.l0 = 14; }},
      {"scramblingID", [](CsiRsPdu& p) { p.scrambling_id = 1024; }},
      {"no RB", [](CsiRsPdu& p) { p.n_rb = 0; }},
      {"power offset",
       [](CsiRsPdu& p) { p.power_offset_db = std::numeric_limits<float>::quiet_NaN(); }},
      {"infinite power",
       [](CsiRsPdu& p) { p.power_offset_db = std::numeric_limits<float>::infinity(); }},
      {"RBs before the carrier", [](CsiRsPdu& p) { p.start_crb = 1; }},
      {"RBs behind the carrier", [](CsiRsPdu& p) { p.start_crb = 3; }},
      {"type", [](CsiRsPdu& p) { p.type = 3; }},
      {"density", [](CsiRsPdu& p) { p.density = 4; }},
  };
  for (const Change& change : both) {
    for (CsiRsPdu pdu : {trs, cqi}) {
      change.apply(pdu);
      EXPECT_FALSE(is_sent(pdu)) << change.what << ", row " << int{pdu.row};
    }
  }
  trs.density = kDensityOne;
  EXPECT_FALSE(is_sent(trs));
  trs.density = kDensityThree;
  trs.freq_bitmap = 1 << 4;
  EXPECT_FALSE(is_sent(trs));
  cqi.density = kDensityThree;
  EXPECT_FALSE(is_sent(cqi));
  cqi.density = kDensityOne;
  cqi.freq_bitmap = 1 << 12;
  EXPECT_FALSE(is_sent(cqi));
  cqi.freq_bitmap = 1;
  cqi.type = kCsiRsTracking;
  EXPECT_FALSE(is_sent(cqi));
}

// CSI-IM and ZP CSI-RS are gaps in the PDSCH, whatever their row.
TEST(CsiRs, ZeroPowerSendsNothing) {
  const auto generator = CsiRsGenerator::create(make_cell(0, 51));
  ASSERT_TRUE(generator);
  CsiRsPdu pdu = make_cqi();
  pdu.type = kCsiRsZeroPower;
  pdu.row = 4;
  pdu.freq_bitmap = 1;
  pdu.cdm_type = kCdmFd2;
  ResourceGrid grid = untouched_grid(51);
  EXPECT_TRUE(generator->write(slot_of(0), pdu, grid));
  EXPECT_EQ(count_written(grid), 0U);
}

// --- Periodic resources -----------------------------------------------------------------------

// The TRS of phy.md 2.4, two slots with two symbols each every 40 slots, and a
// CQI resource.
ConfigRequest make_periodic_cell() {
  ConfigRequest cell = make_cell(0, 51);
  for (const uint16_t slot : {uint16_t{5}, uint16_t{6}}) {
    for (const uint8_t l0 : {uint8_t{4}, uint8_t{8}}) {
      CsiRsPdu trs = make_trs();
      trs.l0 = l0;
      cell.periodic_csi_rs.push_back({.pdu = trs, .period_slots = 40, .offset_slots = slot});
    }
  }
  cell.periodic_csi_rs.push_back({.pdu = make_cqi(), .period_slots = 80, .offset_slots = 63});
  return cell;
}

TEST(CsiRs, PeriodicResourcesOfEverySlot) {
  const auto generator = CsiRsGenerator::create(make_periodic_cell());
  ASSERT_TRUE(generator);
  ResourceGrid grid(1, 51);
  ResourceGrid expected(1, 51);
  constexpr int64_t kSlots = kFrames * kSlotsPerFrame;
  size_t trs_slots = 0;
  size_t cqi_slots = 0;
  for (int64_t count = 0; count < kSlots + 100; ++count) {  // beyond the wrap of the SFN
    const SlotPoint slot = slot_of(count);
    grid.clear();
    {
      const rt::RtScope scope;
      generator->write_periodic(slot, grid);
    }
    expected.clear();
    const int64_t in_period = count % kSlots;
    if (in_period % 40 == 5 || in_period % 40 == 6) {
      ++trs_slots;
      for (const uint8_t l0 : {uint8_t{4}, uint8_t{8}}) {
        CsiRsPdu trs = make_trs();
        trs.l0 = l0;
        ASSERT_TRUE(generator->write(slot, trs, expected));
      }
    }
    if (in_period % 80 == 63) {
      ++cqi_slots;
      ASSERT_TRUE(generator->write(slot, make_cqi(), expected));
    }
    for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
      ASSERT_TRUE(std::ranges::equal(grid.symbol(0, l), expected.symbol(0, l)))
          << "slot " << count << " symbol " << l;
    }
  }
  EXPECT_EQ(trs_slots, 2U * 512 + 6);  // 100 slots more: 5, 6, 45, 46, 85, 86
  EXPECT_EQ(cqi_slots, 256U + 1);
}

TEST(CsiRs, InvalidConfigurations) {
  EXPECT_TRUE(CsiRsGenerator::create(make_periodic_cell()));
  EXPECT_TRUE(CsiRsGenerator::create(make_cell(0, 106)));
  EXPECT_FALSE(CsiRsGenerator::create(make_cell(0, 107)));
  const auto with = [](CsiRsPdu pdu, uint16_t period, uint16_t offset) {
    ConfigRequest cell = make_periodic_cell();
    cell.periodic_csi_rs.push_back({.pdu = pdu, .period_slots = period, .offset_slots = offset});
    return CsiRsGenerator::create(cell).has_value();
  };
  // CSI-ResourcePeriodicityAndOffset, TS 38.331 6.3.2.
  size_t periods = 0;
  for (uint16_t period = 0; period <= 700; ++period) {
    periods += with(make_cqi(), period, 0) ? 1U : 0U;
  }
  EXPECT_EQ(periods, 13U);
  EXPECT_TRUE(with(make_cqi(), 640, 639));
  EXPECT_FALSE(with(make_cqi(), 40, 40));
  CsiRsPdu pdu = make_cqi();
  pdu.row = 3;
  EXPECT_FALSE(with(pdu, 40, 0));
  pdu.type = kCsiRsZeroPower;
  EXPECT_TRUE(with(pdu, 40, 0));
}

}  // namespace
}  // namespace gstack::phy
