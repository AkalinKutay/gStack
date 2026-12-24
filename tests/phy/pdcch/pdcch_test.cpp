#include "phy/downlink/pdcch.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <compare>
#include <complex>
#include <cstdint>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "common/rt/guard.h"
#include "phy/polar/polar_scl.h"
#include "tests/common/rt_guard/require.h"
#include "tests/phy/sequences/gold_reference.h"
#include "tests/vectors/io/vector_file.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {
namespace {

using vectors::Case;
using vectors::VectorFile;

SlotPoint slot_of(uint32_t slot) {
  return {.hsfn = 0, .sfn = 0, .slot = static_cast<uint8_t>(slot)};
}

uint16_t encode(uint16_t offset_to_carrier, SlotPoint slot, const PdcchPdu& pdu,
                ResourceGrid& grid) {
  const PdcchEncoder encoder(offset_to_carrier);
  const rt::RtScope scope;
  return encoder.encode(slot, pdu, grid);
}

bool is_dmrs(size_t k) { return k % 12 == 1 || k % 12 == 5 || k % 12 == 9; }

bool is_empty(const ResourceGrid& grid) {
  for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
    if (std::ranges::any_of(grid.symbol(0, l), [](cf32 x) { return x != cf32{}; })) {
      return false;
    }
  }
  return true;
}

bool is_equal(const ResourceGrid& a, const ResourceGrid& b) {
  for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
    if (!std::ranges::equal(a.symbol(0, l), b.symbol(0, l))) {
      return false;
    }
  }
  return true;
}

// --- Vectors ----------------------------------------------------------------------------------

PdcchPdu pdu_of(const Case& c) {
  const auto value = [&c](const char* name) { return c[name].integer(); };
  PdcchPdu pdu{};
  pdu.bwp_start_crb = static_cast<uint16_t>(value("bwp_start"));
  pdu.bwp_size = static_cast<uint16_t>(value("bwp_size"));
  pdu.start_symbol = static_cast<uint8_t>(value("start_symbol"));
  pdu.n_symbols = static_cast<uint8_t>(value("n_symbols"));
  pdu.freq_domain_bitmap = static_cast<uint64_t>(value("freq_domain_bitmap"));
  pdu.cce_reg_mapping = static_cast<uint8_t>(value("cce_reg_mapping"));
  pdu.reg_bundle_size = static_cast<uint8_t>(value("reg_bundle_size"));
  pdu.interleaver_size = static_cast<uint8_t>(value("interleaver_size"));
  pdu.shift_index = static_cast<uint16_t>(value("shift_index"));
  pdu.coreset_type = static_cast<uint8_t>(value("coreset_type"));
  pdu.precoder_granularity = static_cast<uint8_t>(value("wideband_dmrs"));
  const auto rnti = c["rnti"].array<uint16_t>();
  for (size_t i = 0; i < rnti.size(); ++i) {
    const vectors::Field& payload = c["payload_" + std::to_string(i)];
    DciPdu dci{};
    dci.rnti = rnti[i];
    dci.scrambling_id = c["scrambling_id"].array<uint16_t>()[i];
    dci.scrambling_rnti = c["scrambling_rnti"].array<uint16_t>()[i];
    dci.cce_index = c["cce_index"].array<uint8_t>()[i];
    dci.aggregation_level = c["aggregation_level"].array<uint8_t>()[i];
    dci.power_offset_db = static_cast<float>(c["power_offset_db"].array<double>()[i]);
    dci.payload_bits = static_cast<uint16_t>(payload.size());
    std::ranges::copy(payload.packed_bits(), dci.payload.begin());
    pdu.dci.push_back(dci);
  }
  return pdu;
}

