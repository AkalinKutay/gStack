#include "phy/downlink/ssb.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "common/rt/guard.h"
#include "phy/crc/polynomial.h"
#include "phy/polar/polar_scl.h"
#include "tests/common/rt_guard/require.h"
#include "tests/phy/sequences/gold_reference.h"
#include "tests/vectors/io/vector_file.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {
namespace {

using vectors::Case;
using vectors::VectorFile;

constexpr uint32_t kCenter = 640000;
// scs30or120, k_SSB = 0, pos2, CORESET 0 index 12, searchSpaceZero 0, notBarred, allowed: the bits
// 0 000000 1 0000 0 1100 0000 1 0 0 of TS 38.331 V17.18.0 6.2.2.
constexpr uint32_t kMib = 0b0000'0001'0000'0110'0000'0100;

constexpr uint32_t with_coreset0(uint32_t mib, uint32_t index) {
  return (mib & ~(0xFU << 7)) | index << 7;
}

// A cell whose SSB starts k_ssb / 2 subcarriers above the first one of CRB ssb_rb. CORESET 0 lies
// 12, 14 or 16 RBs below, index 10 to 12 of TS 38.213 V17.14.0 Table 13-4: as low as the carrier
// allows.
ConfigRequest make_cell(uint16_t n_id, uint16_t n_rb, uint16_t offset_to_carrier, uint32_t ssb_rb,
                        uint8_t k_ssb) {
  ConfigRequest cell{};
  cell.phys_cell_id = n_id;
  cell.dl_carrier_center_arfcn = kCenter;
  cell.offset_to_carrier = offset_to_carrier;
  cell.carrier_n_rb = n_rb;
  cell.scs_mu = 1;
  cell.dmrs_type_a_position = 2;
  const uint32_t point_a = kCenter - 2 * (12U * offset_to_carrier + 6U * n_rb);
  cell.dl_point_a_arfcn = point_a;
  cell.ssb_arfcn = point_a + 24 * ssb_rb + k_ssb + 240;
  uint32_t coreset0 = 12;
  while (coreset0 > 10 && offset_to_carrier + 12 + 2 * (coreset0 - 10) > ssb_rb) {
    --coreset0;
  }
  cell.ssb = {.period_ms = 20,
              .position_bitmap = 0x80,
              .half_frame = 0,
              .offset_to_point_a = static_cast<uint16_t>(2 * ssb_rb),
              .k_ssb = k_ssb,
              .mib = with_coreset0(kMib, coreset0) | (k_ssb & 0xFU) << 12,
              .pss_offset_db = 0};
  return cell;
}

uint32_t to_word(const std::vector<uint8_t>& bits) {
  uint32_t word = 0;
  for (const uint8_t bit : bits) {
    word = word << 1 | bit;
  }
  return word;
}

SsbEncoder encoder_of(const ConfigRequest& cell) {
  std::optional<SsbEncoder> encoder = SsbEncoder::create(cell);
  if (!encoder) {
    throw std::logic_error("the cell is not valid");
  }
  return *encoder;
}

void encode(const SsbEncoder& encoder, SlotPoint slot, uint32_t mib, ResourceGrid& grid) {
  const rt::RtScope scope;
  encoder.encode(slot, mib, grid);
}

// Largest distance to the reference; every element of the slot that it does not list must be zero.
double grid_error(const ResourceGrid& grid, std::span<const cf32> expected, size_t first_symbol,
                  size_t first_subcarrier, size_t width) {
  double error = 0;
  for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
    const std::span<const cf32> symbol = grid.symbol(0, l);
    for (size_t k = 0; k < symbol.size(); ++k) {
      const bool listed = l >= first_symbol && l < first_symbol + expected.size() / width &&
                          k >= first_subcarrier && k < first_subcarrier + width;
      const cf32 reference =
          listed ? expected[(l - first_symbol) * width + k - first_subcarrier] : cf32{};
      error = std::max(error, static_cast<double>(std::abs(symbol[k] - reference)));
    }
  }
  return error;
}

