// The DL row of docs/phy.md 8.2: the samples that L1 sends for the vectors of the DL.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "tests/phy/backend/checks.h"
#include "tests/phy/backend/downlink_cell.h"
#include "tests/phy/backend/messages_from_vectors.h"
#include "tests/vectors/io/vector_file.h"

namespace gstack::phy::backend {
namespace {

using vectors::Case;
using vectors::VectorFile;

constexpr BenchOptions kDownlinkOnly{.is_downlink_only = true};
// Slot 4 of a 7D1S2U period, so that no UL slot begins before the first messages are written.
constexpr int64_t kLead = 6;

// The slots of the file in the frame that begins at `frame`; all others until `last` have a message
// without a PDU.
void check_cell(const L1Factory& factory, const char* name, int64_t frame,
                const std::vector<int64_t>& filled, int64_t last) {
  const DownlinkCell cell(name);
  Bench bench(factory, cell.config(), kDownlinkOnly);
  bench.start(frame - kLead);
  for (const int64_t slot : filled) {
    cell.fill(bench, frame + slot);
  }
  bench.run_until(last);
  for (int64_t slot = frame - kLead; slot <= last; ++slot) {
    if (dl_symbols(cell.config().tdd, slot) != 0) {
      const bool is_filled = std::ranges::find(filled, slot - frame) != filled.end();
      expect_sent(bench, slot,
                  is_filled ? cell.grid(static_cast<uint32_t>(slot - frame)) : cell.state(slot));
    }
  }
}

// The SFN wraps between the two SSBs. Periodic CSI-RS with and without a message that has PDUs.
void cell_20mhz(const L1Factory& factory) {
  constexpr int64_t kFrame = 1022 * kSlotsPerFrame;
  check_cell(factory, "20mhz", kFrame, {0, 1, 7, 10, 11, 12}, kFrame + 2 * kSlotsPerFrame + 13);
}

void cell_40mhz(const L1Factory& factory) {
  constexpr int64_t kFrame = 1022 * kSlotsPerFrame;
  check_cell(factory, "40mhz", kFrame, {0, 5, 6, 11}, kFrame + 2 * kSlotsPerFrame + 13);
}

// The SSB has index 1 and lies inside of a PDSCH.
void ssb_inside_pdsch(const L1Factory& factory) {
  constexpr int64_t kFrame = 1024 * kSlotsPerFrame;
  check_cell(factory, "20mhz_ssb1", kFrame, {0}, kFrame + 10);
}

// One channel of a file of tests/reference/downlink, alone in a cell. An odd SFN has no SSB.
template <class Fill>
void check_channel(const L1Factory& factory, const Case& c, const Fill& fill) {
  SCOPED_TRACE(std::string(c.name()));
  CellShape shape{.n_rb = static_cast<uint16_t>(c["n_rb"].integer()),
                  .offset_to_carrier = static_cast<uint16_t>(c["offset_to_carrier"].integer())};
  const vectors::Field* const dmrs = c.find("dmrs_symbol_mask");
  if (dmrs != nullptr && (dmrs->integer() & 0b1100) == 0b1000) {
    shape.dmrs_type_a_position = 3;
  }
  // TS 38.211 V17.11.0 7.3.2.2: three symbols only in such a cell.
  if (c.find("cce_reg_mapping") != nullptr && c["n_symbols"].integer() == 3) {
    shape.dmrs_type_a_position = 3;
  }
  const ConfigRequest cell = make_cell(shape);
  const int64_t slot = kSlotsPerFrame + c["slot"].integer();
  Bench bench(factory, cell, kDownlinkOnly);
  bench.start((slot - 1) / 10 * 10 + 4 - 10);
  fill(bench, slot);
  bench.run_until(slot);
  Grid expected(cell.carrier_n_rb);
  expected.add(c["grid"], static_cast<size_t>(c["first_symbol"].integer()));
  expect_sent(bench, slot, expected);
}

// Whether a 7D1S2U cell with its SSB in symbols 2 to 5 sends such a slot, and whether DciPdu can
// describe it, which has one identity for the DCI and its DM-RS. l1/downlink.vec makes up for what
// is left out.
bool fits(const Case& c) {
  const TddPattern tdd = make_cell({}).tdd;
  const auto end = static_cast<uint32_t>(c["first_symbol"].integer()) + c["grid"].shape()[0];
  const vectors::Field* const around_ssb = c.find("rate_match_ssb");
  if (const vectors::Field* const dmrs_id = c.find("dmrs_id"); dmrs_id != nullptr) {
    const std::span<const uint16_t> ids = c["scrambling_id"].array<uint16_t>();
    if (std::ranges::any_of(ids, [&](uint16_t id) { return id != dmrs_id->integer(); })) {
      return false;
    }
  }
  return (dl_symbols(tdd, c["slot"].integer()) >> (end - 1) & 1) != 0 &&
         (around_ssb == nullptr || around_ssb->integer() == 0);
}

template <class Fill>
void check_file(const L1Factory& factory, const char* name, const std::string& prefix,
                size_t expected_cases, const Fill& fill) {
  const VectorFile file = VectorFile::open(name);
  size_t cases = 0;
  for (const Case& c : file.cases()) {
    if (c.name().substr(0, prefix.size()) == prefix && fits(c)) {
      check_channel(factory, c, [&](Bench& bench, int64_t slot) { fill(c, bench, slot); });
      ++cases;
    }
  }
  EXPECT_EQ(cases, expected_cases) << "cases of " << name;
}

void pdcch_vectors(const L1Factory& factory) {
  const auto fill = [](const Case& c, Bench& bench, int64_t slot) {
    bench.dl(slot).dl_tti.pdcch.push_back(pdcch_of(c));
  };
  check_file(factory, "downlink/pdcch.vec", "", 7, fill);
  check_file(factory, "l1/downlink.vec", "pdcch/", 2, fill);  // three symbols
}

void pdsch_vectors(const L1Factory& factory) {
  check_file(factory, "downlink/pdsch.vec", "", 10, [](const Case& c, Bench& bench, int64_t slot) {
    bench.dl(slot).dl_tti.pdsch.push_back(pdsch_of(c, 5));
    bench.add_tb(slot, 5, c["tb"].packed_bits());
  });
}

void csi_rs_vectors(const L1Factory& factory) {
  check_file(factory, "downlink/csi_rs.vec", "", 6, [](const Case& c, Bench& bench, int64_t slot) {
    bench.dl(slot).dl_tti.csi_rs.push_back(csi_rs_of(c));
  });
}

constexpr std::array<L1Check, 6> kChecks = {{
    {"Cell20MHz", Row::Downlink, cell_20mhz},
    {"Cell40MHz", Row::Downlink, cell_40mhz},
    {"SsbInsidePdsch", Row::Downlink, ssb_inside_pdsch},
    {"PdcchVectors", Row::Downlink, pdcch_vectors},
    {"PdschVectors", Row::Downlink, pdsch_vectors},
    {"CsiRsVectors", Row::Downlink, csi_rs_vectors},
}};

}  // namespace

std::span<const L1Check> downlink_checks() noexcept { return kChecks; }

}  // namespace gstack::phy::backend