TEST(PdcchVectors, Grids) {
  const VectorFile file = VectorFile::open("downlink/pdcch.vec");
  size_t cases = 0;
  size_t cases_with_two_ids = 0;
  for (const Case& c : file.cases()) {
    SCOPED_TRACE(std::string(c.name()));
    const auto n_rb = static_cast<size_t>(c["n_rb"].integer());
    const auto offset_to_carrier = static_cast<uint16_t>(c["offset_to_carrier"].integer());
    const SlotPoint slot = slot_of(static_cast<uint32_t>(c["slot"].integer()));
    const auto dmrs_id = static_cast<uint16_t>(c["dmrs_id"].integer());
    const PdcchPdu pdu = pdu_of(c);
    ResourceGrid grid(1, n_rb);
    EXPECT_EQ(encode(offset_to_carrier, slot, pdu, grid), 0);

    // DciPdu has one identity for both sequences, the vectors have two: a common search space in a
    // CORESET with pdcch-DMRS-ScramblingID needs them. Its DM-RS is compared in a second grid.
    PdcchPdu with_dmrs_id = pdu;
    for (DciPdu& dci : with_dmrs_id.dci) {
      dci.scrambling_id = dmrs_id;
    }
    ResourceGrid dmrs_grid(1, n_rb);
    EXPECT_EQ(encode(offset_to_carrier, slot, with_dmrs_id, dmrs_grid), 0);
    cases_with_two_ids += is_equal(grid, dmrs_grid) ? 0U : 1U;

    const std::span<const cf32> expected = c["grid"].array<cf32>();
    const auto first_symbol = static_cast<size_t>(c["first_symbol"].integer());
    const size_t width = grid.n_subcarriers();
    double error = 0;
    for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
      for (size_t k = 0; k < width; ++k) {
        const bool listed = l >= first_symbol && l < first_symbol + expected.size() / width;
        const cf32 reference = listed ? expected[(l - first_symbol) * width + k] : cf32{};
        const cf32 value = (is_dmrs(k) ? dmrs_grid : grid).symbol(0, l)[k];
        error = std::max(error, static_cast<double>(std::abs(value - reference)));
      }
    }
    EXPECT_LT(error, 1e-5);
    ++cases;
  }
  EXPECT_EQ(cases, 9U);
  EXPECT_EQ(cases_with_two_ids, 1U);
}

// --- A receiver written from the standard, one REG at a time ----------------------------------

struct Reg {
  uint32_t symbol, crb;
  auto operator<=>(const Reg&) const = default;
};

std::vector<uint32_t> coreset_crbs(const PdcchPdu& pdu) {
  std::vector<uint32_t> crbs;
  if (pdu.coreset_type == kCoreset0) {
    for (uint32_t i = 0; i < pdu.bwp_size; ++i) {
      crbs.push_back(pdu.bwp_start_crb + i);
    }
    return crbs;
  }
  uint32_t first = pdu.bwp_start_crb;
  while (first % 6 != 0) {
    ++first;
  }
  for (uint32_t group = 0; group < 45; ++group) {
    if ((pdu.freq_domain_bitmap & uint64_t{1} << (44 - group)) != 0) {
      for (uint32_t i = 0; i < 6; ++i) {
        crbs.push_back(first + 6 * group + i);
      }
    }
  }
  return crbs;
}

// TS 38.211 V17.11.0 7.3.2.2.
std::set<Reg> regs_of(const PdcchPdu& pdu, const DciPdu& dci) {
  std::vector<Reg> regs;
  for (const uint32_t crb : coreset_crbs(pdu)) {
    for (uint32_t l = 0; l < pdu.n_symbols; ++l) {
      regs.push_back({.symbol = pdu.start_symbol + l, .crb = crb});
    }
  }
  const auto n_reg = static_cast<uint32_t>(regs.size());
  const uint32_t bundle = pdu.reg_bundle_size;
  std::vector<uint32_t> f(n_reg / bundle);
  if (pdu.cce_reg_mapping == kCceRegNonInterleaved) {
    for (uint32_t x = 0; x < f.size(); ++x) {
      f[x] = x;
    }
  } else {
    const uint32_t rows = pdu.interleaver_size;
    const uint32_t columns = n_reg / (bundle * rows);
    for (uint32_t c = 0; c < columns; ++c) {
      for (uint32_t r = 0; r < rows; ++r) {
        f[c * rows + r] = (r * columns + c + pdu.shift_index) % (n_reg / bundle);
      }
    }
  }
  std::set<Reg> result;
  for (uint32_t cce = dci.cce_index; cce < uint32_t{dci.cce_index} + dci.aggregation_level; ++cce) {
    for (uint32_t i = 6 * cce / bundle; i < 6 * cce / bundle + 6 / bundle; ++i) {
      for (uint32_t reg = f[i] * bundle; reg < (f[i] + 1) * bundle; ++reg) {
        result.insert(regs[reg]);
      }
    }
  }
  return result;
}

// TS 38.212 V17.13.0 5.1, one bit at a time.
uint32_t crc24c_step(uint32_t remainder, uint8_t bit) {
  const bool subtract = (remainder >> 23 & 1) != bit;
  return (remainder << 1 & 0xFFFFFF) ^ (subtract ? 0xB2B117 : 0U);
}

uint32_t crc24c_reference(const std::vector<uint8_t>& bits) {
  uint32_t remainder = 0;
  for (const uint8_t bit : bits) {
    remainder = crc24c_step(remainder, bit);
  }
  return remainder;
}