TEST(SsbVectors, Blocks) {
  const VectorFile file = VectorFile::open("downlink/ssb.vec");
  size_t cases = 0;
  for (const Case& c : file.cases()) {
    if (c.find("block") == nullptr) {
      continue;
    }
    SCOPED_TRACE(std::string(c.name()));
    const auto index = static_cast<uint32_t>(c["block_index"].integer());
    const auto half_frame = static_cast<uint32_t>(c["half_frame"].integer());
    const auto k_ssb = static_cast<uint8_t>(c["k_ssb"].integer());
    constexpr size_t kSsbRb = 30;
    ConfigRequest cell =
        make_cell(static_cast<uint16_t>(c["n_id"].integer()), 106, 0, kSsbRb, k_ssb);
    // Every frame may have the block: the SFN of the case has to.
    cell.ssb.period_ms = 10;
    cell.ssb.half_frame = static_cast<uint8_t>(half_frame);
    cell.ssb.position_bitmap = static_cast<uint8_t>(0x80 >> index);
    cell.ssb.pss_offset_db = static_cast<float>(c["pss_offset_db"].real());
    const SsbEncoder encoder = encoder_of(cell);

    // TS 38.213 V17.14.0 4.1, case C.
    const SlotPoint slot = {.hsfn = 0,
                            .sfn = static_cast<uint16_t>(c["sfn"].integer()),
                            .slot = static_cast<uint8_t>(10 * half_frame + index / 2)};
    EXPECT_EQ(encoder.blocks(slot), 1U << index);
    ResourceGrid grid(1, 106);
    encode(encoder, slot, to_word(c["mib"].unpack_bits()), grid);
    EXPECT_LT(grid_error(grid, c["block"].array<cf32>(), index % 2 == 0 ? 2 : 8,
                         kSsbRb * 12 + k_ssb / 2U, 240),
              1e-5);
    ++cases;
  }
  EXPECT_EQ(cases, 7U);
}

TEST(SsbVectors, Carriers) {
  const VectorFile file = VectorFile::open("downlink/ssb.vec");
  size_t cases = 0;
  for (const Case& c : file.cases()) {
    if (c.find("grid") == nullptr) {
      continue;
    }
    SCOPED_TRACE(std::string(c.name()));
    const auto index = static_cast<uint32_t>(c["block_index"].integer());
    const auto n_rb = static_cast<uint16_t>(c["n_rb"].integer());
    ConfigRequest cell = make_cell(static_cast<uint16_t>(c["n_id"].integer()), n_rb,
                                   static_cast<uint16_t>(c["offset_to_carrier"].integer()),
                                   static_cast<uint32_t>(c["offset_to_point_a"].integer()) / 2,
                                   static_cast<uint8_t>(c["k_ssb"].integer()));
    cell.ssb.position_bitmap = static_cast<uint8_t>(0x80 >> index);
    cell.ssb.pss_offset_db = static_cast<float>(c["pss_offset_db"].real());
    const SsbEncoder encoder = encoder_of(cell);
    const SlotPoint slot = {.hsfn = 0,
                            .sfn = static_cast<uint16_t>(c["sfn"].integer()),
                            .slot = static_cast<uint8_t>(index / 2)};
    ResourceGrid grid(1, n_rb);
    // The MIBs of the vectors are random bits, so they cannot be the one of the configuration.
    encode(encoder, slot, to_word(c["mib"].unpack_bits()), grid);
    EXPECT_LT(grid_error(grid, c["grid"].array<cf32>(),
                         static_cast<size_t>(c["first_symbol"].integer()), 0, size_t{12} * n_rb),
              1e-5);
    ++cases;
  }
  EXPECT_EQ(cases, 5U);
}

// The 432 PBCH elements of block 0 in the order of TS 38.211 V17.11.0 7.4.3.1.3.
std::vector<std::pair<size_t, size_t>> pbch_elements(uint32_t n_id) {
  std::vector<std::pair<size_t, size_t>> elements;
  for (size_t l = 1; l <= 3; ++l) {
    for (size_t k = 0; k < 240; ++k) {
      if ((l != 2 || k < 48 || k >= 192) && k % 4 != n_id % 4) {
        elements.emplace_back(l, k);
      }
    }
  }
  return elements;
}

