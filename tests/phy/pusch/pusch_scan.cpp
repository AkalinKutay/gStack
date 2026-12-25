// Throughput of the reference channels of TS 38.104 V17.23.0 8.2.1 around their SNR, and the
// distance to the requirement. Started by hand:
//   phy_pusch_scan <slots per point> <n_rx> [channel, from 0]
// or, with "narrow" as the channel, the BLER of a few resource blocks at the lowest MCS and what a
// wrong timing advance costs there.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>

#include "phy/api/messages.h"
#include "tests/phy/channel_estimator/uplink_channel.h"
#include "tests/phy/pusch/pusch_chain.h"
#include "tests/phy/pusch/pusch_link.h"
#include "tests/phy/pusch/pusch_pdus.h"
#include "tests/phy/pusch/reference_channels.h"

namespace {

using namespace gstack::phy;

test::LinkResult measure(test::PuschChain& chain, const test::ReferenceChannel& c, size_t n_rx,
                         double snr_db, int n_slots) {
  constexpr int kStretch = 20;
  test::LinkResult sum;
  for (int i = 0; i < n_slots / kStretch; ++i) {
    const test::LinkResult r = test::run_link(chain, test::cell_of(c), test::pdu_of(c),
                                              {.paths = c.paths, .doppler_hz = c.doppler_hz}, n_rx,
                                              snr_db, kStretch, 1000U + static_cast<uint64_t>(i));
    sum.slots += r.slots;
    sum.tbs_right += r.tbs_right;
    sum.first += r.first;
    sum.first_wrong += r.first_wrong;
    sum.dtx += r.dtx;
  }
  return sum;
}

// Goes down from a guess until 70 % are missed, or up until they are reached: the crossing lies
// between the last two points.
void scan(const test::ReferenceChannel& c, size_t n_rx, int n_slots) {
  constexpr double kStepDb = 0.5;
  constexpr double kGoal = 0.7;
  test::PuschChain chain(n_rx);
  const auto throughput = [&](double snr_db) {
    const test::LinkResult r = measure(chain, c, n_rx, snr_db, n_slots);
    std::printf("  %s %5.1f dB: throughput %.3f, first BLER %.3f, DTX %d\n", c.name, snr_db,
                r.throughput(), r.first_bler(), r.dtx);
    return r.throughput();
  };
  double snr_db = c.snr_db - (n_rx == 2 ? 2.5 : -1.5);
  double value = throughput(snr_db);
  const bool down = value >= kGoal;
  double above_db = 0;
  double above = 0;
  double below_db = 0;
  double below = 0;
  for (;;) {
    (value >= kGoal ? above_db : below_db) = snr_db;
    (value >= kGoal ? above : below) = value;
    if ((value >= kGoal) != down) {
      break;
    }
    snr_db += down ? -kStepDb : kStepDb;
    value = throughput(snr_db);
  }
  const double at = below_db + (above_db - below_db) * (kGoal - below) / (above - below);
  std::printf("%s, %zu RX: 70 %% at %.2f dB, requirement %.1f dB, margin %.2f dB\n", c.name, n_rx,
              at, c.snr_db, c.snr_db - at);
  std::fflush(stdout);
}

void scan_narrow(size_t n_rx, int n_slots) {
  test::PuschChain chain(n_rx);
  int undetected = 0;
  int failed = 0;
  for (const test::NarrowPusch& c : test::kNarrowPuschs) {
    const PuschPdu pdu = test::pdu_of(c);
    std::printf("%s, %u bits, %zu RX: BLER (DTX) without delay, at -1 us and +1 us\n", c.name,
                8 * pdu.tb_size_bytes, n_rx);
    for (double snr_db = -7; snr_db <= 0; snr_db += 1) {
      std::printf("  %5.1f dB:", snr_db);
      for (const double delay_ns : {0.0, -1000.0, 1000.0}) {
        const test::SingleResult r =
            test::run_single(chain, test::cell_of(c), pdu, {.paths = {}, .delay_ns = delay_ns},
                             n_rx, snr_db, n_slots, 1);
        std::printf("  %.4f (%.4f)", r.bler(), r.dtx / static_cast<double>(r.slots));
        undetected += r.undetected;
        failed += r.lost - r.dtx;
      }
      std::printf("\n");
      std::fflush(stdout);
    }
  }
  std::printf("wrong TBs with a right CRC: %d of %d that failed in the decoder\n", undetected,
              failed);
}

void run(int argc, char** argv) {
  const int n_slots = argc > 1 ? std::atoi(argv[1]) : 400;
  const size_t n_rx = argc > 2 && std::atoi(argv[2]) == 1 ? 1 : 2;
  if (argc > 3 && std::strcmp(argv[3], "narrow") == 0) {
    scan_narrow(n_rx, n_slots);
    return;
  }
  const int only = argc > 3 ? std::atoi(argv[3]) : -1;
  int index = 0;
  for (const test::ReferenceChannel& c : test::kReferenceChannels) {
    if (only < 0 || only == index) {
      scan(c, n_rx, n_slots);
    }
    ++index;
  }
}

}  // namespace

int main(int argc, char** argv) {
  try {
    run(argc, argv);
    return 0;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "phy_pusch_scan: %s\n", error.what());
    return 2;
  }
}