class Receiver {
 public:
  Receiver(uint32_t offset_to_carrier, uint32_t slot, const PdcchPdu& pdu, const ResourceGrid& grid)
      : offset_to_carrier_(offset_to_carrier), slot_(slot), pdu_(pdu), grid_(grid) {}

  // The DCI with the RNTI is found at its place.
  testing::AssertionResult find(const DciPdu& dci) {
    const std::set<Reg> regs = regs_of(pdu_, dci);
    const double amplitude = std::pow(10.0, dci.power_offset_db / 20);
    const size_t e_bits = size_t{108} * dci.aggregation_level;
    const std::vector<uint8_t> scrambling =
        gold_reference((dci.scrambling_rnti * 65536U + dci.scrambling_id) % 0x80000000, 0, e_bits);
    std::vector<int8_t> llr;
    for (const Reg& reg : regs) {  // by symbol, then by frequency
      for (uint32_t k = 0; k < 12; ++k) {
        if (is_dmrs(k)) {
          continue;
        }
        const cf32 y = take(reg, k);
        if (std::abs(static_cast<double>(std::abs(y)) - amplitude) > 1e-5 * amplitude) {
          return testing::AssertionFailure() << "amplitude " << std::abs(y);
        }
        for (const float axis : {y.real(), y.imag()}) {
          const bool one = (axis < 0) != (scrambling[llr.size()] != 0);
          llr.push_back(one ? int8_t{-10} : int8_t{10});
        }
      }
    }

    // The bits b with the RNTI, TS 38.212 V17.13.0 7.3.2.
    std::vector<uint8_t> expected;
    uint32_t remainder = crc24c_reference(std::vector<uint8_t>(24, 1));
    for (uint32_t i = 0; i < dci.payload_bits; ++i) {
      const auto bit = static_cast<uint8_t>(dci.payload[i / 8] >> (7 - i % 8) & 1);
      expected.push_back(bit);
      remainder = crc24c_step(remainder, bit);
    }
    const uint32_t parity = remainder ^ dci.rnti;
    for (uint32_t i = 0; i < 24; ++i) {
      expected.push_back(static_cast<uint8_t>(parity >> (23 - i) & 1));
    }

    PolarCode code;
    if (!make_polar_code(polar_dl_params(expected.size(), e_bits), code)) {
      return testing::AssertionFailure() << "no code";
    }
    std::array<uint8_t, 21> c{};
    if (!decoder_->decode(code, llr.data(), CrcType::Crc24C, crc24c_reference(expected),
                          c.data())) {
      return testing::AssertionFailure() << "CRC";
    }
    for (size_t i = 0; i < expected.size(); ++i) {
      if ((c[i / 8] >> (7 - i % 8) & 1) != expected[i]) {
        return testing::AssertionFailure() << "bit " << i;
      }
    }
    return dmrs_of(regs, dci.scrambling_id, amplitude);
  }

  // TS 38.211 V17.11.0 7.4.1.3 in the given REGs.
  testing::AssertionResult dmrs_of(const std::set<Reg>& regs, uint32_t n_id, double amplitude) {
    const uint32_t reference_crb = pdu_.coreset_type == kCoreset0 ? pdu_.bwp_start_crb : 0;
    std::map<uint32_t, std::vector<uint8_t>> sequences;
    for (const Reg& reg : regs) {
      std::vector<uint8_t>& c = sequences[reg.symbol];
      if (c.empty()) {
        const uint64_t c_init =
            (uint64_t{1} << 17) * (14 * slot_ + reg.symbol + 1) * (2 * uint64_t{n_id} + 1) +
            2 * uint64_t{n_id};
        c = gold_reference(static_cast<uint32_t>(c_init % 0x80000000), 0,
                           6 * (size_t{regs.rbegin()->crb} - reference_crb + 1));
      }
      for (uint32_t i = 0; i < 3; ++i) {
        const size_t m = 3 * size_t{reg.crb - reference_crb} + i;
        const std::complex<double> r(1 - 2 * c.at(2 * m), 1 - 2 * c.at(2 * m + 1));
        const std::complex<double> y = take(reg, 4 * i + 1);
        if (std::abs(y - amplitude * r / std::sqrt(2.0)) > 1e-5 * amplitude) {
          return testing::AssertionFailure() << "DM-RS in CRB " << reg.crb;
        }
      }
    }
    return testing::AssertionSuccess();
  }