// All 10 bits of the SFN and the half frame bit in all frames, read back from the grid.
TEST(SsbVectors, EveryFrame) {
  const VectorFile file = VectorFile::open("downlink/ssb.vec");
  const auto decoder = std::make_unique<PolarSclDecoder>();
  PolarCode code;
  ASSERT_TRUE(make_polar_code(polar_dl_params(56, 864), code));
  size_t cases = 0;
  for (const Case& c : file.cases()) {
    if (c.name().substr(0, 8) != "all_sfn/") {
      continue;
    }
    SCOPED_TRACE(std::string(c.name()));
    const auto n_id = static_cast<uint32_t>(c["n_id"].integer());
    constexpr size_t kSsbRb = 16;
    ConfigRequest cell = make_cell(static_cast<uint16_t>(n_id), 51, 0, kSsbRb,
                                   static_cast<uint8_t>(c["k_ssb"].integer()));
    cell.ssb.period_ms = 5;
    const SsbEncoder encoder = encoder_of(cell);
    const uint32_t mib = to_word(c["mib"].unpack_bits());
    const std::vector<std::pair<size_t, size_t>> elements = pbch_elements(n_id);
    const std::vector<uint8_t> scrambling = gold_reference(n_id, 0, 864);
    const std::span<const uint8_t> expected = c["c"].packed_bits();
    ASSERT_EQ(expected.size(), 1024U * 2 * 7);

    ResourceGrid grid(1, 51);
    size_t wrong = 0;
    for (uint32_t frame = 0; frame < 1024; ++frame) {
      for (uint32_t half_frame = 0; half_frame < 2; ++half_frame) {
        encode(encoder,
               {.hsfn = 0,
                .sfn = static_cast<uint16_t>(frame),
                .slot = static_cast<uint8_t>(10 * half_frame)},
               mib, grid);
        std::array<int8_t, 864> llr{};
        for (size_t i = 0; i < elements.size(); ++i) {
          const auto [l, k] = elements[i];
          const cf32 y =
              grid.symbol(0, 2 + l)[kSsbRb * 12 + static_cast<size_t>(cell.ssb.k_ssb) / 2 + k];
          const float signs[2] = {y.real(), y.imag()};
          for (size_t axis = 0; axis < 2; ++axis) {
            const bool one = (signs[axis] < 0) != (scrambling[2 * i + axis] != 0);
            llr[2 * i + axis] = one ? int8_t{-10} : int8_t{10};
          }
        }
        std::array<uint8_t, 7> decoded{};
        const bool ok = decoder->decode(code, llr.data(), CrcType::Crc24C, 0, decoded.data());
        const auto reference = expected.subspan(size_t{2 * frame + half_frame} * 7, 7);
        wrong += ok && std::equal(decoded.begin(), decoded.end(), reference.begin()) ? 0U : 1U;
      }
    }
    EXPECT_EQ(wrong, 0U);
    ++cases;
  }
  EXPECT_EQ(cases, 2U);
}

TEST(SsbSchedule, FollowsPeriodHalfFrameAndBitmap) {
  struct Setting {
    uint8_t period_ms, half_frame, bitmap;
  };
  constexpr Setting kSettings[] = {{20, 0, 0x80}, {20, 1, 0x80}, {5, 1, 0xC1},  {10, 1, 0xFF},
                                   {40, 0, 0x24}, {80, 1, 0x01}, {160, 0, 0x90}};
  for (const Setting& setting : kSettings) {
    SCOPED_TRACE(int{setting.period_ms});
    ConfigRequest cell = make_cell(1, 51, 0, 16, 0);
    cell.ssb.period_ms = setting.period_ms;
    cell.ssb.half_frame = setting.half_frame;
    cell.ssb.position_bitmap = setting.bitmap;
    const SsbEncoder encoder = encoder_of(cell);
    size_t wrong = 0;
    for (int64_t count = 0; count < kSlotsPerFrame * kFrames; ++count) {
      const SlotPoint slot = slot_point(count);
      // Milliseconds since the last half frame with blocks began.
      const uint32_t start = setting.period_ms == 5 ? 0 : 5U * setting.half_frame;
      const uint32_t phase =
          (10U * slot.sfn + slot.slot / 2U + setting.period_ms - start) % setting.period_ms;
      uint32_t expected = 0;
      if (phase < 5) {
        const uint32_t half_frame_slot = slot.slot % 10U;
        for (uint32_t i = 0; i < 8; ++i) {
          // First symbols {2, 8} + 14 n, counted from the start of the half frame.
          const uint32_t first = (i % 2 == 0 ? 2 : 8) + 14 * (i / 2);
          if (first / 14 == half_frame_slot && (setting.bitmap & 0x80 >> i) != 0) {
            expected |= 1U << i;
          }
        }
      }
      wrong += encoder.blocks(slot) == expected ? 0U : 1U;
    }
    EXPECT_EQ(wrong, 0U);
  }
}

