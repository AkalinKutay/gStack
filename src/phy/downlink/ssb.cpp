#include "phy/downlink/ssb.h"

#include <bit>
#include <cmath>

#include "phy/crc/crc.h"
#include "phy/modulation/mapper.h"
#include "phy/polar/rate_match.h"
#include "phy/sequences/gold.h"
#include "phy/sequences/reference_signals.h"

namespace gstack::phy {
namespace {

constexpr size_t kSsbSubcarriers = 240;
constexpr size_t kSyncStart = 56;  // first subcarrier of PSS and SSS
constexpr size_t kPayloadBits = 32;
constexpr uint32_t kHalfFrameSlots = kSlotsPerFrame / 2;
constexpr size_t kCrcBits = 24;

// --- MIB: BCCH-BCH-Message, TS 38.331 V17.18.0 6.2.1, 6.2.2, first bit at 2^23 ----------------

constexpr uint32_t kMibSfn = 0x7E0000;  // systemFrameNumber, a_1 to a_6
constexpr uint32_t kMibSfnShift = 17;
constexpr uint32_t kMibCommonScs30 = 1U << 16;
constexpr uint32_t kMibSsbSubcarrierOffsetShift = 12;
constexpr uint32_t kMibDmrsTypeAPos3 = 1U << 11;
constexpr uint32_t kMibCoreset0Shift = 7;      // controlResourceSetZero, a_13 to a_16
constexpr uint32_t kMibCellFields = 0xFFF800;  // a_0 to a_12, the CHOICE bit a_0 included

// --- Payload of the PBCH, TS 38.212 V17.13.0 7.1.1, 7.1.2 --------------------------------------

// G(j), Table 7.1.1-1.
constexpr std::array<uint8_t, kPayloadBits> kInterleaver = {
    16, 23, 18, 17, 8,  30, 10, 6,  24, 7,  0,  5,  3,  2,  1,  4,
    9,  11, 12, 13, 14, 15, 19, 20, 21, 22, 25, 26, 27, 28, 29, 31};

// Bits a_i behind the MIB.
constexpr size_t kSfnLsb3 = 25, kSfnLsb2 = 26, kSfnLsb1 = 27, kHalfFrameBit = 28;

// Where the interleaver puts a_i.
constexpr std::array<uint8_t, kPayloadBits> kPosition = [] {
  std::array<uint8_t, kPayloadBits> position{};
  size_t sfn = 0;
  size_t ssb = 11;
  size_t other = 14;
  for (size_t i = 0; i < position.size(); ++i) {
    size_t j = 0;
    if ((i >= 1 && i <= 6) || (i >= 24 && i <= kSfnLsb1)) {
      j = sfn++;
    } else if (i == kHalfFrameBit) {
      j = 10;
    } else if (i > kHalfFrameBit) {
      j = ssb++;
    } else {
      j = other++;
    }
    position[i] = kInterleaver[j];
  }
  return position;
}();

constexpr uint32_t weight(size_t bit) noexcept { return uint32_t{1} << (kPayloadBits - 1 - bit); }

constexpr uint32_t kNotScrambled =
    weight(kPosition[kSfnLsb3]) | weight(kPosition[kSfnLsb2]) | weight(kPosition[kHalfFrameBit]);
constexpr uint32_t kScrambledBits = 29;  // M = A - 3 for L_max = 8

// a'_0, ..., a'_31, first bit most significant.
uint32_t pbch_payload(uint32_t n_id, SlotPoint slot, uint32_t k_ssb, uint32_t mib) noexcept {
  const uint32_t sfn = slot.sfn;
  const uint32_t half_frame = slot.slot / kHalfFrameSlots;
  const uint32_t message = (mib & ~kMibSfn) | sfn >> 4 << kMibSfnShift;
  const uint32_t a = message << 8 | (sfn & 0xF) << 4 | half_frame << 3 | k_ssb >> 4 << 2;

  // The sequence starts with the frame whose SFN is a multiple of 8.
  uint64_t sequence = gold_word(n_id, kScrambledBits * (sfn >> 1 & 3));
  uint32_t interleaved = 0;
  for (size_t i = 0; i < kPayloadBits; ++i) {
    interleaved |= (a & weight(i)) != 0 ? weight(kPosition[i]) : 0;
  }
  uint32_t scrambled = interleaved;
  for (size_t i = 0; i < kPayloadBits; ++i) {
    if ((kNotScrambled & weight(i)) == 0) {
      scrambled ^= (sequence & 1) != 0 ? weight(i) : 0;
      sequence >>= 1;
    }
  }
  return scrambled;
}

}  // namespace

std::optional<SsbEncoder> SsbEncoder::create(const ConfigRequest& cell) noexcept {
  SsbEncoder encoder;
  encoder.carrier_ = {.center_arfcn = cell.dl_carrier_center_arfcn,
                      .offset_to_carrier = cell.offset_to_carrier,
                      .n_rb = cell.carrier_n_rb};
  const std::optional<SsbPlacement> placement = place_ssb(encoder.carrier_, cell.ssb_arfcn);
  if (!placement || placement->k_ssb != cell.ssb.k_ssb ||
      placement->offset_to_point_a != cell.ssb.offset_to_point_a) {
    return std::nullopt;
  }
  encoder.placement_ = *placement;
  encoder.first_subcarrier_ = placement->offset / 2 - 12U * cell.offset_to_carrier;

  // TS 38.331 V17.18.0 6.3.2: ssb-periodicityServingCell is 5 ms times a power of two. The
  // largest one is 160 ms, which is also the largest of uint8_t.
  const uint32_t half_frames = cell.ssb.period_ms / 5U;
  if (cell.phys_cell_id >= 1008 || cell.ssb.position_bitmap == 0 || cell.ssb.half_frame > 1 ||
      cell.ssb.period_ms % 5 != 0 || !std::has_single_bit(half_frames) ||
      (cell.dmrs_type_a_position != 2 && cell.dmrs_type_a_position != 3)) {
    return std::nullopt;
  }
  // TS 38.213 V17.14.0 4.1: a UE expects one of these two.
  if (cell.ssb.pss_offset_db != 0 && cell.ssb.pss_offset_db != 3) {
    return std::nullopt;
  }
  encoder.n_id_ = cell.phys_cell_id;
  encoder.dmrs_type_a_position_ = cell.dmrs_type_a_position;
  for (size_t i = 0; i < kMaxSsb; ++i) {
    const uint32_t sent = uint32_t{cell.ssb.position_bitmap} >> (7 - i) & 1;
    encoder.sent_ = static_cast<uint8_t>(encoder.sent_ | sent << i);
  }
  encoder.half_frames_ = static_cast<uint8_t>(half_frames);
  // With a period of 5 ms every half frame has the blocks.
  encoder.half_frame_ = static_cast<uint8_t>(cell.ssb.half_frame % half_frames);
  if (!encoder.accepts(cell.ssb.mib)) {
    return std::nullopt;
  }

  const float pss_amplitude = std::pow(10.0F, cell.ssb.pss_offset_db / 20);
  const SyncSequence primary = pss(encoder.n_id_);
  const SyncSequence secondary = sss(encoder.n_id_);
  for (size_t n = 0; n < kSyncLength; ++n) {
    encoder.pss_[n] = pss_amplitude * static_cast<float>(primary[n]);
    encoder.sss_[n] = static_cast<float>(secondary[n]);
  }
  for (uint32_t i = 0; i < kMaxSsb; ++i) {
    gold_qpsk(pbch_dmrs_c_init(i, encoder.n_id_), 0, 1, encoder.dmrs_[i]);
  }
  const bool has_code =
      make_polar_code(polar_dl_params(kPayloadBits + kCrcBits, kPbchBits), encoder.code_);
  GSTACK_ASSERT(has_code);
  return encoder;
}

uint8_t SsbEncoder::blocks(SlotPoint slot) const noexcept {
  const uint32_t half_frame = 2U * slot.sfn + slot.slot / kHalfFrameSlots;
  const uint32_t slot_in_half_frame = slot.slot % kHalfFrameSlots;
  if (half_frame % half_frames_ != half_frame_ || slot_in_half_frame >= kMaxSsb / 2) {
    return 0;
  }
  return static_cast<uint8_t>(sent_ & 0b11U << (2 * slot_in_half_frame));
}

bool SsbEncoder::accepts(uint32_t mib) const noexcept {
  const uint32_t expected = kMibCommonScs30 |
                            (placement_.k_ssb & 0xFU) << kMibSsbSubcarrierOffsetShift |
                            (dmrs_type_a_position_ == 3 ? kMibDmrsTypeAPos3 : 0);
  if (mib >> 24 != 0 || (mib & kMibCellFields & ~kMibSfn) != expected) {
    return false;
  }
  const auto coreset0 = static_cast<uint8_t>(mib >> kMibCoreset0Shift & 0xF);
  return coreset0_first_prb(carrier_, placement_, coreset0).has_value();
}

void SsbEncoder::encode(SlotPoint slot, uint32_t mib, ResourceGrid& grid) const noexcept {
  const uint8_t indices = blocks(slot);
  if (indices == 0) {
    return;
  }
  const uint32_t payload = pbch_payload(n_id_, slot, placement_.k_ssb, mib);
  std::array<uint8_t, (kPayloadBits + kCrcBits) / 8> c = {
      static_cast<uint8_t>(payload >> 24), static_cast<uint8_t>(payload >> 16),
      static_cast<uint8_t>(payload >> 8), static_cast<uint8_t>(payload)};
  const uint32_t parity = crc(CrcType::Crc24C, c.data(), kPayloadBits);
  c[4] = static_cast<uint8_t>(parity >> 16);
  c[5] = static_cast<uint8_t>(parity >> 8);
  c[6] = static_cast<uint8_t>(parity);

  PolarBits d;
  polar_encode(code_, c.data(), d);
  std::array<uint8_t, kPbchBits / 8> f{};
  polar_rate_match(code_, d, f.data());

  for (size_t index = 0; index < kMaxSsb; ++index) {
    if ((indices >> index & 1) != 0) {
      write_block(index, f, grid);
    }
  }
}

void SsbEncoder::write_block(size_t index, std::span<const uint8_t, kPbchBits / 8> coded,
                             ResourceGrid& grid) const noexcept {
  GSTACK_ASSERT(first_subcarrier_ + kSsbSubcarriers <= grid.n_subcarriers());
  // TS 38.213 V17.14.0 4.1, case C: symbols {2, 8} + 14 n.
  const size_t first_symbol = index % 2 == 0 ? 2 : 8;
  const auto symbol = [&](size_t l) noexcept {
    return grid.symbol(0, first_symbol + l).subspan(first_subcarrier_, kSsbSubcarriers);
  };

  // TS 38.211 V17.11.0 Table 7.4.3.1-1.
  const std::span<cf32> primary = symbol(0).subspan(kSyncStart, kSyncLength);
  const std::span<cf32> secondary = symbol(2).subspan(kSyncStart, kSyncLength);
  for (size_t n = 0; n < kSyncLength; ++n) {
    primary[n] = pss_[n];
    secondary[n] = sss_[n];
  }

  std::array<uint8_t, kPbchBits / 8> bits{};
  for (size_t i = 0; i < bits.size(); ++i) {
    bits[i] = coded[i];
  }
  gold_scramble(n_id_, static_cast<uint32_t>(index * kPbchBits), kPbchBits, bits.data());
  std::array<cf32, kPbchSymbols> data;
  map(2, bits.data(), 0, 1, data);

  const size_t v = n_id_ % 4U;
  const cf32* next_data = data.data();
  const cf32* next_dmrs = dmrs_[index].data();
  const auto write_run = [&](size_t l, size_t begin, size_t end) noexcept {
    const std::span<cf32> to = symbol(l);
    for (size_t k = begin; k < end; ++k) {
      to[k] = k % 4 == v ? *next_dmrs++ : *next_data++;
    }
  };
  write_run(1, 0, kSsbSubcarriers);
  write_run(2, 0, 48);
  write_run(2, 192, kSsbSubcarriers);
  write_run(3, 0, kSsbSubcarriers);
}

}  // namespace gstack::phy