  // Everything that nobody has asked for is empty.
  testing::AssertionResult is_rest_empty() {
    for (uint32_t l = 0; l < kSymbolsPerSlot; ++l) {
      for (uint32_t k = 0; k < grid_.n_subcarriers(); ++k) {
        if (!taken_.contains({l, k}) && grid_.symbol(0, l)[k] != cf32{}) {
          return testing::AssertionFailure() << "symbol " << l << ", subcarrier " << k;
        }
      }
    }
    return testing::AssertionSuccess();
  }

 private:
  cf32 take(const Reg& reg, uint32_t k) {
    const uint32_t subcarrier = 12 * (reg.crb - offset_to_carrier_) + k;
    taken_.insert({reg.symbol, subcarrier});
    return grid_.symbol(0, reg.symbol)[subcarrier];
  }

  uint32_t offset_to_carrier_;
  uint32_t slot_;
  const PdcchPdu& pdu_;
  const ResourceGrid& grid_;
  std::unique_ptr<PolarSclDecoder> decoder_ = std::make_unique<PolarSclDecoder>();
  std::set<std::pair<uint32_t, uint32_t>> taken_;
};

// The REGs with DM-RS for precoderGranularity = allContiguousRBs.
std::set<Reg> wideband_regs(const PdcchPdu& pdu, const std::set<Reg>& own) {
  const std::vector<uint32_t> crbs = coreset_crbs(pdu);
  std::set<uint32_t> reached;
  for (const Reg& reg : own) {
    for (uint32_t crb = reg.crb; std::ranges::count(crbs, crb) != 0; --crb) {
      reached.insert(crb);
      if (crb == 0) {
        break;
      }
    }
    for (uint32_t crb = reg.crb; std::ranges::count(crbs, crb) != 0; ++crb) {
      reached.insert(crb);
    }
  }
  std::set<Reg> regs;
  for (const uint32_t crb : reached) {
    for (uint32_t l = 0; l < pdu.n_symbols; ++l) {
      regs.insert(Reg{.symbol = pdu.start_symbol + l, .crb = crb});
    }
  }
  return regs;
}

using Random = std::mt19937_64;

template <class T = uint32_t>
T pick(Random& random, uint32_t low, uint32_t high) {
  return static_cast<T>(std::uniform_int_distribution<uint32_t>(low, high)(random));
}

struct Carrier {
  uint16_t offset_to_carrier, n_rb;
};
// The bitmap of a CORESET reaches 270 RBs, more than the cells of today have.
constexpr Carrier kCarriers[] = {{0, 51}, {7, 51}, {0, 106}, {13, 106}, {0, 273}};

// CCE-to-REG mapping; rows: R, 0 without interleaving.
struct Mapping {
  uint8_t n_symbols, bundle, rows;
};

// Empty if the drawn CORESET does not exist for this mapping.
std::optional<PdcchPdu> draw_coreset(Random& random, const Carrier& carrier,
                                     const Mapping& mapping) {
  PdcchPdu pdu{};
  pdu.n_symbols = mapping.n_symbols;
  pdu.start_symbol = pick<uint8_t>(random, 0, 14U - mapping.n_symbols);
  // CORESET 0 has one mapping and the sizes of TS 38.213 V17.14.0 Table 13-4.
  const bool may_be_coreset0 = mapping.bundle == 6 && mapping.rows == 2;
  pdu.coreset_type = may_be_coreset0 && pick(random, 0, 1) == 0 ? kCoreset0 : kCoresetOther;
  if (pdu.coreset_type == kCoreset0) {
    const bool narrow =
        mapping.n_symbols == 3 || (mapping.n_symbols == 2 && pick(random, 0, 1) == 0);
    pdu.bwp_size = narrow ? uint16_t{24} : uint16_t{48};
  } else {
    pdu.bwp_size = pick<uint16_t>(random, 12, carrier.n_rb);
  }
  pdu.bwp_start_crb = static_cast<uint16_t>(carrier.offset_to_carrier +
                                            pick(random, 0, uint32_t{carrier.n_rb} - pdu.bwp_size));
  if (pdu.coreset_type == kCoresetOther) {
    const uint32_t begin = pdu.bwp_start_crb;
    const uint32_t groups = (begin + pdu.bwp_size) / 6 - (begin + 5) / 6;
    const uint64_t chosen = pick(random, 0, 1) == 0 ? ~uint64_t{0} : random();
    pdu.freq_domain_bitmap = (chosen & ((uint64_t{1} << groups) - 1)) << (45 - groups);
  }
  pdu.reg_bundle_size = mapping.bundle;
  const size_t n_reg = coreset_crbs(pdu).size() * pdu.n_symbols;
  if (mapping.rows != 0) {
    pdu.cce_reg_mapping = kCceRegInterleaved;
    pdu.interleaver_size = mapping.rows;
    pdu.shift_index = pick<uint16_t>(random, 0, 1007);
    if (n_reg % (size_t{mapping.bundle} * mapping.rows) != 0) {
      return std::nullopt;
    }
  }
  pdu.precoder_granularity =
      pdu.coreset_type == kCoreset0
          ? kPrecoderRegBundle
          : pick<uint8_t>(random, kPrecoderRegBundle, kPrecoderAllContiguousRbs);
  return pdu;
}