TEST(SsbSchedule, OtherSlotsStayEmpty) {
  const SsbEncoder encoder = encoder_of(make_cell(1, 51, 0, 16, 0));
  ResourceGrid grid(1, 51);
  for (const SlotPoint slot :
       {SlotPoint{.hsfn = 0, .sfn = 0, .slot = 1}, SlotPoint{.hsfn = 0, .sfn = 0, .slot = 10},
        SlotPoint{.hsfn = 0, .sfn = 1, .slot = 0}}) {
    encode(encoder, slot, kMib, grid);
  }
  EXPECT_EQ(grid_error(grid, {}, 0, 0, 1), 0);
}

// phy.md 2.1: all ten bits of the SFN come from L1, whatever L2 leaves in its field.
TEST(SsbSchedule, SfnFieldOfTheMibIsOverwritten) {
  const SsbEncoder encoder = encoder_of(make_cell(7, 51, 0, 16, 0));
  constexpr uint32_t kSfnField = 0x7E0000;  // a_1 to a_6
  for (const uint16_t sfn : {uint16_t{0}, uint16_t{340}, uint16_t{1022}}) {
    const SlotPoint slot = {.hsfn = 0, .sfn = sfn, .slot = 0};
    ResourceGrid empty_field(1, 51);
    encode(encoder, slot, kMib, empty_field);
    ResourceGrid full_field(1, 51);
    encode(encoder, slot, kMib | kSfnField, full_field);
    for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
      EXPECT_TRUE(std::ranges::equal(empty_field.symbol(0, l), full_field.symbol(0, l)))
          << sfn << ", symbol " << l;
    }
  }
}

// Two blocks in one slot have the same payload but another scrambling and DM-RS each.
TEST(SsbSchedule, TwoBlocksInOneSlot) {
  ConfigRequest cell = make_cell(7, 51, 0, 16, 0);
  cell.ssb.position_bitmap = 0xC0;
  ResourceGrid both(1, 51);
  encode(encoder_of(cell), {}, kMib, both);
  ResourceGrid sum(1, 51);
  for (const uint8_t bitmap : {uint8_t{0x80}, uint8_t{0x40}}) {
    cell.ssb.position_bitmap = bitmap;
    encode(encoder_of(cell), {}, kMib, sum);
  }
  for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
    EXPECT_TRUE(std::ranges::equal(both.symbol(0, l), sum.symbol(0, l))) << l;
    const bool in_block = (l >= 2 && l < 6) || (l >= 8 && l < 12);
    EXPECT_EQ(std::ranges::any_of(both.symbol(0, l), [](cf32 x) { return x != cf32{}; }), in_block)
        << l;
  }
}

// PSS over SSS: 3 dB are a factor of 10^(3/20) = 1.41254 of the amplitude.
TEST(SsbPower, OnlyThePssIsBoosted) {
  ConfigRequest cell = make_cell(7, 51, 0, 16, 0);
  cell.ssb.pss_offset_db = 3;
  ResourceGrid grid(1, 51);
  encode(encoder_of(cell), {}, kMib, grid);
  for (size_t l = 2; l < 6; ++l) {
    for (const cf32 x : grid.symbol(0, l)) {
      if (x != cf32{}) {
        ASSERT_NEAR(std::abs(x), l == 2 ? 1.41254 : 1.0, 1e-5) << l;
      }
    }
  }
}

