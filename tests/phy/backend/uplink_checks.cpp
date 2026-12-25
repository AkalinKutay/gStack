// The UL row of docs/phy.md 8.2: what L1 finds in the signals of the vectors, first with little
// noise and then at the limits of docs/phy.md 8.4.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <numbers>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "tests/phy/backend/air.h"
#include "tests/phy/backend/checks.h"
#include "tests/phy/backend/messages_from_vectors.h"
#include "tests/phy/backend/uplink_signals.h"
#include "tests/vectors/io/vector_file.h"

namespace gstack::phy::backend {
namespace {

using vectors::Case;
using vectors::VectorFile;

constexpr int64_t kFirstSlot = 4;  // of the cell; see kLead in downlink_checks.cpp

using Bits = std::vector<uint8_t>;

// Everything that L1 undoes for the carrier frequency, and nothing of it.
constexpr std::array<uint32_t, 2> kCenters = {kTurningCenter, 640'000};

// A few samples late and some hundred Hz off, far from what disturbs a receiver.
constexpr Path kGoodPath{.snr_db = 38, .delay_samples = 6, .cfo_hz = 150};

std::vector<cs16> receive(const Bench& bench, int64_t slot, const std::vector<cf64>& signal,
                          const Path& path, uint64_t seed) {
  Air air(bench.carrier(), bench.cell().n_rx, path, seed);
  const auto length = static_cast<uint32_t>(bench.carrier().slot_samples());
  return air.pass(slot_start_sample(slot, length), signal);
}
std::vector<cs16> receive(const Bench& bench, int64_t slot, const Grid& grid, const Path& path,
                          uint64_t seed) {
  return receive(bench, slot, modulate(bench.carrier(), slot_point(slot).slot, grid), path, seed);
}

double delay_ns(const Bench& bench, const Path& path) {
  return 1e9 * path.delay_samples / bench.carrier().sample_rate_hz();
}

Bits bits_or_none(const Case& c, const char* name) {
  return c.find(name) == nullptr ? Bits{} : c[name].unpack_bits();
}

// n_soft_bits: of one or two UCI bits, without the placeholders. docs/phy.md 3.4 sets the threshold
// for them so that fewer than 48 may count as DTX.
void expect_part(const UciEntry& entry, const UciPart& part, const Bits& sent, const char* name,
                 int64_t n_soft_bits = 48) {
  if (sent.empty() ||
      (sent.size() <= 2 && n_soft_bits < 48 && part.detection.state == DetState::Dtx)) {
    return;
  }
  EXPECT_EQ(part.detection.state, DetState::Present) << name;
  EXPECT_NE(part.crc, CrcStatus::Fail) << name;
  EXPECT_EQ(Bench::bits(entry, part), sent) << name;
}

// --- PUSCH ---------------------------------------------------------------------------------------

void expect_pusch(Bench& bench, uint32_t handle, const Case& c, const Path& path) {
  const CrcEntry& crc = bench.crc(handle);
  EXPECT_EQ(crc.pusch.state, DetState::Present);
  // Alone, redundancy versions 1 and 2 lack most of the information bits at the rates of the file,
  // and with LBRM version 3 lacks some: whether they can be decoded is up to L1 (docs/phy.md 6.1).
  const int64_t rv = c["rv"].integer();
  if (rv == 0 || (rv == 3 && c["tbs_lbrm"].integer() == 0)) {
    EXPECT_TRUE(crc.tb_ok);
  }
  if (crc.tb_ok) {
    EXPECT_EQ(bench.tb(handle), packed_field(c, "tb"));
  }
  EXPECT_EQ(crc.n_cb, c["code_blocks"].integer());
  EXPECT_NEAR(crc.timing_offset_ns, delay_ns(bench, path), 60);
  if (bench.uci(handle) != nullptr) {
    const UciEntry& uci = *bench.uci(handle);
    // Of the same signal.
    EXPECT_NEAR(uci.sinr_db, crc.sinr_db, 0.5);
    EXPECT_NEAR(uci.rssi_dbfs, crc.rssi_dbfs, 0.5);
    EXPECT_NEAR(uci.timing_offset_ns, crc.timing_offset_ns, 10);
    // Two bits of every symbol are no placeholders, TS 38.212 V17.13.0 Tables 5.3.3.1-1, 5.3.3.2-1.
    const auto soft_bits = [&](const char* elements) { return 2 * c[elements].integer(); };
    expect_part(uci, uci.harq, bits_or_none(c, "harq"), "HARQ-ACK", soft_bits("q_harq"));
    expect_part(uci, uci.csi1, bits_or_none(c, "csi1"), "CSI part 1", soft_bits("q_csi1"));
    expect_part(uci, uci.csi2, bits_or_none(c, "csi2"), "CSI part 2", soft_bits("q_csi2"));
  }
}

// Every case has a frame of its own; those that agree in what the cell fixes share one.
void check_pusch_file(const L1Factory& factory, uint32_t center, const char* name,
                      const std::string& prefix, size_t expected_cases) {
  SCOPED_TRACE(testing::Message() << "center " << center);
  const VectorFile file = VectorFile::open(name);
  std::map<std::array<int64_t, 3>, std::vector<const Case*>> by_cell;
  for (const Case& c : file.cases()) {
    if (c.name().substr(0, prefix.size()) != prefix) {
      continue;
    }
    by_cell[{c["carrier_n_rb"].integer(), c["offset_to_carrier"].integer(),
             c["dmrs_type_a_position"].integer()}]
        .push_back(&c);
  }
  size_t cases = 0;
  for (const auto& [shape, list] : by_cell) {
    const ConfigRequest cell = make_cell({.n_rb = static_cast<uint16_t>(shape[0]),
                                          .offset_to_carrier = static_cast<uint16_t>(shape[1]),
                                          .dmrs_type_a_position = static_cast<uint8_t>(shape[2]),
                                          .center_arfcn = center});
    // L2 holds all TBs until the end: each of them needs a block of its own.
    Bench bench(factory, cell, {.keep_rx_data = true});
    bench.start(kFirstSlot);
    std::vector<uint32_t> handles;
    int64_t slot = 0;
    for (size_t i = 0; i < list.size(); ++i) {
      const Case& c = *list[i];
      slot = static_cast<int64_t>(i) * kSlotsPerFrame + c["slot"].integer();
      PuschPdu pdu = pusch_of(c);
      pdu.new_data = true;
      handles.push_back(bench.add(slot, pdu));
      bench.receive(slot, receive(bench, slot, pusch_grid(c), kGoodPath, i));
    }
    bench.run_slot(slot);
    for (size_t i = 0; i < list.size(); ++i) {
      SCOPED_TRACE(std::string(list[i]->name()));
      expect_pusch(bench, handles[i], *list[i], kGoodPath);
      ++cases;
    }
  }
  EXPECT_EQ(cases, expected_cases) << "cases of " << name;
}

void pusch_vectors(const L1Factory& factory) {
  for (const uint32_t center : kCenters) {
    check_pusch_file(factory, center, "uplink/pusch.vec", "", 36);
  }
}
void pusch_uci_vectors(const L1Factory& factory) {
  for (const uint32_t center : kCenters) {
    check_pusch_file(factory, center, "uplink/pusch_uci.vec", "", 38);
    check_pusch_file(factory, center, "l1/uplink.vec", "uci/", 14);
  }
}

// --- PUCCH ---------------------------------------------------------------------------------------

struct SentPucch {
  const Case* c;
  uint32_t handle;
  bool wants_sr;  // the PDU has a bit for the SR
};

Bits harq_of(const Case& c) {
  switch (c.name().at(1)) {
    case '0':
      return bits_or_none(c, "harq");
    case '1':
      return c["bits"].unpack_bits();
    default:
      break;
  }
  const Bits all = c["uci"].unpack_bits();
  return {all.begin(), all.begin() + c["harq_bits"].integer()};
}

Bits sr_of(const Case& c) {
  if (c.name().at(1) == '0') {
    return {static_cast<uint8_t>(c["positive_sr"].integer())};
  }
  const Bits all = c["uci"].unpack_bits();
  const auto first = all.begin() + c["harq_bits"].integer();
  return {first, first + c["sr_bits"].integer()};
}

void expect_pucch(Bench& bench, const SentPucch& sent) {
  SCOPED_TRACE(std::string(sent.c->name()));
  const UciEntry& uci = *bench.uci(sent.handle);
  expect_part(uci, uci.harq, harq_of(*sent.c), "HARQ-ACK");
  if (sent.wants_sr) {
    expect_part(uci, uci.sr, sr_of(*sent.c), "SR");
  }
  if (sent.c->name().at(1) == '2') {
    const Bits all = sent.c->operator[]("uci").unpack_bits();
    const auto size = sent.c->operator[]("csi1_bits").integer();
    expect_part(uci, uci.csi1, {all.end() - size, all.end()}, "CSI part 1");
  }
}

// Formats 0 and 1 side by side in pairs of resource blocks, i and 50 - i, as many as there are; a
// case of format 2 alone. The slots of the file that are UL slots in the cell.
void check_pucch(const L1Factory& factory, const ConfigRequest& cell, const TddPattern& tdd,
                 const std::vector<const Case*>& list) {
  ConfigRequest config = cell;
  config.tdd = tdd;
  Bench bench(factory, config);
  bench.start(kFirstSlot);
  std::vector<SentPucch> sent;
  int64_t frame = 0;
  int64_t slot = 0;
  std::map<int64_t, Grid> grids;
  constexpr uint16_t kPairs = 16;
  uint16_t pair = 0;
  int64_t slot_of_pairs = -1;
  for (const Case* const c : list) {
    const bool alone = c->name().at(1) == '2';
    const int64_t slot_in_frame = (*c)["slot"].integer();
    if (alone || pair == kPairs || slot_of_pairs != slot_in_frame) {
      ++frame;
      pair = 0;
      slot_of_pairs = alone ? -1 : slot_in_frame;
    }
    slot = frame * kSlotsPerFrame + slot_in_frame;
    PucchPdu pdu = pucch_of(*c, config, pair, static_cast<uint16_t>(50 - pair));
    // Every second format 0 without an SR leaves room for one: it is negative.
    if (pdu.format == 0 && pdu.harq_bits != 0 && pair % 2 == 1) {
      pdu.sr_bits = 1;
    }
    ++pair;
    sent.push_back({.c = c, .handle = bench.add(slot, pdu), .wants_sr = pdu.sr_bits != 0});
    grids.try_emplace(slot, config.carrier_n_rb).first->second += pucch_grid(*c, config, pdu);
  }
  Path path = kGoodPath;
  path.snr_db = 25;
  for (const auto& [at, grid] : grids) {
    bench.receive(at, receive(bench, at, grid, path, static_cast<uint64_t>(at)));
  }
  bench.run_slot(slot);
  for (const SentPucch& entry : sent) {
    expect_pucch(bench, entry);
  }
}

void pucch_vectors(const L1Factory& factory) {
  const VectorFile file = VectorFile::open("uplink/pucch.vec");
  const VectorFile special = VectorFile::open("l1/uplink.vec");
  // Three UL slots and seven symbols: slot 17 is one of them.
  TddPattern longer = make_cell({}).tdd;
  longer.dl_slots = 6;
  longer.ul_slots = 3;
  std::array<std::vector<const Case*>, 4> lists;
  // The special slot has UL symbols as well.
  const std::vector<const Case*> in_special_slot = {
      &special["f0/special_slot"], &special["f1/special_slot"], &special["f2/special_slot"]};
  size_t left_out = 0;
  for (const Case& c : file.cases()) {
    const int64_t slot = c["slot"].integer();
    if (c.name() == "f2/wide") {
      lists[2].push_back(&c);
    } else if (c.name() == "f2/frc_22_bits") {
      lists[1].push_back(&c);
    } else if (slot == 17) {
      lists[3].push_back(&c);
    } else if (slot != 0) {
      lists[0].push_back(&c);
    } else {
      ++left_out;  // slot 0 has the SSB
    }
  }
  EXPECT_EQ(left_out, 12U);
  for (const uint32_t center : kCenters) {
    SCOPED_TRACE(testing::Message() << "center " << center);
    const ConfigRequest cell = make_cell({.center_arfcn = center});
    const ConfigRequest wide = make_cell({.n_rb = 106, .center_arfcn = center});
    const ConfigRequest high =
        make_cell({.n_rb = 106, .offset_to_carrier = 20, .center_arfcn = center});
    check_pucch(factory, cell, cell.tdd, lists[0]);
    check_pucch(factory, wide, wide.tdd, lists[1]);
    check_pucch(factory, high, high.tdd, lists[2]);
    check_pucch(factory, cell, longer, lists[3]);
    check_pucch(factory, cell, cell.tdd, in_special_slot);
  }
}

// An SR of its own on format 1 is the bit 0, TS 38.213 V17.14.0 9.2.4; one that is not sent is DTX.
// So is a HARQ-ACK on any format that nobody has sent.
void pucch_dtx(const L1Factory& factory) {
  const VectorFile file = VectorFile::open("uplink/pucch.vec");
  const Case& request = file["f1/bits_0"];
  const ConfigRequest cell = make_cell({});
  Bench bench(factory, cell);
  bench.start(kFirstSlot);
  const int64_t slot = request["slot"].integer();
  PucchPdu pdu = pucch_of(request, cell, 0, 50);
  pdu.harq_bits = 0;
  pdu.sr_bits = 1;
  const uint32_t positive_handle = bench.add(slot, pdu);
  const Grid grid = pucch_grid(request, cell, pdu);
  pdu.start_prb = 1;
  pdu.second_hop_prb = 49;
  const uint32_t negative_handle = bench.add(slot, pdu);
  std::vector<uint32_t> silent;
  for (const char* const name : {"f0/harq_11_sr0", "f1/bits_11", "f2/harq9_sr1_csi1_n2"}) {
    const auto prb = static_cast<uint16_t>(10 + silent.size());  // format 2 brings its own
    silent.push_back(
        bench.add(slot, pucch_of(file[name], cell, prb, static_cast<uint16_t>(50 - prb))));
  }
  Path path = kGoodPath;
  path.snr_db = 10;
  bench.receive(slot, receive(bench, slot, grid, path, 1));
  bench.run_slot(slot);
  const UciEntry& positive = *bench.uci(positive_handle);
  EXPECT_EQ(positive.sr.detection.state, DetState::Present);
  EXPECT_EQ(Bench::bits(positive, positive.sr), Bits{1});
  EXPECT_EQ(bench.uci(negative_handle)->sr.detection.state, DetState::Dtx);
  for (const uint32_t handle : silent) {
    EXPECT_EQ(bench.uci(handle)->harq.detection.state, DetState::Dtx);
  }
}

// --- PRACH ---------------------------------------------------------------------------------------

uint8_t format_of(const Case& c) {
  // TS 38.211 V17.11.0 Table 6.3.3.2-3: 100 is A2, 159 and 160 are B4.
  return c["config_index"].integer() == 100 ? kPrachFormatA2 : kPrachFormatB4;
}

ConfigRequest prach_cell(const Case& c, uint8_t n_fdm, uint8_t n_rx) {
  ConfigRequest cell =
      make_cell({.n_rb = static_cast<uint16_t>(c["carrier_n_rb"].integer()),
                 .offset_to_carrier = static_cast<uint16_t>(c["offset_to_carrier"].integer()),
                 .n_rx = n_rx});
  cell.prach = {.config_index = static_cast<uint8_t>(c["config_index"].integer()),
                .format = format_of(c),
                .zcz_config = static_cast<uint8_t>(c["zcz_config"].integer()),
                .n_fdm = n_fdm,
                .restricted_set = kUnrestrictedSet,
                .scs_mu = 1,
                .root_sequence_index = static_cast<uint16_t>(c["root_sequence_index"].integer()),
                .freq_start_crb =
                    static_cast<uint16_t>(c["bwp_start"].integer() + c["freq_start_rb"].integer())};
  return cell;
}

PrachPdu prach_pdu(const Case& c, uint8_t fd_occasion) {
  return {.format = format_of(c),
          .start_symbol = static_cast<uint8_t>(c["start_symbol"].integer()),
          .n_occasions_time = 1,
          .fd_occasion = fd_occasion};
}

// Adds the preamble to the samples of a slot, moved up by some subcarriers.
void add_preamble(const Case& c, int64_t subcarriers, uint16_t fft_size, std::vector<cf64>& slot) {
  const std::span<const cf32> preamble = c["samples"].array<cf32>();
  const auto start = static_cast<size_t>(c["start_sample"].integer());
  const int64_t prefix = c["cp"].integer();
  for (size_t n = 0; n < preamble.size(); ++n) {
    const int64_t turn = subcarriers * (static_cast<int64_t>(n) - prefix) % fft_size;
    slot.at(start + n) +=
        cf64(preamble[n]) *
        std::polar(1.0, 2 * std::numbers::pi * static_cast<double>(turn) / fft_size);
  }
}

// T_A in steps of 16 * 64 * Tc / 2, TS 38.213 V17.14.0 4.2.
double timing_advance(double seconds) { return seconds * 1.92e6 * 2; }

void prach_vectors(const L1Factory& factory) {
  const VectorFile file = VectorFile::open("uplink/prach.vec");
  size_t cases = 0;
  double sum_of_errors = 0;  // of T_A
  for (const Case& c : file.cases()) {
    if (c.find("samples") == nullptr) {
      continue;  // the lists of occasions
    }
    SCOPED_TRACE(std::string(c.name()));
    ++cases;
    const auto fd_occasion = static_cast<uint8_t>(c["fd_occasion"].integer());
    const ConfigRequest cell = prach_cell(c, static_cast<uint8_t>(fd_occasion + 1), 1);
    Bench bench(factory, cell);
    bench.start(kFirstSlot);
    const int64_t slot = c["slot"].integer();
    // The other occasion of the pair stays empty.
    for (uint8_t i = 0; i <= fd_occasion; ++i) {
      bench.ul(slot).prach.push_back(prach_pdu(c, i));
    }
    std::vector<cf64> samples(bench.carrier().slot_samples());
    add_preamble(c, 0, cell.fft_size, samples);
    // Whole steps of T_A: 0.26 us are 6 samples of 23.04 MS/s.
    const auto steps = static_cast<uint32_t>(cases % 6 + 1);
    const Path path{.snr_db = 0, .delay_samples = steps * (cell.fft_size / 128U)};
    Air air(bench.carrier(), 1, path, 7);
    bench.receive(slot, air.pass(slot_start_sample(
                                     slot, static_cast<uint32_t>(bench.carrier().slot_samples())),
                                 samples));
    bench.run_slot(slot);
    const std::vector<RachEntry> found = bench.rach(slot);
    ASSERT_EQ(found.size(), 1U);
    EXPECT_EQ(found[0].preamble_index, c["preamble_index"].integer());
    EXPECT_EQ(found[0].fd_occasion, fd_occasion);
    EXPECT_EQ(found[0].start_symbol, c["start_symbol"].integer());
    const double error = found[0].timing_advance - static_cast<double>(steps);
    EXPECT_LE(std::abs(error), 1);
    sum_of_errors += error;
  }
  EXPECT_EQ(cases, 11U);
  EXPECT_LE(std::abs(sum_of_errors / static_cast<double>(cases)), 0.4) << "T_A is biased";
}

// --- Measurements --------------------------------------------------------------------------------

double in_db(double power) { return 10 * std::log10(power); }

// L2 sets MCS, TPC and TA by them. sinr_db, rsrp_dbfs and snr_db: of a resource element at one
// antenna; rssi_dbfs: sum over the resource blocks of a symbol, mean over the antennas; power_dbfs:
// sum over the subcarriers of the preamble, of its strongest path.
void pusch_measurements(const L1Factory& factory) {
  const double element_dbfs = in_db(std::pow(kReAmplitude / kFullScale, 2));
  const ReferenceChannel channel("A3-12");
  for (const uint8_t n_rx : {uint8_t{1}, uint8_t{2}}) {
    Bench bench(factory, channel.cell(n_rx));
    bench.start(kFirstSlot);
    const std::vector<cf64> signal = modulate(bench.carrier(), 8, channel.grid(8, channel.bits(0)));
    int64_t frame = 0;
    float margin_before = 0;
    for (const double snr_db : {0.0, 10.0, 20.0}) {
      float least_margin = 1e9F;
      for (const float cfo_hz : {-250.0F, 250.0F}) {
        SCOPED_TRACE(testing::Message()
                     << int{n_rx} << " antennas, " << snr_db << " dB, " << cfo_hz << " Hz");
        const int64_t slot = frame++ * kSlotsPerFrame + 8;
        const Path path{.snr_db = snr_db, .delay_samples = 6, .cfo_hz = cfo_hz};
        const uint32_t handle = bench.add(slot, channel.pdu(0, true));
        bench.receive(slot, receive(bench, slot, signal, path, 1));
        bench.run_slot(slot);
        const CrcEntry& crc = bench.crc(handle);
        EXPECT_TRUE(crc.tb_ok);
        EXPECT_NEAR(crc.sinr_db, snr_db, 1);
        EXPECT_NEAR(crc.rsrp_dbfs, element_dbfs, 0.7);
        const double elements = 12.0 * bench.cell().carrier_n_rb;
        EXPECT_NEAR(crc.rssi_dbfs, element_dbfs + in_db(elements * (1 + power_of_db(-snr_db))),
                    0.7);
        EXPECT_NEAR(crc.cfo_hz, cfo_hz, 40);
        EXPECT_NEAR(crc.timing_offset_ns, delay_ns(bench, path), 60);
        EXPECT_GE(crc.ldpc_iterations, 1);
        EXPECT_LE(crc.ldpc_iterations, bench.cell().ldpc_max_iterations);
        least_margin = std::min(least_margin, crc.pusch.margin_db);
      }
      EXPECT_GE(least_margin, margin_before + 5) << "a confidence that does not grow with the SNR";
      margin_before = least_margin;
    }
  }
}

struct Mean {
  void add(double value) {
    sum += value;
    ++count;
  }
  double value() const { return sum / count; }
  double sum = 0;
  int count = 0;
};

void pucch_measurements(const L1Factory& factory) {
  const double element_dbfs = in_db(std::pow(kReAmplitude / kFullScale, 2));
  const VectorFile file = VectorFile::open("uplink/pucch.vec");
  for (const uint8_t n_rx : {uint8_t{1}, uint8_t{2}}) {
    const ConfigRequest cell = make_cell({.n_rx = n_rx});
    for (const char* const name : {"f0/harq_1_sr0", "f1/bits_10", "f2/harq9_sr1_csi1_n2"}) {
      const Case& c = file[name];
      const bool is_format2 = c.name().at(1) == '2';
      Bench bench(factory, cell);
      bench.start(kFirstSlot);
      const PucchPdu pdu = pucch_of(c, cell, 4, 40);
      const std::vector<cf64> signal = modulate(
          bench.carrier(), static_cast<uint32_t>(c["slot"].integer()), pucch_grid(c, cell, pdu));
      int64_t frame = 0;
      for (const double snr_db : {5.0, 10.0}) {
        SCOPED_TRACE(testing::Message()
                     << name << ", " << int{n_rx} << " antennas, " << snr_db << " dB");
        const Path path{.snr_db = snr_db, .delay_samples = 6};
        Mean sinr, rssi, timing;
        for (int i = 0; i < 24; ++i) {
          const int64_t slot = frame++ * kSlotsPerFrame + c["slot"].integer();
          const uint32_t handle = bench.add(slot, pdu);
          bench.receive(slot, receive(bench, slot, signal, path, static_cast<uint64_t>(i)));
          bench.run_slot(slot);
          const UciEntry& uci = *bench.uci(handle);
          EXPECT_EQ(uci.harq.detection.state, DetState::Present);
          sinr.add(static_cast<double>(uci.sinr_db));
          rssi.add(static_cast<double>(uci.rssi_dbfs) - in_db(12.0 * pdu.n_rb));
          timing.add(uci.timing_offset_ns);
        }
        EXPECT_NEAR(sinr.value(), snr_db, 1.5);
        EXPECT_NEAR(rssi.value(), element_dbfs + in_db(1 + power_of_db(-snr_db)), 1);
        if (is_format2) {  // L2 makes no TA commands from the other two
          EXPECT_NEAR(timing.value(), delay_ns(bench, path), 100);
        }
      }
    }
  }
}

void prach_measurements(const L1Factory& factory) {
  const double element_dbfs = in_db(std::pow(kReAmplitude / kFullScale, 2));
  const VectorFile file = VectorFile::open("uplink/prach.vec");
  for (const char* const name : {"a2_20mhz/p1", "b4_20mhz/p44"}) {
    const Case& c = file[name];
    for (const uint8_t n_rx : {uint8_t{1}, uint8_t{2}}) {
      const ConfigRequest cell = prach_cell(c, 1, n_rx);
      Bench bench(factory, cell);
      bench.start(kFirstSlot);
      const auto length = static_cast<uint32_t>(bench.carrier().slot_samples());
      std::vector<cf64> samples(length);
      add_preamble(c, 0, cell.fft_size, samples);
      int64_t frame = 0;
      // At a high SNR, what the preamble leaves at other delays may count as noise.
      for (const double snr_db : {-6.0, 0.0}) {
        SCOPED_TRACE(testing::Message()
                     << name << ", " << int{n_rx} << " antennas, " << snr_db << " dB");
        Mean snr, power;
        for (int i = 0; i < 8; ++i) {
          const int64_t slot = frame++ * kSlotsPerFrame + c["slot"].integer();
          bench.ul(slot).prach.push_back(prach_pdu(c, 0));
          Air air(bench.carrier(), n_rx, {.snr_db = snr_db, .delay_samples = 12},
                  static_cast<uint64_t>(i));
          bench.receive(slot, air.pass(slot_start_sample(slot, length), samples));
          bench.run_slot(slot);
          const std::vector<RachEntry> found = bench.rach(slot);
          ASSERT_EQ(found.size(), 1U);
          snr.add(static_cast<double>(found[0].snr_db));
          power.add(static_cast<double>(found[0].power_dbfs));
        }
        EXPECT_NEAR(snr.value(), snr_db, 1.5);
        EXPECT_NEAR(power.value(), element_dbfs + in_db(139), 1.5);
      }
    }
  }
}

// --- Everything in one slot ----------------------------------------------------------------------

struct SharedSlot {
  explicit SharedSlot(Bench& target, int64_t at) : bench(target), slot(at) {}

  uint32_t add_pusch(const Case& c) {
    PuschPdu pdu = pusch_of(c);
    pdu.new_data = true;
    pdu.harq_id = next_harq++;
    grid += pusch_grid(c);
    return bench.add(slot, pdu);
  }

  Bench& bench;
  int64_t slot;
  Grid grid{bench.carrier().n_rb};
  uint8_t next_harq = 0;
};

void channels_side_by_side(const L1Factory& factory) {
  const VectorFile pusch = VectorFile::open("uplink/pusch.vec");
  const VectorFile with_uci = VectorFile::open("uplink/pusch_uci.vec");
  const VectorFile pucch = VectorFile::open("uplink/pucch.vec");
  const VectorFile prach = VectorFile::open("uplink/prach.vec");
  const Case& preamble = prach["a2_20mhz/p31"];
  ConfigRequest cell = prach_cell(preamble, 1, 1);
  cell.prach.freq_start_crb = 20;
  Bench bench(factory, cell);
  bench.start(kFirstSlot);
  Path path = kGoodPath;
  path.snr_db = 30;

  // Slot 8: four UEs with PUSCH, two of them with UCI, and format 0 next to them.
  SharedSlot eight(bench, 8);
  const std::array<const Case*, 4> list = {&with_uci["alpha/ack11"],
                                           &with_uci["qm4/ack2_csi2_csi4"],
                                           &pusch["one_cdm_group_port0"], &pusch["type_a_pos1"]};
  std::array<uint32_t, 4> handles{};
  for (size_t i = 0; i < list.size(); ++i) {
    handles.at(i) = eight.add_pusch(*list.at(i));
  }
  const Case& ack = pucch["f0/harq_11_sr1"];
  std::vector<SentPucch> sent;
  for (uint16_t i = 0; i < 6; ++i) {
    const PucchPdu pdu =
        pucch_of(ack, cell, static_cast<uint16_t>(36 + i), static_cast<uint16_t>(50 - i));
    eight.grid += pucch_grid(ack, cell, pdu);
    sent.push_back({.c = &ack, .handle = bench.add(8, pdu), .wants_sr = true});
  }
  bench.receive(8, receive(bench, 8, eight.grid, path, 8));

  // Slot 19: PRACH between a PUSCH and format 1.
  SharedSlot last(bench, 19);
  const Case& data = pusch["port0"];
  const uint32_t data_handle = last.add_pusch(data);
  const std::array<const char*, 4> names = {"f1/bits_00", "f1/bits_01", "f1/bits_10", "f1/bits_11"};
  for (uint16_t i = 0; i < 4; ++i) {
    const Case& c = pucch[names.at(i)];
    const PucchPdu pdu = pucch_of(c, cell, i, static_cast<uint16_t>(50 - i));
    last.grid += pucch_grid(c, cell, pdu);
    sent.push_back({.c = &c, .handle = bench.add(19, pdu), .wants_sr = false});
  }
  bench.ul(19).prach.push_back(prach_pdu(preamble, 0));
  std::vector<cf64> samples = modulate(bench.carrier(), 19, last.grid);
  add_preamble(preamble, int64_t{12} * (20 - preamble["freq_start_rb"].integer()), cell.fft_size,
               samples);
  Air air(bench.carrier(), 1, path, 19);
  bench.receive(
      19, air.pass(slot_start_sample(19, static_cast<uint32_t>(bench.carrier().slot_samples())),
                   samples));

  bench.run_slot(19);
  for (size_t i = 0; i < list.size(); ++i) {
    SCOPED_TRACE(std::string(list.at(i)->name()));
    expect_pusch(bench, handles.at(i), *list.at(i), path);
  }
  expect_pusch(bench, data_handle, data, path);
  for (const SentPucch& entry : sent) {
    expect_pucch(bench, entry);
  }
  const std::vector<RachEntry> found = bench.rach(19);
  ASSERT_EQ(found.size(), 1U);
  EXPECT_EQ(found[0].preamble_index, preamble["preamble_index"].integer());
}

// --- The limits of docs/phy.md 8.4 ---------------------------------------------------------------

// The trials of the tests below are enough for a receiver that is well below the limits. The
// environment variable GSTACK_L1_TRIALS multiplies them: then the tests also tell a receiver that
// just keeps a limit from one that does not (CMakeLists.txt).
int64_t trials_factor() {
  const char* const factor = std::getenv("GSTACK_L1_TRIALS");  // NOLINT(concurrency-mt-unsafe)
  return factor == nullptr ? 1 : std::max(std::atoll(factor), 1LL);
}

// How many of n trials may go wrong if p of them may: so few that a receiver with twice as many
// errors passes in one of 20 cases at most.
size_t allowed(size_t n, double p) {
  const double q = 2 * p;
  double probability = std::pow(1 - q, static_cast<double>(n));  // of exactly this many errors
  double sum = probability;
  if (sum > 0.05) {
    throw std::logic_error("too few trials for this limit");
  }
  size_t errors = 0;
  while (sum <= 0.05) {
    ++errors;
    probability *= static_cast<double>(n - errors + 1) / static_cast<double>(errors) * q / (1 - q);
    sum += probability;
  }
  return errors - 1;
}

// These tests need UL slots 8, 9, 18 and 19 of many frames, and no DL but the SSB: what lies
// between is flexible, TS 38.213 V17.14.0 11.1. Most of the time would go into empty DL slots.
ConfigRequest with_little_downlink(ConfigRequest cell) {
  cell.tdd = {.period_slots = 10, .dl_slots = 1, .dl_symbols = 0, .ul_slots = 2, .ul_symbols = 0};
  return cell;
}

struct PuschLimit {
  const char* channel;
  radio::TdlProfile profile;
  float doppler_hz;
  double snr_db;  // TS 38.104 V17.23.0 8.2.1.2, two antennas
};

constexpr std::array<int64_t, 4> kUplinkSlots = {8, 9, 18, 19};
constexpr std::array<uint8_t, 4> kVersions = {0, 2, 3, 1};

void expect_throughput(const char* channel, double snr_db, size_t good, size_t sent) {
  const double throughput = static_cast<double>(good) / static_cast<double>(sent);
  std::printf("%s at %.1f dB: %.0f%% of the maximum throughput\n", channel, snr_db,
              100 * throughput);
  // Of 160 slots: a receiver with 63% passes in one of 20 cases.
  EXPECT_GE(throughput, 0.7);
}

// 70% of the maximum throughput with up to four transmissions, RV 0, 2, 3, 1. The four UL slots of
// a frame are HARQ processes of their own.
void check_pusch_limit(const L1Factory& factory, const PuschLimit& limit) {
  constexpr const auto& kSlots = kUplinkSlots;
  const int64_t frames_to_run = 40 * trials_factor();
  const ReferenceChannel channel(limit.channel);
  Bench bench(factory, with_little_downlink(channel.cell(2)));
  bench.start(kFirstSlot);
  const auto length = static_cast<uint32_t>(bench.carrier().slot_samples());
  const Path path{.snr_db = limit.snr_db, .profile = limit.profile, .doppler_hz = limit.doppler_hz};
  struct Process {
    std::unique_ptr<Air> air;
    size_t transmission = 0;
    int64_t tb = 0;
  };
  std::array<Process, kSlots.size()> processes;
  for (size_t i = 0; i < processes.size(); ++i) {
    processes.at(i).air = std::make_unique<Air>(bench.carrier(), 2, path, i);
  }
  std::map<std::pair<size_t, uint8_t>, std::vector<cf64>> signals;
  size_t good = 0;
  size_t sent = 0;
  for (int64_t frame = 0; frame < frames_to_run; ++frame) {
    std::array<uint32_t, kSlots.size()> handles{};
    for (size_t i = 0; i < kSlots.size(); ++i) {
      Process& process = processes.at(i);
      const int64_t slot = frame * kSlotsPerFrame + kSlots.at(i);
      const uint8_t rv = kVersions.at(process.transmission);
      PuschPdu pdu = channel.pdu(rv, process.transmission == 0);
      pdu.harq_id = static_cast<uint8_t>(i);
      handles.at(i) = bench.add(slot, pdu);
      std::vector<cf64>& signal = signals[{i, rv}];
      if (signal.empty()) {
        signal = modulate(bench.carrier(), static_cast<uint32_t>(kSlots.at(i)),
                          channel.grid(slot, channel.bits(rv)));
      }
      // The TBs are half a second apart in the channel, so that each of them meets another fade;
      // the transmissions of one TB follow each other as in the cell.
      const int64_t apart = 1'000 * process.tb;
      const auto time = apart + static_cast<int64_t>(process.transmission) * kSlotsPerFrame;
      bench.receive(slot, process.air->pass(slot_start_sample(time, length), signal));
    }
    bench.run_slot((frame + 1) * kSlotsPerFrame - 1);
    for (size_t i = 0; i < kSlots.size(); ++i) {
      Process& process = processes.at(i);
      ++sent;
      const bool ok = bench.crc(handles.at(i)).tb_ok;
      good += ok ? 1U : 0U;
      if (ok) {
        EXPECT_EQ(bench.tb(handles.at(i)), channel.tb());
      }
      ++process.transmission;
      if (ok || process.transmission == kVersions.size()) {
        process.transmission = 0;
        ++process.tb;
      }
    }
  }
  expect_throughput(limit.channel, path.snr_db, good, sent);
}

void pusch_a3_12(const L1Factory& factory) {
  check_pusch_limit(factory, {"A3-12", radio::TdlProfile::tdlb100, 400, -2.9});
}
void pusch_a4_12(const L1Factory& factory) {
  check_pusch_limit(factory, {"A4-12", radio::TdlProfile::tdlc300, 100, 10.2});
}
void pusch_a5_12(const L1Factory& factory) {
  check_pusch_limit(factory, {"A5-12", radio::TdlProfile::tdla30, 10, 12.5});
}
void pusch_a3_13(const L1Factory& factory) {
  check_pusch_limit(factory, {"A3-13", radio::TdlProfile::tdlb100, 400, -2.5});
}
void pusch_a4_13(const L1Factory& factory) {
  check_pusch_limit(factory, {"A4-13", radio::TdlProfile::tdlc300, 100, 10.0});
}
void pusch_a5_13(const L1Factory& factory) {
  check_pusch_limit(factory, {"A5-13", radio::TdlProfile::tdla30, 10, 12.4});
}
void pusch_a9_4(const L1Factory& factory) {
  check_pusch_limit(factory, {"A9-4", radio::TdlProfile::tdla30, 10, 19.9});
}

// The signal of a UE that comes this many samples later, or earlier.
std::vector<cf64> shifted(const std::vector<cf64>& signal, int64_t samples) {
  std::vector<cf64> result(signal.size());
  const auto count = static_cast<ptrdiff_t>(signal.size()) - std::abs(samples);
  std::copy_n(signal.begin() + std::max<int64_t>(-samples, 0), count,
              result.begin() + std::max<int64_t>(samples, 0));
  return result;
}

// TS 38.104 V17.23.0 8.2.5.2, scenario X of G.4: the arrival time of a moving UE goes up and down
// by 2.5 us, and TA commands made from timing_offset_ns hold it within the cyclic prefix. A
// stationary UE of the same power has the resource blocks next to it.
void uplink_timing_adjustment(const L1Factory& factory) {
  constexpr double kSnrDb = 12.0;
  const ReferenceChannel moving("A4-32"), stationary("A4-32/stationary");
  Bench bench(factory, with_little_downlink(moving.cell(2)));
  bench.start(kFirstSlot);
  const auto length = static_cast<uint32_t>(bench.carrier().slot_samples());
  const double rate = bench.carrier().sample_rate_hz();
  // One step of a TA command: 16 * 32 Tc.
  const auto step = static_cast<int64_t>(bench.carrier().fft_size / 128);
  Air moving_air(bench.carrier(), 2,
                 {.snr_db = kSnrDb, .profile = radio::TdlProfile::tdlc300, .doppler_hz = 400}, 1);
  Air stationary_air(bench.carrier(), 2, {.snr_db = 100}, 2);
  std::map<std::pair<size_t, uint8_t>, std::vector<cf64>> signals;
  std::array<std::vector<cs16>, kUplinkSlots.size()> beside;  // the same in every frame
  for (size_t i = 0; i < kUplinkSlots.size(); ++i) {
    const int64_t slot = kUplinkSlots.at(i);
    beside.at(i) = stationary_air.pass(slot_start_sample(slot, length),
                                       modulate(bench.carrier(), static_cast<uint32_t>(slot),
                                                stationary.grid(slot, stationary.bits(0))));
  }
  std::array<size_t, kUplinkSlots.size()> transmissions{};  // of the TB in each process
  int64_t advance = 0;  // in steps, as far as the UE has been told
  size_t good = 0;
  size_t sent = 0;
  size_t good_stationary = 0;
  double largest_offset_ns = 0;
  const int64_t frames_to_run = 40 * trials_factor();
  for (int64_t frame = 0; frame < frames_to_run; ++frame) {
    // The UE moves 200 times faster than the fading changes: 40 frames see a whole period.
    const double t = 2.0 * static_cast<double>(frame);
    const auto delay = std::lround(2.5e-6 * std::sin(0.08 * t) * rate);
    const int64_t late = delay - advance * step;
    largest_offset_ns =
        std::max(largest_offset_ns, 1e9 * static_cast<double>(std::abs(late)) / rate);
    std::array<uint32_t, kUplinkSlots.size()> handles{}, others{};
    for (size_t i = 0; i < kUplinkSlots.size(); ++i) {
      const int64_t slot = frame * kSlotsPerFrame + kUplinkSlots.at(i);
      const uint8_t rv = kVersions.at(transmissions.at(i));
      PuschPdu pdu = moving.pdu(rv, transmissions.at(i) == 0);
      PuschPdu other = stationary.pdu(0, true);
      pdu.harq_id = other.harq_id = static_cast<uint8_t>(i);
      handles.at(i) = bench.add(slot, pdu);
      others.at(i) = bench.add(slot, other);
      std::vector<cf64>& signal = signals[{i, rv}];
      if (signal.empty()) {
        signal = modulate(bench.carrier(), static_cast<uint32_t>(kUplinkSlots.at(i)),
                          moving.grid(slot, moving.bits(rv)));
      }
      std::vector<cs16> samples =
          moving_air.pass(slot_start_sample(slot, length), shifted(signal, late));
      for (size_t n = 0; n < samples.size(); ++n) {
        samples[n].i = static_cast<int16_t>(samples[n].i + beside.at(i)[n].i);
        samples[n].q = static_cast<int16_t>(samples[n].q + beside.at(i)[n].q);
      }
      bench.receive(slot, std::move(samples));
    }
    bench.run_slot((frame + 1) * kSlotsPerFrame - 1);
    double offset_ns = 0;
    size_t measured = 0;
    for (size_t i = 0; i < kUplinkSlots.size(); ++i) {
      const CrcEntry& crc = bench.crc(handles.at(i));
      if (crc.pusch.state == DetState::Present) {
        offset_ns += crc.timing_offset_ns;
        ++measured;
      }
      good += crc.tb_ok ? 1U : 0U;
      good_stationary += bench.crc(others.at(i)).tb_ok ? 1U : 0U;
      ++sent;
      transmissions.at(i) = crc.tb_ok ? 0 : (transmissions.at(i) + 1) % kVersions.size();
    }
    if (measured != 0) {
      // The mean delay of TDLC300 does not belong to the first path, by which UEs are timed.
      const double steps = (offset_ns / static_cast<double>(measured) - 300) * 1e-9 * rate /
                           static_cast<double>(step);
      advance += std::lround(steps);
    }
  }
  std::printf("the moving UE was up to %.0f ns off\n", largest_offset_ns);
  expect_throughput("A4-32", kSnrDb, good, sent);
  EXPECT_GE(good_stationary, sent - allowed(sent, 0.02)) << "the UE that stands still";
}

// What one PUCCH resource sent and what L1 has made of it.
struct Trial {
  Bits sent;  // empty: nothing
  Bits found;
};

// Sends what choose(frame, resource) says in the same slot of many frames, each with a resource of
// its own, over TDLC300-100 and two antennas. The choice repeats itself after kChoices frames.
constexpr int64_t kChoices = 4;
template <class Choose>
std::vector<Trial> pucch_trials(const L1Factory& factory, const ConfigRequest& cell, double snr_db,
                                int64_t frames, int64_t slot_in_frame, size_t per_slot,
                                const Choose& choose) {
  Bench bench(factory, with_little_downlink(cell));
  bench.start(kFirstSlot);
  const auto length = static_cast<uint32_t>(bench.carrier().slot_samples());
  Air air(bench.carrier(), cell.n_rx,
          {.snr_db = snr_db, .profile = radio::TdlProfile::tdlc300, .doppler_hz = 100},
          static_cast<uint64_t>(slot_in_frame));
  std::vector<Trial> trials;
  std::array<std::vector<cf64>, kChoices> signals;
  for (int64_t frame = 0; frame < frames * trials_factor(); ++frame) {
    const int64_t slot = frame * kSlotsPerFrame + slot_in_frame;
    std::vector<cf64>& signal = signals.at(static_cast<size_t>(frame % kChoices));
    Grid grid(cell.carrier_n_rb);
    std::vector<uint32_t> handles;
    std::vector<Trial> now;
    for (size_t i = 0; i < per_slot; ++i) {
      const auto [c, pdu, is_sent] = choose(static_cast<size_t>(frame), i);
      handles.push_back(bench.add(slot, pdu));
      if (is_sent && signal.empty()) {
        grid += pucch_grid(*c, cell, pdu);
      }
      now.push_back({.sent = is_sent ? harq_of(*c) : Bits{}, .found = {}});
    }
    if (signal.empty()) {
      signal = modulate(bench.carrier(), slot_point(slot).slot, grid);
    }
    // Frames are 100 ms apart in the channel, ten times its coherence time.
    bench.receive(slot, air.pass(slot_start_sample(200 * frame, length), signal));
    bench.run_slot(slot);
    for (size_t i = 0; i < per_slot; ++i) {
      const UciEntry& uci = *bench.uci(handles[i]);
      if (uci.harq.detection.state == DetState::Present && uci.harq.crc != CrcStatus::Fail) {
        now[i].found = Bench::bits(uci, uci.harq);
      }
      trials.push_back(std::move(now[i]));
    }
  }
  return trials;
}

struct Choice {
  const Case* c;
  PucchPdu pdu;
  bool is_sent;
};

// TS 38.104 V17.23.0 8.3.1, 8.3.2.1, 8.3.3.1.1 count bits: ACKs that were not found, ACKs found
// where nothing was sent, NACKs found as ACK. The bits of a PUCCH are lost and found together, so
// in the first two a PUCCH is one trial, and its error the wrong part of its bits.
struct AckErrors {
  size_t with_ack = 0, silent = 0, nacks = 0;
  double missed = 0, false_acks = 0, turned = 0;
};
AckErrors count_ack_errors(const std::vector<Trial>& trials, size_t n_bits) {
  AckErrors errors;
  for (const Trial& trial : trials) {
    const auto found_acks = static_cast<double>(std::ranges::count(trial.found, 1));
    if (trial.sent.empty()) {
      ++errors.silent;
      errors.false_acks += found_acks / static_cast<double>(n_bits);
      continue;
    }
    size_t acks = 0;
    size_t missed = 0;
    for (size_t i = 0; i < n_bits; ++i) {
      const bool is_ack = !trial.found.empty() && trial.found.at(i) == 1;
      acks += trial.sent.at(i) == 1 ? 1U : 0U;
      missed += trial.sent.at(i) == 1 && !is_ack ? 1U : 0U;
      errors.turned += trial.sent.at(i) == 0 && is_ack ? 1 : 0;
    }
    errors.nacks += n_bits - acks;
    if (acks != 0) {
      ++errors.with_ack;
      errors.missed += static_cast<double>(missed) / static_cast<double>(acks);
    }
  }
  return errors;
}

void expect_at_most(double errors, size_t trials, double p, const char* what) {
  const auto limit = static_cast<double>(allowed(trials, p));
  std::printf("%s: %.1f of %zu, %.0f allowed\n", what, errors, trials, limit);
  EXPECT_LE(errors, limit) << what;
}

constexpr size_t kPairsPerSlot = 24;

// Pairs of resource blocks at both ends of the carrier, every other one is not used by its UE.
template <class CaseOf>
auto alternating(const ConfigRequest& cell, const CaseOf& case_of) {
  return [&cell, case_of](size_t frame, size_t i) {
    const Case& c = case_of(frame, i);
    const auto prb = static_cast<uint16_t>(i);
    return Choice{&c, pucch_of(c, cell, prb, static_cast<uint16_t>(cell.carrier_n_rb - 1 - prb)),
                  (frame + i) % 2 == 0};
  };
}

// One and two symbols; docs/phy.md 8.4 has the SNR for both carriers.
void pucch_format0_limits(const L1Factory& factory) {
  const VectorFile one = VectorFile::open("l1/uplink.vec");
  const VectorFile two = VectorFile::open("uplink/pucch.vec");
  struct Limit {
    const Case& c;
    uint16_t n_rb;
    double snr_db;
  };
  for (const Limit& limit :
       {Limit{one["f0/one_symbol_harq1"], 51, 9.8}, Limit{one["f0/one_symbol_harq1"], 106, 9.5},
        Limit{two["f0/harq_1_sr0"], 51, 3.6}, Limit{two["f0/harq_1_sr0"], 106, 3.8}}) {
    SCOPED_TRACE(testing::Message() << limit.c.name() << ", " << limit.n_rb << " RB");
    const ConfigRequest cell = make_cell({.n_rb = limit.n_rb, .n_rx = 2});
    const AckErrors errors = count_ack_errors(
        pucch_trials(factory, cell, limit.snr_db, 80, 8, kPairsPerSlot,
                     alternating(cell, [&](size_t, size_t) -> const Case& { return limit.c; })),
        1);
    expect_at_most(errors.missed, errors.with_ack, 0.01, "format 0, ACK missed");
    expect_at_most(errors.false_acks, errors.silent, 0.01, "format 0, DTX to ACK");
  }
}

void pucch_format1_limits(const L1Factory& factory) {
  const VectorFile file = VectorFile::open("uplink/pucch.vec");
  const std::array<const Case*, 4> cases = {&file["f1/bits_00"], &file["f1/bits_01"],
                                            &file["f1/bits_10"], &file["f1/bits_11"]};
  struct Limit {
    uint16_t n_rb;
    double nack_snr_db, ack_snr_db;
  };
  for (const Limit& limit : {Limit{51, -3.3, -4.4}, Limit{106, -3.9, -4.4}}) {
    SCOPED_TRACE(testing::Message() << limit.n_rb << " RB");
    const ConfigRequest cell = make_cell({.n_rb = limit.n_rb, .n_rx = 2});
    const auto choose = alternating(cell, [&](size_t frame, size_t i) -> const Case& {
      return *cases.at((frame + i / 2) % 4);
    });
    const AckErrors nack = count_ack_errors(
        pucch_trials(factory, cell, limit.nack_snr_db, 130, 19, kPairsPerSlot, choose), 2);
    expect_at_most(nack.turned, nack.nacks, 0.001, "format 1, NACK to ACK");
    const AckErrors ack = count_ack_errors(
        pucch_trials(factory, cell, limit.ack_snr_db, 80, 19, kPairsPerSlot, choose), 2);
    expect_at_most(ack.missed, ack.with_ack, 0.01, "format 1, ACK missed");
    expect_at_most(ack.false_acks, ack.silent, 0.01, "format 1, DTX to ACK");
  }
}

void pucch_format2_limits(const L1Factory& factory) {
  const VectorFile file = VectorFile::open("l1/uplink.vec");
  const auto cases_of = [&](const std::string& prefix, size_t count) {
    std::vector<const Case*> cases;
    for (size_t i = 0; i < count; ++i) {
      cases.push_back(&file[prefix + std::to_string(i)]);
    }
    return cases;
  };
  struct Limit {
    uint16_t n_rb;
    double ack_snr_db, uci_snr_db;
    size_t acks_per_slot, blocks_per_slot;  // that the file has
    int64_t ack_frames, block_frames;
  };
  for (const Limit& limit :
       {Limit{51, 5.6, 1.1, 12, 5, 80, 90}, Limit{106, 5.5, 0.4, 24, 11, 40, 41}}) {
    SCOPED_TRACE(testing::Message() << limit.n_rb << " RB");
    const ConfigRequest cell = make_cell({.n_rb = limit.n_rb, .n_rx = 2});
    const auto choose_from = [&cell](std::vector<const Case*> cases, bool with_gaps) {
      return [&cell, cases = std::move(cases), with_gaps](size_t frame, size_t i) {
        return Choice{cases.at(i), pucch_of(*cases.at(i), cell, 0, 0),
                      !with_gaps || (frame + i) % 2 == 0};
      };
    };
    std::vector<Trial> acks;
    std::vector<Trial> blocks;
    for (const int64_t slot : {8, 9}) {
      const std::string name =
          "rb" + std::to_string(limit.n_rb) + "_slot" + std::to_string(slot) + "_";
      for (Trial& trial : pucch_trials(
               factory, cell, limit.ack_snr_db, limit.ack_frames, slot, limit.acks_per_slot,
               choose_from(cases_of("f2/bits4/" + name, limit.acks_per_slot), true))) {
        acks.push_back(std::move(trial));
      }
      for (Trial& trial : pucch_trials(
               factory, cell, limit.uci_snr_db, limit.block_frames, slot, limit.blocks_per_slot,
               choose_from(cases_of("f2/bits22/" + name, limit.blocks_per_slot), false))) {
        blocks.push_back(std::move(trial));
      }
    }
    const AckErrors errors = count_ack_errors(acks, 4);
    expect_at_most(errors.missed, errors.with_ack, 0.01, "format 2, 4 bits, ACK missed");
    expect_at_most(errors.false_acks, errors.silent, 0.01, "format 2, 4 bits, DTX to ACK");
    // Blocks with any wrong bit, or not found.
    const auto lost = static_cast<double>(std::ranges::count_if(
        blocks, [](const Trial& trial) { return trial.found != trial.sent; }));
    expect_at_most(lost, blocks.size(), 0.01, "format 2, 22 bits, lost");
  }
}

struct PrachLimit {
  const char* preamble;
  radio::TdlProfile profile;
  float doppler_hz, cfo_hz;
  double snr_db;
  double tolerance_us;  // TS 38.104 V17.23.0 Table 8.4.2.1-1
};

// 99% of the preambles found with the right time, and none in one of 1000 empty occasions. Four
// occasions side by side, every other one empty.
void prach_limits(const L1Factory& factory) {
  using radio::TdlProfile;
  const VectorFile file = VectorFile::open("uplink/prach.vec");
  size_t empty = 0;
  size_t false_alarms = 0;
  for (const PrachLimit& limit :
       {PrachLimit{"a2_20mhz/p0", TdlProfile::flat, 0, 0, -12.0, 0.26},
        PrachLimit{"a2_20mhz/p0", TdlProfile::tdlc300, 100, 400, -5.7, 1.77},
        PrachLimit{"b4_20mhz/p0", TdlProfile::flat, 0, 0, -16.5, 0.26},
        PrachLimit{"b4_20mhz/p0", TdlProfile::tdlc300, 100, 400, -9.9, 1.77}}) {
    SCOPED_TRACE(testing::Message() << limit.preamble << " at " << limit.snr_db << " dB");
    constexpr uint8_t kOccasions = 4;
    const int64_t frames_to_run = 200 * trials_factor();
    const Case& c = file[limit.preamble];
    ConfigRequest cell = prach_cell(c, kOccasions, 2);
    cell.prach.freq_start_crb = 0;
    Bench bench(factory, with_little_downlink(cell));
    bench.start(kFirstSlot);
    const auto length = static_cast<uint32_t>(bench.carrier().slot_samples());
    constexpr uint32_t kDelay = 24;  // 1.04 us
    Air air(bench.carrier(), 2,
            {.snr_db = limit.snr_db,
             .delay_samples = kDelay,
             .cfo_hz = limit.cfo_hz,
             .profile = limit.profile,
             .doppler_hz = limit.doppler_hz},
            5);
    size_t sent = 0;
    size_t missed = 0;
    std::array<std::vector<cf64>, 2> signals;
    for (int64_t frame = 0; frame < frames_to_run; ++frame) {
      const int64_t slot = frame * kSlotsPerFrame + c["slot"].integer();
      const auto is_sent = [&](uint8_t occasion) { return (frame + occasion) % 2 == 0; };
      std::vector<cf64>& samples = signals.at(static_cast<size_t>(frame % 2));
      const bool is_new = samples.empty();
      samples.resize(length);
      for (uint8_t i = 0; i < kOccasions; ++i) {
        bench.ul(slot).prach.push_back(prach_pdu(c, i));
        if (is_new && is_sent(i)) {
          add_preamble(c, int64_t{144} * i - 12 * c["freq_start_rb"].integer(), cell.fft_size,
                       samples);
        }
      }
      bench.receive(slot, air.pass(slot_start_sample(200 * frame, length), samples));
      bench.run_slot(slot);
      std::array<size_t, kOccasions> right{};
      std::array<size_t, kOccasions> wrong{};
      const double expected = timing_advance(double{kDelay} / cell.sample_rate_hz);
      const double tolerance = timing_advance(1e-6 * limit.tolerance_us) + 0.5;  // whole steps
      for (const RachEntry& entry : bench.rach(slot)) {
        const bool is_right = is_sent(entry.fd_occasion) &&
                              entry.preamble_index == c["preamble_index"].integer() &&
                              std::abs(entry.timing_advance - expected) <= tolerance;
        ++(is_right ? right : wrong).at(entry.fd_occasion);
      }
      for (uint8_t i = 0; i < kOccasions; ++i) {
        sent += is_sent(i) ? 1U : 0U;
        missed += is_sent(i) && right.at(i) == 0 ? 1U : 0U;
        empty += is_sent(i) ? 0U : 1U;
        false_alarms += !is_sent(i) && wrong.at(i) != 0 ? 1U : 0U;
      }
    }
    expect_at_most(static_cast<double>(missed), sent, 0.01, limit.preamble);
  }
  expect_at_most(static_cast<double>(false_alarms), empty, 0.001, "PRACH, false alarms");
}

// docs/phy.md 3.3: a PUSCH that was not sent is found in 1% of the slots at most.
void pusch_dtx(const L1Factory& factory) {
  const VectorFile file = VectorFile::open("uplink/pusch_uci.vec");
  const Case& c = file["qm2/ack2"];  // 5 PRBs
  const ConfigRequest cell = make_cell({});
  Bench bench(factory, with_little_downlink(cell));
  bench.start(kFirstSlot);
  const auto length = static_cast<uint32_t>(bench.carrier().slot_samples());
  Air air(bench.carrier(), 1, {.snr_db = 0}, 3);
  size_t trials = 0;
  size_t found = 0;
  for (int64_t frame = 0; frame < 60 * trials_factor(); ++frame) {
    const int64_t slot = frame * kSlotsPerFrame + 8;
    std::vector<uint32_t> handles;
    for (uint8_t i = 0; i < 8; ++i) {
      PuschPdu pdu = pusch_of(c);
      pdu.new_data = true;
      pdu.freq.start_vrb = static_cast<uint16_t>(6 * i);
      pdu.harq_id = i;
      handles.push_back(bench.add(slot, pdu));
    }
    bench.receive(slot, air.pass(slot_start_sample(slot, length), {}));
    bench.run_slot(slot);
    for (const uint32_t handle : handles) {
      ++trials;
      const DetState state = bench.crc(handle).pusch.state;
      found += state == DetState::Present ? 1U : 0U;
      if (state == DetState::Dtx) {
        EXPECT_EQ(bench.uci(handle)->harq.detection.state, DetState::Dtx);
      }
    }
  }
  expect_at_most(static_cast<double>(found), trials, 0.01, "PUSCH found in noise");
}

constexpr std::array<L1Check, 22> kChecks = {{
    {"PuschVectors", Row::Uplink, pusch_vectors},
    {"PuschUciVectors", Row::Uplink, pusch_uci_vectors},
    {"PucchVectors", Row::Uplink, pucch_vectors},
    {"PucchDtx", Row::Uplink, pucch_dtx},
    {"PrachVectors", Row::Uplink, prach_vectors},
    {"PuschMeasurements", Row::Uplink, pusch_measurements},
    {"PucchMeasurements", Row::Uplink, pucch_measurements},
    {"PrachMeasurements", Row::Uplink, prach_measurements},
    {"ChannelsSideBySide", Row::Uplink, channels_side_by_side},
    {"PuschA3_12", Row::Uplink, pusch_a3_12},
    {"PuschA4_12", Row::Uplink, pusch_a4_12},
    {"PuschA5_12", Row::Uplink, pusch_a5_12},
    {"PuschA3_13", Row::Uplink, pusch_a3_13},
    {"PuschA4_13", Row::Uplink, pusch_a4_13},
    {"PuschA5_13", Row::Uplink, pusch_a5_13},
    {"PuschA9_4", Row::Uplink, pusch_a9_4},
    {"TimingAdjustment", Row::Uplink, uplink_timing_adjustment},
    {"PucchFormat0Limits", Row::Uplink, pucch_format0_limits},
    {"PucchFormat1Limits", Row::Uplink, pucch_format1_limits},
    {"PucchFormat2Limits", Row::Uplink, pucch_format2_limits},
    {"PrachLimits", Row::Uplink, prach_limits},
    {"PuschDtx", Row::Uplink, pusch_dtx},
}};

}  // namespace

std::span<const L1Check> uplink_checks() noexcept { return kChecks; }

}  // namespace gstack::phy::backend