DciPdu draw_dci(Random& random, uint32_t cce, uint8_t level) {
  DciPdu dci{};
  dci.cce_index = static_cast<uint8_t>(cce);
  dci.aggregation_level = level;
  dci.rnti = pick<uint16_t>(random, 1, 65535);
  dci.scrambling_rnti = pick(random, 0, 1) == 0 ? uint16_t{0} : dci.rnti;
  dci.scrambling_id = pick<uint16_t>(random, 0, 65535);
  dci.power_offset_db = static_cast<float>(pick(random, 0, 12)) - 6;
  // Up to a code rate of almost 1.
  dci.payload_bits = pick<uint16_t>(random, 12, std::min(140U, 108U * level - 24 - 4));
  for (uint32_t i = 0; i < dci.payload_bits; ++i) {
    dci.payload[i / 8] = static_cast<uint8_t>(dci.payload[i / 8] | (random() & 1) << (7 - i % 8));
  }
  return dci;
}

// A CORESET with a DCI of the level somewhere and others of any level behind it.
void send_and_receive(Random& random, const Mapping& mapping, uint8_t level) {
  while (true) {
    const Carrier& carrier = kCarriers[pick(random, 0, std::size(kCarriers) - 1)];
    std::optional<PdcchPdu> drawn = draw_coreset(random, carrier, mapping);
    if (!drawn) {
      continue;
    }
    PdcchPdu& pdu = *drawn;
    const auto n_cce = static_cast<uint32_t>(coreset_crbs(pdu).size() * pdu.n_symbols / 6);
    if (n_cce < level) {
      continue;
    }
    pdu.dci.push_back(draw_dci(random, level * pick(random, 0, n_cce / level - 1), level));
    for (uint32_t cce = pdu.dci[0].cce_index + uint32_t{level}; cce < n_cce && !pdu.dci.full();) {
      const auto next = static_cast<uint8_t>(1U << pick(random, 0, 4));
      if (cce % next == 0 && cce + next <= n_cce) {
        pdu.dci.push_back(draw_dci(random, cce, next));
        cce += next;
      } else {
        ++cce;
      }
    }
    const bool wideband = pdu.precoder_granularity == kPrecoderAllContiguousRbs;
    for (DciPdu& dci : pdu.dci) {
      if (wideband) {  // the DCIs share the DM-RS
        dci.scrambling_id = pdu.dci[0].scrambling_id;
        dci.power_offset_db = pdu.dci[0].power_offset_db;
      }
    }

    const uint32_t slot = pick(random, 0, 19);
    ResourceGrid grid(1, carrier.n_rb);
    ASSERT_EQ(encode(carrier.offset_to_carrier, slot_of(slot), pdu, grid), 0);
    Receiver receiver(carrier.offset_to_carrier, slot, pdu, grid);
    for (const DciPdu& dci : pdu.dci) {
      ASSERT_TRUE(receiver.find(dci));
      if (wideband) {
        ASSERT_TRUE(receiver.dmrs_of(wideband_regs(pdu, regs_of(pdu, dci)), dci.scrambling_id,
                                     std::pow(10.0, dci.power_offset_db / 20)));
      }
    }
    ASSERT_TRUE(receiver.is_rest_empty());
    return;
  }
}

// Every mapping of TS 38.211 V17.11.0 7.3.2.2 with every aggregation level.
TEST(PdcchReceiver, FindsEveryDci) {
  Random random(10);
  for (uint8_t n_symbols = 1; n_symbols <= 3; ++n_symbols) {
    const uint8_t small_bundle = n_symbols == 1 ? uint8_t{2} : n_symbols;
    const Mapping mappings[] = {{n_symbols, 6, 0},
                                {n_symbols, 6, 2},
                                {n_symbols, 6, 3},
                                {n_symbols, 6, 6},
                                {n_symbols, small_bundle, 2},
                                {n_symbols, small_bundle, 3},
                                {n_symbols, small_bundle, 6}};
    for (const Mapping& mapping : mappings) {
      for (const uint8_t level : {uint8_t{1}, uint8_t{2}, uint8_t{4}, uint8_t{8}, uint8_t{16}}) {
        for (int round = 0; round < 10; ++round) {
          SCOPED_TRACE(testing::Message()
                       << int{n_symbols} << " symbols, L " << int{mapping.bundle} << ", R "
                       << int{mapping.rows} << ", level " << int{level} << ", round " << round);
          send_and_receive(random, mapping, level);
          if (HasFatalFailure()) {
            return;
          }
        }
      }
    }
  }
}

