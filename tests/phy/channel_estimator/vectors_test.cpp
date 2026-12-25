// The transmissions of tests/vectors/uplink (T3), which come from an independent model of the UE,
// through a known channel without noise: the estimate has to be that channel and the equalizer has
// to return the data that were sent, in the order in which they were mapped. This fixes positions,
// sequences, ports and power of the DM-RS.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "common/rt/guard.h"
#include "common/types.h"
#include "phy/common/resource_grid.h"
#include "phy/uplink/channel_estimator.h"
#include "phy/uplink/equalizer.h"
#include "tests/common/rt_guard/require.h"
#include "tests/phy/channel_estimator/uplink_channel.h"
#include "tests/vectors/io/vector_file.h"

GSTACK_REQUIRE_RT_GUARD();

namespace gstack::phy {
namespace {

using test::cf64;
using vectors::Case;
using vectors::VectorFile;

constexpr size_t kMaxRb = 106;

template <class T>
T field(const Case& c, const char* name) {
  return static_cast<T>(c[name].integer());
}

// Runs of neighbouring values of an ascending list.
StaticVector<RbBlock, kMaxRbBlocks> to_blocks(std::span<const uint16_t> rbs, int shift) {
  StaticVector<RbBlock, kMaxRbBlocks> blocks;
  for (const uint16_t rb : rbs) {
    const auto first = static_cast<uint16_t>(rb + shift);
    if (blocks.empty() ||
        blocks[blocks.size() - 1].first_rb + blocks[blocks.size() - 1].n_rb != first) {
      blocks.push_back({first, 0});
    }
    ++blocks[blocks.size() - 1].n_rb;
  }
  return blocks;
}

struct Transmission {
  UplinkSignal signal{};
  ResourceGrid grid{1, kMaxRb};
  std::vector<std::vector<cf32>> data{kSymbolsPerSlot};  // of every OFDM symbol, in mapping order
};

Transmission pusch(const Case& c) {
  Transmission t;
  UplinkSignal& s = t.signal;
  s.dmrs_port = field<uint8_t>(c, "dmrs_port");
  s.n_cdm_groups_no_data = field<uint8_t>(c, "n_cdm_groups_no_data");
  s.slot = field<uint8_t>(c, "slot");
  s.n_scid = field<uint8_t>(c, "n_scid");
  s.dmrs_scrambling_id = field<uint16_t>(c, "dmrs_scrambling_id");
  s.grid_start_crb = field<uint16_t>(c, "offset_to_carrier");
  const auto carrier_n_rb = field<size_t>(c, "carrier_n_rb");
  t.grid.resize(1, carrier_n_rb);

  const auto& prb = c["prb"];
  const size_t n_hops = prb.shape()[0];
  const size_t n_rb = prb.shape()[1];
  const std::span<const uint16_t> prbs = prb.array<uint16_t>();
  const int to_grid = field<int>(c, "bwp_start") - s.grid_start_crb;
  s.blocks = to_blocks(prbs.first(n_rb), to_grid);
  const auto start = field<uint8_t>(c, "start_symbol");
  const auto length = field<uint8_t>(c, "n_symbols");
  const auto dmrs = field<uint16_t>(c, "dmrs_symbol_mask");
  // TS 38.214 V17.16.0 6.3.1: the first hop has floor(length / 2) symbols.
  const auto first_length = static_cast<uint8_t>(n_hops == 2 ? length / 2 : length);
  s.hops.push_back({start, first_length, dmrs, 0});
  if (n_hops == 2) {
    s.hops.push_back({static_cast<uint8_t>(start + first_length),
                      static_cast<uint8_t>(length - first_length), dmrs,
                      static_cast<int16_t>(prbs[n_rb] - prbs[0])});
  }

  const std::span<const uint8_t> owner = c["owner"].array<uint8_t>();
  const std::span<const cf32> re = c["re"].array<cf32>();
  size_t next = 0;
  t.grid.clear();
  for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
    const std::span<cf32> symbol = t.grid.symbol(0, l);
    for (size_t k = 0; k < symbol.size(); ++k) {
      const uint8_t kind = owner[l * symbol.size() + k];
      if (kind == 0) {
        continue;
      }
      symbol[k] = re[next];
      if (kind != 1) {
        t.data[l].push_back(re[next]);
      }
      ++next;
    }
  }
  EXPECT_EQ(next, re.size());
  return t;
}

void expect_received(const Transmission& t, size_t n_antennas, uint64_t seed) {
  const size_t n_subcarriers = t.grid.n_subcarriers();
  std::mt19937_64 random(seed);
  const test::ChannelSpec channel{.paths = {}, .doppler_hz = 0, .delay_ns = 700, .cfo_hz = 0};
  std::vector<test::Response> responses;
  ResourceGrid received(n_antennas, kMaxRb);
  received.resize(n_antennas, t.grid.n_rb());
  for (size_t a = 0; a < n_antennas; ++a) {
    responses.emplace_back(channel, n_subcarriers, random);
  }
  test::receive(t.grid, responses, 0, random, received);

  static ChannelEstimator estimator(kMaxRb);
  ChannelEstimate estimate(n_antennas, kMaxRb);
  std::vector<cf32> symbols(n_subcarriers);
  std::vector<float> noise_var(n_subcarriers);
  {
    const rt::RtScope scope;
    estimator.estimate(received, t.signal, estimate);
  }
  EXPECT_NEAR(static_cast<double>(estimate.channel_power()), 1, 2e-3);
  EXPECT_LT(static_cast<double>(estimate.noise_var()), 1e-5);
  EXPECT_NEAR(static_cast<double>(estimate.timing_offset_ns()), 700, 1);

  for (size_t l = 0; l < kSymbolsPerSlot; ++l) {
    const std::vector<cf32>& sent = t.data[l];
    ASSERT_EQ(count_data_res(estimate, l), sent.size()) << l;
    size_t n = 0;
    {
      const rt::RtScope scope;
      n = equalize(received, estimate, l, symbols, noise_var);
    }
    ASSERT_EQ(n, sent.size()) << l;
    double worst = 0;
    for (size_t i = 0; i < n; ++i) {
      worst = std::max(worst, std::abs(cf64(symbols[i]) - cf64(sent[i])));
    }
    // 1/10 of the distance between two points of 256QAM, 2 / sqrt(170).
    EXPECT_LT(worst, 0.015) << l;
  }
}

TEST(UplinkVectors, Pusch) {
  size_t cases = 0;
  for (const char* name : {"uplink/pusch.vec", "uplink/pusch_uci.vec"}) {
    const VectorFile file = VectorFile::open(name);
    for (const Case& c : file.cases()) {
      SCOPED_TRACE(std::string(name) + " " + std::string(c.name()));
      const Transmission t = pusch(c);
      expect_received(t, 1, cases);
      expect_received(t, 2, cases);
      ++cases;
    }
  }
  EXPECT_GT(cases, 60U);
}

}  // namespace
}  // namespace gstack::phy