TEST(SsbMib, HasToDescribeTheCell) {
  // phy.md 1.3: center 632628, 20 MHz, GSCN 7839; k_SSB = 0; indices 11 and 12 are valid.
  ConfigRequest cell = make_cell(1, 51, 0, 16, 0);
  const SsbEncoder encoder = encoder_of(cell);
  const auto accepts = [&encoder](uint32_t mib) {
    const rt::RtScope scope;
    return encoder.accepts(mib);
  };
  EXPECT_TRUE(accepts(kMib));
  EXPECT_TRUE(accepts(kMib | 0x7E0000));          // systemFrameNumber
  EXPECT_TRUE(accepts(kMib ^ 0b0000'0111'1111));  // searchSpaceZero to spare
  EXPECT_FALSE(accepts(kMib | 1U << 24));         // more than 24 bits
  EXPECT_FALSE(accepts(kMib | 1U << 23));         // messageClassExtension
  EXPECT_FALSE(accepts(kMib & ~(1U << 16)));      // scs15or60
  EXPECT_FALSE(accepts(kMib | 1U << 12));         // ssb-SubcarrierOffset 1
  EXPECT_FALSE(accepts(kMib | 1U << 11));         // pos3
  EXPECT_TRUE(accepts(with_coreset0(kMib, 11)));
  EXPECT_FALSE(accepts(with_coreset0(kMib, 10)));  // ends at PRB 52
  EXPECT_FALSE(accepts(with_coreset0(kMib, 13)));

  cell.dmrs_type_a_position = 3;
  cell.ssb.mib = kMib | 1U << 11;
  EXPECT_TRUE(encoder_of(cell).accepts(kMib | 1U << 11));
  EXPECT_FALSE(encoder_of(cell).accepts(kMib));

  // Only the four least significant bits of k_SSB = 20 are in the MIB.
  const SsbEncoder offset = encoder_of(make_cell(1, 51, 0, 16, 20));
  EXPECT_TRUE(offset.accepts(kMib | 4U << 12));
  EXPECT_FALSE(offset.accepts(kMib));
}

TEST(SsbConfiguration, InvalidOnesAreRejected) {
  const ConfigRequest valid = make_cell(1007, 51, 0, 16, 20);
  EXPECT_TRUE(SsbEncoder::create(valid));
  const auto rejected = [&valid](auto change) {
    ConfigRequest cell = valid;
    change(cell);
    return !SsbEncoder::create(cell);
  };
  EXPECT_TRUE(rejected([](ConfigRequest& c) { c.phys_cell_id = 1008; }));
  EXPECT_TRUE(rejected([](ConfigRequest& c) { c.ssb_arfcn += 1; }));   // between subcarriers
  EXPECT_TRUE(rejected([](ConfigRequest& c) { c.ssb_arfcn += 2; }));   // k_ssb differs
  EXPECT_TRUE(rejected([](ConfigRequest& c) { c.ssb_arfcn += 24; }));  // offset_to_point_a differs
  EXPECT_TRUE(rejected([](ConfigRequest& c) { c.ssb.k_ssb = 4; }));
  EXPECT_TRUE(rejected([](ConfigRequest& c) { c.ssb.offset_to_point_a = 34; }));
  EXPECT_TRUE(rejected([](ConfigRequest& c) { c.ssb.position_bitmap = 0; }));
  EXPECT_TRUE(rejected([](ConfigRequest& c) { c.ssb.half_frame = 2; }));
  for (const uint8_t period : {uint8_t{0}, uint8_t{4}, uint8_t{15}, uint8_t{21}, uint8_t{30}}) {
    EXPECT_TRUE(rejected([period](ConfigRequest& c) { c.ssb.period_ms = period; }));
  }
  EXPECT_TRUE(rejected([](ConfigRequest& c) { c.ssb.pss_offset_db = 1; }));
  EXPECT_TRUE(rejected([](ConfigRequest& c) { c.dmrs_type_a_position = 1; }));
  EXPECT_TRUE(rejected([](ConfigRequest& c) { c.ssb.mib = 0; }));

  // 40 MHz: CORESET 0 of index 12 starts 16 RBs below the SSB and has 48.
  EXPECT_TRUE(SsbEncoder::create(make_cell(1, 106, 0, 74, 0)));
  EXPECT_FALSE(SsbEncoder::create(make_cell(1, 106, 0, 75, 0)));
  EXPECT_FALSE(SsbEncoder::create(make_cell(1, 106, 0, 87, 0)));  // the SSB has 20
}

}  // namespace
}  // namespace gstack::phy