// --- Single rules -----------------------------------------------------------------------------

// 40 MHz: 48 RBs of one symbol, 8 CCEs, two DCIs.
PdcchPdu small_pdu() {
  PdcchPdu pdu{};
  pdu.bwp_start_crb = 0;
  pdu.bwp_size = 106;
  pdu.n_symbols = 1;
  pdu.freq_domain_bitmap = uint64_t{0xFF} << 37;
  pdu.cce_reg_mapping = kCceRegNonInterleaved;
  pdu.reg_bundle_size = 6;
  pdu.coreset_type = kCoresetOther;
  pdu.precoder_granularity = kPrecoderRegBundle;
  DciPdu dci{};
  dci.rnti = 0x4601;
  dci.scrambling_id = 500;
  dci.aggregation_level = 2;
  dci.payload_bits = 40;
  dci.payload = {0x12, 0x34, 0x56, 0x78, 0x9A};
  pdu.dci.push_back(dci);
  dci.cce_index = 4;
  dci.aggregation_level = 4;
  pdu.dci.push_back(dci);
  return pdu;
}

TEST(PdcchPrecoder, TwoIdentitiesKeepTheirOwnDmrs) {
  PdcchPdu pdu = small_pdu();
  // CRBs 0 to 23 and 30 to 53: the DCIs are in different sets.
  pdu.freq_domain_bitmap = uint64_t{0b1'1110'1111} << 36;
  pdu.precoder_granularity = kPrecoderAllContiguousRbs;
  pdu.dci[1].scrambling_id = 41;
  pdu.dci[1].power_offset_db = 3;
  ResourceGrid grid(1, 106);
  ASSERT_EQ(encode(0, slot_of(3), pdu, grid), 0);
  Receiver receiver(0, 3, pdu, grid);
  EXPECT_TRUE(receiver.find(pdu.dci[0]));
  EXPECT_TRUE(receiver.find(pdu.dci[1]));
  std::set<Reg> low;
  std::set<Reg> high;
  for (uint32_t i = 0; i < 24; ++i) {
    low.insert(Reg{.symbol = 0, .crb = i});
    high.insert(Reg{.symbol = 0, .crb = 30 + i});
  }
  EXPECT_TRUE(receiver.dmrs_of(low, 500, 1));
  EXPECT_TRUE(receiver.dmrs_of(high, 41, std::pow(10.0, 3.0 / 20)));
  EXPECT_TRUE(receiver.is_rest_empty());

  // In one set the RBs of the first DCI stay its own as well.
  pdu.freq_domain_bitmap = uint64_t{0xFF} << 37;
  grid.clear();
  ASSERT_EQ(encode(0, slot_of(3), pdu, grid), 0);
  Receiver one_set(0, 3, pdu, grid);
  EXPECT_TRUE(one_set.find(pdu.dci[0]));
  EXPECT_TRUE(one_set.find(pdu.dci[1]));
}

TEST(PdcchValidation, CoresetsOutsideTheStandard) {
  using Change = std::function<void(PdcchPdu&)>;
  const std::pair<const char*, Change> changes[] = {
      {"below the carrier", [](PdcchPdu& p) { p.bwp_start_crb = 9; }},
      {"above the carrier", [](PdcchPdu& p) { p.bwp_size = 107; }},
      {"no symbol", [](PdcchPdu& p) { p.n_symbols = 0; }},
      {"four symbols", [](PdcchPdu& p) { p.n_symbols = 4; }},
      {"after the slot", [](PdcchPdu& p) { p.start_symbol = 14; }},
      {"half after the slot",
       [](PdcchPdu& p) {
         p.start_symbol = 13;
         p.n_symbols = 2;
       }},
      {"no RB", [](PdcchPdu& p) { p.freq_domain_bitmap = 0; }},
      {"more than 45 bits", [](PdcchPdu& p) { p.freq_domain_bitmap |= uint64_t{1} << 45; }},
      // From CRB 12 on: 6 g + 5 has to stay below 116, so g = 17 is the first one outside.
      {"outside the BWP", [](PdcchPdu& p) { p.freq_domain_bitmap |= uint64_t{1} << 27; }},
      {"type", [](PdcchPdu& p) { p.coreset_type = 2; }},
      {"mapping", [](PdcchPdu& p) { p.cce_reg_mapping = 2; }},
      {"granularity", [](PdcchPdu& p) { p.precoder_granularity = 2; }},
      {"bundle without interleaving", [](PdcchPdu& p) { p.reg_bundle_size = 2; }},
      {"bundle of three in one symbol",
       [](PdcchPdu& p) {
         p.cce_reg_mapping = kCceRegInterleaved;
         p.interleaver_size = 2;
         p.reg_bundle_size = 3;
       }},
      {"bundle of zero",
       [](PdcchPdu& p) {
         p.cce_reg_mapping = kCceRegInterleaved;
         p.interleaver_size = 2;
         p.reg_bundle_size = 0;
       }},
      {"bundle of two in three symbols",
       [](PdcchPdu& p) {
         p.n_symbols = 3;
         p.cce_reg_mapping = kCceRegInterleaved;
         p.interleaver_size = 2;
         p.reg_bundle_size = 2;
       }},
      {"interleaver of four rows",
       [](PdcchPdu& p) {
         p.cce_reg_mapping = kCceRegInterleaved;
         p.interleaver_size = 4;
       }},
      {"interleaver without rows",
       [](PdcchPdu& p) {
         p.cce_reg_mapping = kCceRegInterleaved;
         p.interleaver_size = 0;
       }},
      // 48 REGs, L R = 36.
      {"C is not an integer",
       [](PdcchPdu& p) {
         p.cce_reg_mapping = kCceRegInterleaved;
         p.interleaver_size = 6;
       }},
  };
  constexpr uint16_t kOffset = 10;
  PdcchPdu valid = small_pdu();
  valid.bwp_start_crb = kOffset;
  ResourceGrid grid(1, 106);
  ASSERT_EQ(encode(kOffset, slot_of(0), valid, grid), 0);
  grid.clear();
  for (const auto& [name, change] : changes) {
    SCOPED_TRACE(name);
    PdcchPdu pdu = valid;
    change(pdu);
    EXPECT_EQ(encode(kOffset, slot_of(0), pdu, grid), 0b11);
    EXPECT_TRUE(is_empty(grid));
  }

  // The last group that fits.
  valid.freq_domain_bitmap |= uint64_t{1} << 28;
  EXPECT_EQ(encode(kOffset, slot_of(0), valid, grid), 0);
}

// TS 38.211 V17.11.0 7.3.2.2, TS 38.213 V17.14.0 Table 13-4.
TEST(PdcchValidation, Coreset0HasOneMappingAndFourSizes) {
  PdcchPdu valid = small_pdu();
  valid.dci.pop_back();
  valid.coreset_type = kCoreset0;
  valid.freq_domain_bitmap = 0;
  valid.bwp_size = 48;
  valid.cce_reg_mapping = kCceRegInterleaved;
  valid.interleaver_size = 2;
  valid.shift_index = 41;
  ResourceGrid grid(1, 106);

  constexpr uint16_t kSizes[] = {6, 12, 18, 24, 30, 36, 42, 48, 54, 60, 72, 96};
  for (const uint16_t n_rb : kSizes) {
    for (uint8_t n_symbols = 1; n_symbols <= 3; ++n_symbols) {
      SCOPED_TRACE(testing::Message() << n_rb << " RBs, " << int{n_symbols} << " symbols");
      const bool in_table = (n_rb == 24 && n_symbols != 1) || (n_rb == 48 && n_symbols != 3);
      PdcchPdu pdu = valid;
      pdu.bwp_size = n_rb;
      pdu.n_symbols = n_symbols;
      grid.clear();
      EXPECT_EQ(encode(0, slot_of(0), pdu, grid), in_table ? 0 : 1);
      EXPECT_EQ(is_empty(grid), !in_table);
    }
  }

  using Change = std::function<void(PdcchPdu&)>;
  const std::pair<const char*, Change> changes[] = {
      {"no RB", [](PdcchPdu& p) { p.bwp_size = 0; }},
      {"no interleaving", [](PdcchPdu& p) { p.cce_reg_mapping = kCceRegNonInterleaved; }},
      {"L = 2", [](PdcchPdu& p) { p.reg_bundle_size = 2; }},
      // 24 RBs of three symbols are 72 REGs: other CORESETs may have these.
      {"R = 3",
       [](PdcchPdu& p) {
         p.bwp_size = 24;
         p.n_symbols = 3;
         p.interleaver_size = 3;
       }},
      {"R = 6",
       [](PdcchPdu& p) {
         p.bwp_size = 24;
         p.n_symbols = 3;
         p.interleaver_size = 6;
       }},
      {"wideband DM-RS", [](PdcchPdu& p) { p.precoder_granularity = kPrecoderAllContiguousRbs; }},
  };
  grid.clear();
  for (const auto& [name, change] : changes) {
    SCOPED_TRACE(name);
    PdcchPdu pdu = valid;
    change(pdu);
    EXPECT_EQ(encode(0, slot_of(0), pdu, grid), 1);
    EXPECT_TRUE(is_empty(grid));
  }
}

// 96 RBs of two symbols are 32 CCEs: only the standard keeps a DCI from taking them all.
TEST(PdcchValidation, SixteenIsTheHighestLevel) {
  PdcchPdu pdu = small_pdu();
  pdu.dci.pop_back();
  pdu.n_symbols = 2;
  pdu.freq_domain_bitmap = uint64_t{0xFFFF} << 29;
  pdu.dci[0].aggregation_level = 32;
  ResourceGrid grid(1, 106);
  EXPECT_EQ(encode(0, slot_of(0), pdu, grid), 1);
  EXPECT_TRUE(is_empty(grid));
  pdu.dci[0].aggregation_level = 16;
  pdu.dci[0].cce_index = 16;
  EXPECT_EQ(encode(0, slot_of(0), pdu, grid), 0);
  EXPECT_FALSE(is_empty(grid));
}

TEST(PdcchValidation, OffsetToCarrierStaysInItsRange) {
  PdcchPdu pdu = small_pdu();
  pdu.bwp_start_crb = 2199;
  ResourceGrid grid(1, 106);
  ASSERT_EQ(encode(2199, slot_of(0), pdu, grid), 0);
  Receiver receiver(2199, 0, pdu, grid);
  EXPECT_TRUE(receiver.find(pdu.dci[0]));
  EXPECT_TRUE(receiver.find(pdu.dci[1]));
  EXPECT_TRUE(receiver.is_rest_empty());
  EXPECT_DEATH(static_cast<void>(PdcchEncoder(2200)), "offset_to_carrier");
}

TEST(PdcchValidation, OneInvalidDciDoesNotStopTheOthers) {
  using Change = std::function<void(DciPdu&)>;
  const std::pair<const char*, Change> changes[] = {
      {"level 0", [](DciPdu& d) { d.aggregation_level = 0; }},
      {"level 3", [](DciPdu& d) { d.aggregation_level = 3; }},
      {"level 32",
       [](DciPdu& d) {
         d.aggregation_level = 32;
         d.cce_index = 0;
       }},
      {"level above the CORESET",
       [](DciPdu& d) {
         d.aggregation_level = 16;
         d.cce_index = 0;
       }},
      {"behind the CORESET", [](DciPdu& d) { d.cce_index = 8; }},
      {"not a multiple of the level", [](DciPdu& d) { d.cce_index = 3; }},
      {"11 bits", [](DciPdu& d) { d.payload_bits = 11; }},
      {"141 bits", [](DciPdu& d) { d.payload_bits = 141; }},
      // K = 124 > E = 108.
      {"100 bits in one CCE",
       [](DciPdu& d) {
         d.aggregation_level = 1;
         d.payload_bits = 100;
       }},
  };
  PdcchPdu alone = small_pdu();
  alone.dci.pop_back();
  // CRBs 0 to 23 and 30 to 53: DM-RS of the invalid DCI would show in the second set.
  alone.freq_domain_bitmap = uint64_t{0b1'1110'1111} << 36;
  ResourceGrid expected(1, 106);
  for (const uint8_t granularity : {kPrecoderRegBundle, kPrecoderAllContiguousRbs}) {
    alone.precoder_granularity = granularity;
    expected.clear();
    ASSERT_EQ(encode(0, slot_of(0), alone, expected), 0);
    for (const auto& [name, change] : changes) {
      SCOPED_TRACE(name);
      const PdcchPdu valid = small_pdu();
      PdcchPdu pdu = alone;
      pdu.dci.clear();
      pdu.dci.push_back(valid.dci[1]);
      change(pdu.dci[0]);
      pdu.dci.push_back(valid.dci[0]);
      ResourceGrid grid(1, 106);
      EXPECT_EQ(encode(0, slot_of(0), pdu, grid), 0b01);
      EXPECT_TRUE(is_equal(grid, expected));
    }
  }
}

}  // namespace
}  // namespace gstack::phy
