#include "tests/phy/backend/reference_receiver.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <complex>
#include <cstddef>
#include <numbers>
#include <utility>

#include "phy/common/llr.h"
#include "phy/common/resource_grid.h"
#include "phy/common/tb_size.h"
#include "phy/modulation/demapper.h"
#include "phy/ofdm/demodulator.h"
#include "phy/polar/polar_scl.h"
#include "phy/polar/short_block.h"
#include "phy/sequences/gold.h"
#include "phy/sequences/low_papr.h"
#include "phy/sequences/pucch_hopping.h"
#include "phy/sequences/reference_signals.h"
#include "phy/uplink/channel_estimator.h"
#include "phy/uplink/equalizer.h"
#include "phy/uplink/prach_detector.h"
#include "tests/phy/backend/messages_from_vectors.h"

namespace gstack::phy::backend {
namespace {

using Bits = std::vector<uint8_t>;  // one per byte

float in_db(double power) { return static_cast<float>(10 * std::log10(std::max(power, 1e-30))); }

Detection detection_of(double metric, double threshold) {
  const float margin = in_db(metric / threshold);
  return {.state = margin >= 0 ? DetState::Present : DetState::Dtx, .margin_db = margin};
}

void put_bits(const Bits& bits, size_t offset, UciEntry& entry) {
  for (size_t i = 0; i < bits.size(); ++i) {
    uint8_t& byte = entry.payload.at((offset + i) / 8);
    byte = static_cast<uint8_t>(byte | bits[i] << (7 - (offset + i) % 8));
  }
}

// --- Allocation of a PUSCH -----------------------------------------------------------------------

// VRBs, which are the PRBs of the BWP.
std::vector<uint32_t> prbs_of(const FreqAlloc& freq, uint32_t bwp_size) {
  std::vector<uint32_t> prbs;
  if (freq.type == kFreqAllocRange) {
    for (uint32_t i = 0; i < freq.n_vrb; ++i) {
      prbs.push_back(uint32_t{freq.start_vrb} + i);
    }
  } else {
    for (uint32_t i = 0; i < 8 * freq.vrb_bitmap.size() && i < bwp_size; ++i) {
      if ((freq.vrb_bitmap.at(i / 8) >> (7 - i % 8) & 1) != 0) {
        prbs.push_back(i);
      }
    }
  }
  return prbs;
}

struct Hop {
  uint32_t first, count;  // symbols from the start of the transmission
};
std::vector<Hop> hops_of(uint32_t n_symbols, bool hopping) {
  // TS 38.214 V17.16.0 6.3.1, TS 38.213 V17.14.0 9.2.1
  if (!hopping) {
    return {{0, n_symbols}};
  }
  return {{0, n_symbols / 2}, {n_symbols / 2, n_symbols - n_symbols / 2}};
}

bool is_dmrs(const PuschPdu& pdu, uint32_t l) {
  return (uint32_t{pdu.dmrs_symbol_mask} >> (pdu.start_symbol + l) & 1U) != 0;
}

// --- UCI on PUSCH, TS 38.212 V17.13.0 6.2.7, 6.3.2.4 ---------------------------------------------

enum Stream : uint8_t { kUlSch, kHarq, kCsi1, kCsi2, kStreams };

struct Place {
  Stream stream;
  uint32_t index;  // resource element of the stream
};
struct Demultiplexing {
  std::vector<Place> places;  // of the data elements in the order of the mapping
  std::array<uint32_t, kStreams> count{};
};

// TS 38.213 V17.14.0 Tables 9.3-1 and 9.3-2, times 1000.
constexpr std::array<uint32_t, 21> kBetaHarq = {1000,  2000,   2500,  3125,  4000,  5000,  6250,
                                                8000,  10000,  12625, 15875, 20000, 31000, 50000,
                                                80000, 126000, 600,   400,   200,   100,   50};
constexpr std::array<uint32_t, 19> kBetaCsi = {1125, 1250,  1375,  1625,  1750, 2000, 2250,
                                               2500, 2875,  3125,  3500,  4000, 5000, 6250,
                                               8000, 10000, 12625, 15875, 20000};
constexpr std::array<uint32_t, 4> kAlpha = {50, 65, 80, 100};  // percent

uint32_t ceil_div(uint64_t a, uint64_t b) { return static_cast<uint32_t>((a + b - 1) / b); }

class Multiplexer {
 public:
  // code_block_bits: sum of K_r, filler bits included.
  Multiplexer(const PuschPdu& pdu, uint32_t n_prb, uint32_t code_block_bits) : pdu_(pdu) {
    for (uint32_t l = 0; l < pdu.n_symbols; ++l) {
      std::vector<uint32_t> data;
      for (uint32_t k = 0; k < 12 * n_prb; ++k) {
        if (!is_dmrs(pdu, l) || k % 2 >= pdu.n_cdm_groups_no_data) {
          data.push_back(k);
        }
      }
      total_ += is_dmrs(pdu, l) ? 0 : static_cast<uint32_t>(data.size());
      uci_.push_back(is_dmrs(pdu, l) ? std::vector<uint32_t>() : data);
      data_.push_back(std::move(data));
    }
    owner_.resize(pdu.n_symbols, std::vector<Place>(size_t{12} * n_prb, Place{kUlSch, 0}));
    assigned_.resize(pdu.n_symbols, std::vector<bool>(size_t{12} * n_prb));
    code_block_bits_ = code_block_bits;
  }

  Demultiplexing run() {
    const PuschUci& uci = pdu_.uci;
    Demultiplexing result;
    if (uci.harq_bits + uci.csi1_bits + uci.csi2_bits != 0) {
      place_uci(uci, result);
    }
    uint32_t ul_sch = 0;
    for (uint32_t l = 0; l < pdu_.n_symbols; ++l) {
      for (const uint32_t k : data_[l]) {
        if (!assigned_[l][k]) {
          owner_[l][k] = {kUlSch, ul_sch};
        }
        // Elements that 1 or 2 HARQ-ACK bits take away count for the rate matching as well.
        ul_sch += !assigned_[l][k] || taken_later_[l].contains(k) ? 1U : 0U;
        result.places.push_back(owner_[l][k]);
      }
    }
    result.count[kUlSch] = ul_sch;
    return result;
  }

 private:
  using Elements = std::vector<std::vector<uint32_t>>;
  class Set {
   public:
    void insert(uint32_t k) { items_.push_back(k); }
    bool contains(uint32_t k) const {
      return std::find(items_.begin(), items_.end(), k) != items_.end();
    }

   private:
    std::vector<uint32_t> items_;
  };

  uint32_t wanted(uint32_t bits, uint32_t beta) const {
    const uint32_t crc = bits <= 11 ? 0 : bits <= 19 ? 6 : 11;
    return ceil_div(uint64_t{bits + crc} * beta * total_, uint64_t{1000} * code_block_bits_);
  }

  uint32_t first_after_dmrs(uint32_t from) const {
    while (!is_dmrs(pdu_, from)) {
      ++from;
    }
    while (is_dmrs(pdu_, from)) {
      ++from;
    }
    return from;
  }

  uint32_t harq_elements(uint32_t bits) const {
    uint32_t behind = 0;
    for (uint32_t l = first_after_dmrs(0); l < pdu_.n_symbols; ++l) {
      behind += static_cast<uint32_t>(uci_[l].size());
    }
    return std::min(wanted(bits, kBetaHarq.at(pdu_.uci.beta_offset_harq)),
                    ceil_div(uint64_t{kAlpha.at(pdu_.uci.alpha_scaling)} * behind, 100));
  }

  // Spreads count elements over the symbols from the first ones on, half of them in each hop.
  template <class Candidates, class Take>
  void spread(uint32_t count, bool behind_dmrs, const Candidates& candidates, const Take& take) {
    const std::vector<Hop> hops = hops_of(pdu_.n_symbols, pdu_.freq_hopping);
    uint32_t index = 0;
    for (size_t h = 0; h < hops.size(); ++h) {
      const uint32_t part = hops.size() == 1 ? count : h == 0 ? count / 2 : count - count / 2;
      uint32_t l = hops[h].first;
      if (behind_dmrs) {
        l = first_after_dmrs(l);
      } else {
        while (is_dmrs(pdu_, l)) {
          ++l;
        }
      }
      for (uint32_t placed = 0; placed < part; ++l) {
        const std::vector<uint32_t> free = candidates(l);
        if (free.empty()) {
          continue;
        }
        const auto size = static_cast<uint32_t>(free.size());
        const uint32_t left = part - placed;
        const uint32_t step = left >= size ? 1 : size / left;
        const uint32_t here = std::min(left, size);
        for (uint32_t j = 0; j < here; ++j) {
          take(l, free[size_t{j} * step], index++);
        }
        placed += here;
      }
    }
  }

  void place_uci(const PuschUci& uci, Demultiplexing& result) {
    const bool few = uci.harq_bits <= 2;
    const uint32_t harq = uci.harq_bits == 0 ? 0 : harq_elements(uci.harq_bits);
    const uint32_t reserved = few ? harq_elements(2) : 0;
    const uint32_t limit = ceil_div(uint64_t{kAlpha.at(uci.alpha_scaling)} * total_, 100);
    const uint32_t csi1 = uci.csi1_bits == 0
                              ? 0
                              : std::min(wanted(uci.csi1_bits, kBetaCsi.at(uci.beta_offset_csi1)),
                                         limit - (few ? reserved : harq));
    const uint32_t csi2 = uci.csi2_bits == 0
                              ? 0
                              : std::min(wanted(uci.csi2_bits, kBetaCsi.at(uci.beta_offset_csi2)),
                                         limit - (few ? 0 : harq) - csi1);
    result.count = {0, harq, csi1, csi2};

    std::vector<Set> kept(pdu_.n_symbols);
    Elements kept_list(pdu_.n_symbols);
    const auto free = [&](uint32_t l) {
      std::vector<uint32_t> list;
      std::copy_if(uci_[l].begin(), uci_[l].end(), std::back_inserter(list),
                   [&](uint32_t k) { return !assigned_[l][k]; });
      return list;
    };
    const auto assign = [&](Stream stream) {
      return [this, stream](uint32_t l, uint32_t k, uint32_t index) {
        owner_[l][k] = {stream, index};
        assigned_[l][k] = true;
      };
    };
    if (few) {
      spread(reserved, true, free, [&](uint32_t l, uint32_t k, uint32_t) {
        kept[l].insert(k);
        kept_list[l].push_back(k);
      });
    } else {
      spread(harq, true, free, assign(kHarq));
    }
    const auto free_and_not_kept = [&](uint32_t l) {
      std::vector<uint32_t> list = free(l);
      std::erase_if(list, [&](uint32_t k) { return kept[l].contains(k); });
      return list;
    };
    spread(csi1, false, free_and_not_kept, assign(kCsi1));
    spread(csi2, false, free, assign(kCsi2));
    if (few && harq != 0) {
      spread(
          harq, true, [&](uint32_t l) { return kept_list[l]; },
          [&](uint32_t l, uint32_t k, uint32_t index) {
            if (!assigned_[l][k]) {  // not of CSI part 2
              taken_later_[l].insert(k);
            }
            owner_[l][k] = {kHarq, index};
            assigned_[l][k] = true;
          });
    }
  }

  const PuschPdu& pdu_;
  uint32_t total_ = 0, code_block_bits_ = 0;
  Elements data_, uci_;
  std::vector<std::vector<Place>> owner_;
  std::vector<std::vector<bool>> assigned_;
  std::array<Set, 14> taken_later_;
};

// --- Decisions -----------------------------------------------------------------------------------

// Probability that the sum of n unit exponential variables exceeds x.
double noise_tail(uint32_t n, double x) {
  double term = std::exp(-x);
  double sum = term;
  for (uint32_t i = 1; i < n; ++i) {
    term *= x / i;
    sum += term;
  }
  return sum;
}

// Threshold that noise passes in one of n_tries sums of n variables with this probability.
double noise_threshold(uint32_t n, size_t n_tries, double probability) {
  double x = n;
  while (static_cast<double>(n_tries) * noise_tail(n, x) > probability) {
    x += 0.01;
  }
  return x;
}

}  // namespace

UciEntry empty_uci(const PuschPdu& pdu, DetState state) {
  UciEntry entry{};
  entry.handle = pdu.handle;
  entry.rnti = pdu.rnti;
  entry.source = UciEntry::Source::Pusch;
  const float margin = state == DetState::Dtx ? -10.0F : 0.0F;
  const auto part = [&](uint32_t offset, uint16_t n_bits) {
    return UciPart{.bit_offset = static_cast<uint16_t>(offset),
                   .n_bits = n_bits,
                   .crc = CrcStatus::NotPresent,
                   .detection = {.state = state, .margin_db = margin}};
  };
  const PuschUci& uci = pdu.uci;
  entry.harq = part(0, uci.harq_bits);
  entry.csi1 = part(uci.harq_bits, uci.csi1_bits);
  entry.csi2 = part(uint32_t{uci.harq_bits} + uci.csi1_bits, uci.csi2_bits);
  return entry;
}

UciEntry empty_uci(const PucchPdu& pdu, DetState state) {
  UciEntry entry{};
  entry.handle = pdu.handle;
  entry.rnti = pdu.rnti;
  entry.source = static_cast<UciEntry::Source>(std::min<uint8_t>(pdu.format, 2));
  const float margin = state == DetState::Dtx ? -10.0F : 0.0F;
  const auto part = [&](uint32_t offset, uint16_t n_bits) {
    return UciPart{.bit_offset = static_cast<uint16_t>(offset),
                   .n_bits = n_bits,
                   .crc = CrcStatus::NotPresent,
                   .detection = {.state = state, .margin_db = margin}};
  };
  entry.harq = part(0, pdu.harq_bits);
  entry.sr = part(pdu.harq_bits, pdu.sr_bits);
  entry.csi1 = part(uint32_t{pdu.harq_bits} + pdu.sr_bits, pdu.csi1_bits);
  return entry;
}

// --- State ---------------------------------------------------------------------------------------

struct ReferenceReceiver::State {
  State(const L1Options& options, Fault chosen)
      : fault(chosen),
        demodulator(options.max_fft_size, FftPlanning::Estimated),
        grid(options.max_n_rx, options.max_carrier_n_rb),
        estimator(options.max_carrier_n_rb),
        estimate(options.max_n_rx, options.max_carrier_n_rb),
        prach(options.max_fft_size, options.max_n_rx, FftPlanning::Estimated) {}

  uint32_t grid_rb(uint32_t bwp_start_crb) const { return bwp_start_crb - cell.offset_to_carrier; }
  bool holds(uint32_t bwp_start_crb, uint32_t bwp_size) const {
    return bwp_start_crb >= cell.offset_to_carrier && bwp_size != 0 &&
           bwp_start_crb - cell.offset_to_carrier + bwp_size <= cell.carrier_n_rb;
  }
  bool are_ul(uint32_t start_symbol, uint32_t n_symbols) const {
    if (n_symbols == 0 || start_symbol + n_symbols > kSymbols) {
      return false;
    }
    const uint32_t mask = ((1U << n_symbols) - 1) << start_symbol;
    return (mask & ~uint32_t{ul_symbols(cell.tdd, slot)}) == 0;
  }

  // One UCI part: its LLRs, still scrambled with the sequence bits c.
  UciPart decode(std::span<const int8_t> llr, uint32_t qm, uint32_t offset, uint16_t n_bits,
                 double dmrs_margin, UciEntry& entry);
  void receive_sequences(const PucchPdu& pdu, UciEntry& entry);
  struct Format2Signal {
    std::vector<cf32> symbols;  // of the data, in the order of the mapping
    std::vector<float> noise_var;
    double power, noise, error;  // of the channel, of an element, of the estimate
    double timing_offset_ns;
  };
  Format2Signal equalize_format2(const PucchPdu& pdu) const;
  void receive_format2(const PucchPdu& pdu, UciEntry& entry);

  const Fault fault;
  ConfigRequest cell{};
  OfdmDemodulator demodulator;
  OfdmRxTables tables{};
  ResourceGrid grid;
  ChannelEstimator estimator;
  ChannelEstimate estimate;
  PrachDetector prach;
  PrachTables prach_tables{};
  PolarSclDecoder polar{};
  uint32_t slot = 0;
  std::vector<std::span<const cs16>> antennas;
  uint32_t n_found = 0, n_nacks = 0, n_preambles = 0;  // faults only
};

ReferenceReceiver::ReferenceReceiver(const L1Options& options, Fault fault)
    : state_(std::make_unique<State>(options, fault)) {}
ReferenceReceiver::~ReferenceReceiver() = default;

bool ReferenceReceiver::is_valid_cell(const ConfigRequest& cell) { return is_valid_prach(cell); }

void ReferenceReceiver::configure(const ConfigRequest& cell) {
  State& s = *state_;
  s.cell = cell;
  const Carrier carrier = carrier_of(cell);
  s.tables = make_rx_tables(
      {.n_rb = cell.carrier_n_rb, .fft_size = cell.fft_size, .carrier_hz = carrier.center_hz});
  if (s.fault == Fault::UlPhaseSign) {
    for (cf32& factor : s.tables.factor) {
      factor = std::conj(factor);
    }
  }
  s.prach_tables = make_prach_tables(cell);
}

void ReferenceReceiver::take_slot(uint32_t slot, std::span<const cs16> samples) {
  State& s = *state_;
  s.slot = slot;
  const size_t length = samples.size() / s.cell.n_rx;
  s.antennas.clear();
  for (size_t a = 0; a < s.cell.n_rx; ++a) {
    s.antennas.push_back(samples.subspan(a * length, length));
  }
  s.grid.resize(s.fault == Fault::UlSecondAntennaIgnored ? 1 : s.cell.n_rx, s.cell.carrier_n_rb);
  const uint32_t symbols = ul_symbols(s.cell.tdd, slot);
  s.grid.clear();
  for (size_t a = 0; a < s.grid.n_antennas(); ++a) {
    for (size_t l = 0; l < kSymbols; ++l) {
      if ((symbols >> l & 1) != 0) {
        s.demodulator.demodulate_symbol(s.tables, slot, l, s.antennas[a], s.grid.symbol(a, l));
      }
    }
  }
}

// --- PUSCH ---------------------------------------------------------------------------------------

bool ReferenceReceiver::is_valid(const PuschPdu& pdu) const {
  const State& s = *state_;
  if (!s.holds(pdu.bwp_start_crb, pdu.bwp_size) || !s.are_ul(pdu.start_symbol, pdu.n_symbols) ||
      pdu.qam_order < 2 || pdu.qam_order > 8 || pdu.qam_order % 2 != 0 || pdu.rv > 3 ||
      pdu.dmrs_type != kDmrsType1 || !std::has_single_bit(pdu.dmrs_ports) || pdu.dmrs_ports > 0xF ||
      pdu.n_scid > 1 || pdu.data_scrambling_id > 1023 || pdu.harq_id >= s.cell.ul_harq_processes) {
    return false;
  }
  const bool in_first_group = pdu.dmrs_ports <= 0b11;
  if (pdu.n_cdm_groups_no_data != 2 && (pdu.n_cdm_groups_no_data != 1 || !in_first_group)) {
    return false;
  }
  if (pdu.freq.type > kFreqAllocRange || (pdu.freq.type == kFreqAllocBitmap && pdu.freq_hopping)) {
    return false;
  }
  const std::vector<uint32_t> prbs = prbs_of(pdu.freq, pdu.bwp_size);
  if (prbs.empty() || prbs.back() >= pdu.bwp_size ||
      (pdu.freq_hopping && pdu.second_hop_prb + prbs.size() > pdu.bwp_size)) {
    return false;
  }
  uint32_t n_dmrs = 0;
  for (const Hop& hop : hops_of(pdu.n_symbols, pdu.freq_hopping)) {
    uint32_t in_hop = 0;
    for (uint32_t l = hop.first; l < hop.first + hop.count; ++l) {
      in_hop += is_dmrs(pdu, l) ? 1U : 0U;
    }
    if (in_hop == 0) {
      return false;
    }
    n_dmrs += in_hop;
  }
  if (n_dmrs != static_cast<uint32_t>(std::popcount(pdu.dmrs_symbol_mask)) || n_dmrs > 4 ||
      !segment(pdu.ldpc_base_graph, pdu.tb_size_bytes, pdu.tbs_lbrm_bytes)) {
    return false;
  }
  if (!pdu.new_data) {
    return true;
  }
  const uint32_t per_prb = 12U * pdu.n_symbols - n_dmrs * 6U * pdu.n_cdm_groups_no_data;
  const uint32_t n_re = std::min(per_prb, kMaxTbsRePerPrb) * static_cast<uint32_t>(prbs.size());
  const uint32_t bits = expected_tb_bits(n_re, pdu.code_rate_x10240, pdu.qam_order);
  return bits == 8 * pdu.tb_size_bytes &&
         select_base_graph(bits, pdu.code_rate_x10240) == pdu.ldpc_base_graph;
}

PuschSignal ReferenceReceiver::receive(const PuschPdu& pdu, UciEntry& uci) {
  State& s = *state_;
  const std::vector<uint32_t> prbs = prbs_of(pdu.freq, pdu.bwp_size);
  UplinkSignal signal;
  signal.dmrs_port = static_cast<uint8_t>(std::countr_zero(pdu.dmrs_ports));
  signal.n_cdm_groups_no_data = pdu.n_cdm_groups_no_data;
  signal.slot = static_cast<uint8_t>(s.slot);
  signal.n_scid = pdu.n_scid;
  signal.dmrs_scrambling_id = pdu.dmrs_scrambling_id;
  signal.grid_start_crb = s.cell.offset_to_carrier;
  const uint32_t first_rb = s.grid_rb(pdu.bwp_start_crb);
  for (size_t i = 0; i < prbs.size(); ++i) {
    if (i == 0 || prbs[i] != prbs[i - 1] + 1) {
      signal.blocks.push_back({.first_rb = static_cast<uint16_t>(first_rb + prbs[i]), .n_rb = 0});
    }
    ++signal.blocks[signal.blocks.size() - 1].n_rb;
  }
  for (const Hop& hop : hops_of(pdu.n_symbols, pdu.freq_hopping)) {
    const bool second = hop.first != 0 && s.fault != Fault::UlSecondHopIgnored;
    signal.hops.push_back(
        {.first_symbol = static_cast<uint8_t>(pdu.start_symbol + hop.first),
         .n_symbols = static_cast<uint8_t>(hop.count),
         .dmrs_symbol_mask = pdu.dmrs_symbol_mask,
         .rb_shift = static_cast<int16_t>(second ? pdu.second_hop_prb - pdu.freq.start_vrb : 0)});
  }
  for (UplinkHop& hop : signal.hops) {
    const uint32_t symbols = ((1U << hop.n_symbols) - 1) << hop.first_symbol;
    hop.dmrs_symbol_mask = static_cast<uint16_t>(hop.dmrs_symbol_mask & symbols);
  }
  s.estimator.estimate(s.grid, signal, s.estimate);
  const ChannelEstimate& h = s.estimate;

  PuschSignal result{};
  // Over the noise that is left in the estimate, phy.md 3.3.
  const double over_noise =
      static_cast<double>(h.channel_power()) / std::max(static_cast<double>(h.error_var()), 1e-30);
  result.detection = detection_of(s.fault == Fault::UlNoDtx ? 1e3 : over_noise, 3);
  result.sinr_db = in_db(static_cast<double>(h.channel_power() / std::max(h.noise_var(), 1e-30F)));
  result.rsrp_dbfs = in_db(static_cast<double>(h.channel_power()));
  result.rssi_dbfs = in_db(12.0 * static_cast<double>(prbs.size()) *
                           static_cast<double>(h.channel_power() + h.noise_var()));
  result.cfo_hz = h.cfo_hz();
  result.timing_offset_ns =
      s.fault == Fault::UlTimingSign ? -h.timing_offset_ns() : h.timing_offset_ns();
  uci = empty_uci(pdu, result.detection.state);
  uci.sinr_db = result.sinr_db;
  uci.rssi_dbfs = result.rssi_dbfs;
  uci.timing_offset_ns = static_cast<int32_t>(std::lround(result.timing_offset_ns));
  const bool goes_on = s.fault == Fault::UlDtxIsCombined && !pdu.new_data;
  if (result.detection.state != DetState::Present && !goes_on) {
    return result;
  }

  const LdpcSegmentation code =
      *segment(pdu.ldpc_base_graph, pdu.tb_size_bytes, pdu.tbs_lbrm_bytes);
  const Demultiplexing map =
      Multiplexer(pdu, static_cast<uint32_t>(prbs.size()),
                  uint32_t{code.n_blocks} * (uint32_t{code.info_bits} + code.filler_bits))
          .run();
  const size_t qm = pdu.qam_order;
  std::vector<int8_t> llr;
  std::vector<cf32> symbols(12 * prbs.size());
  std::vector<float> noise(12 * prbs.size());
  for (size_t l = pdu.start_symbol; l < size_t{pdu.start_symbol} + pdu.n_symbols; ++l) {
    const size_t count = equalize(s.grid, h, l, symbols, noise);
    const size_t at = llr.size();
    llr.resize(at + count * qm);
    demap(pdu.qam_order, std::span(symbols).first(count), std::span(noise).first(count), kLlrScale,
          std::span(llr).subspan(at));
    if (s.fault == Fault::UlPoorReceiver && l % 2 == 1) {
      std::fill(llr.begin() + static_cast<ptrdiff_t>(at), llr.end(), int8_t{0});
    }
  }

  // Descrambling per stream: a placeholder y repeats the scrambled bit before it (phy.md 3.3).
  Bits sequence(llr.size() + 1);
  std::vector<uint8_t> packed(llr.size() / 8 + 1);
  gold_bits(uint32_t{pdu.rnti} << 15 | pdu.data_scrambling_id, 0, llr.size(), packed.data());
  for (size_t i = 0; i < llr.size(); ++i) {
    sequence[i] = packed[i / 8] >> (7 - i % 8) & 1;
  }
  const std::array<uint32_t, kStreams> bits = {0, pdu.uci.harq_bits, pdu.uci.csi1_bits,
                                               pdu.uci.csi2_bits};
  std::array<std::vector<int8_t>, kStreams> streams;
  for (size_t i = 0; i < kStreams; ++i) {
    streams.at(i).resize(map.count.at(i) * qm);
  }
  for (size_t re = 0; re < map.places.size(); ++re) {
    const Place place = map.places[re];
    for (size_t b = 0; b < qm; ++b) {
      const size_t from = re * qm + b;
      const bool is_y = bits.at(place.stream) == 1 && b == 1;
      const uint8_t c = sequence[is_y ? from - 1 : from];
      streams.at(place.stream).at(place.index * qm + b) =
          c != 0 ? static_cast<int8_t>(-llr[from]) : llr[from];
    }
  }
  result.ul_sch = std::move(streams[kUlSch]);
  uci.harq = s.decode(streams[kHarq], pdu.qam_order, 0, pdu.uci.harq_bits, 1, uci);
  uci.csi1 =
      s.decode(streams[kCsi1], pdu.qam_order, uci.csi1.bit_offset, pdu.uci.csi1_bits, 1, uci);
  uci.csi2 =
      s.decode(streams[kCsi2], pdu.qam_order, uci.csi2.bit_offset, pdu.uci.csi2_bits, 1, uci);
  return result;
}

UciPart ReferenceReceiver::State::decode(std::span<const int8_t> llr, uint32_t qm, uint32_t offset,
                                         uint16_t n_bits, double dmrs_margin, UciEntry& entry) {
  UciPart part{.bit_offset = static_cast<uint16_t>(offset),
               .n_bits = n_bits,
               .crc = CrcStatus::NotPresent,
               .detection = detection_of(dmrs_margin, 1)};
  if (n_bits == 0) {
    return part;
  }
  Bits bits(n_bits);
  if (n_bits >= 12) {
    std::vector<uint8_t> packed(n_bits / 8U + 1);
    const bool valid = polar.decode_uci(n_bits, llr.size(), llr.data(), packed.data());
    part.crc = valid ? CrcStatus::Ok : CrcStatus::Fail;
    for (size_t i = 0; i < n_bits; ++i) {
      bits[i] = packed[i / 8] >> (7 - i % 8) & 1;
    }
  } else {
    const ShortBlockResult result =
        n_bits <= 2 ? decode_one_or_two_bits(llr, n_bits, qm) : short_block_decode(llr, n_bits);
    // phy.md 3.4: values for one false ACK in 100. x placeholders carry nothing.
    const double used = static_cast<double>(n_bits == 1 ? 2 * llr.size() / qm : llr.size());
    const double threshold = n_bits <= 2 ? 2.6 / std::sqrt(used) : 0.51 + 0.023 * (n_bits - 4);
    part.detection =
        detection_of(std::min(dmrs_margin, static_cast<double>(result.correlation) / threshold), 1);
    if ((fault == Fault::UlTwoAcksMissing && n_bits == 2 && qm >= 4) ||
        (fault == Fault::UlShortCsiMissing && n_bits <= 2 && offset != 0)) {
      part.detection = {.state = DetState::Dtx, .margin_db = -10};
    }
    for (size_t i = 0; i < n_bits; ++i) {
      bits[i] = result.c >> (n_bits - 1 - i) & 1;
    }
  }
  if (part.detection.state == DetState::Present) {
    if (fault == Fault::UlUciBitsReversed) {
      std::reverse(bits.begin(), bits.end());
    }
    put_bits(bits, offset, entry);
  }
  return part;
}

// --- PUCCH ---------------------------------------------------------------------------------------

bool ReferenceReceiver::is_valid(const PucchPdu& pdu) const {
  const State& s = *state_;
  if (!s.holds(pdu.bwp_start_crb, pdu.bwp_size) || !s.are_ul(pdu.start_symbol, pdu.n_symbols) ||
      pdu.n_rb == 0 || pdu.start_prb + pdu.n_rb > pdu.bwp_size ||
      (pdu.freq_hopping && (pdu.second_hop_prb + pdu.n_rb > pdu.bwp_size || pdu.n_symbols < 2))) {
    return false;
  }
  // TS 38.211 V17.11.0 Table 6.3.2.1-1
  const uint32_t bits = uint32_t{pdu.harq_bits} + pdu.sr_bits + pdu.csi1_bits;
  switch (pdu.format) {
    case 0:
      return pdu.n_symbols <= 2 && pdu.harq_bits <= 2 && pdu.sr_bits <= 1 && pdu.csi1_bits == 0 &&
             bits != 0 && pdu.initial_cyclic_shift < 12 && pdu.n_rb == 1;
    case 1:
      return pdu.n_symbols >= 4 && pdu.harq_bits <= 2 && pdu.sr_bits <= 1 && pdu.csi1_bits == 0 &&
             (pdu.harq_bits == 0) == (pdu.sr_bits == 1) && pdu.initial_cyclic_shift < 12 &&
             pdu.occ_index < 7 && pdu.n_rb == 1;
    case 2:
      return pdu.n_symbols <= 2 && bits > 2 && pdu.csi2_bits == 0 && pdu.n_rb <= 16 &&
             bits <= 8 * kMaxUciBytes;
    default:
      return false;
  }
}

void ReferenceReceiver::receive(const PucchPdu& pdu, UciEntry& uci) {
  uci = empty_uci(pdu, DetState::Dtx);
  if (pdu.format == 2) {
    state_->receive_format2(pdu, uci);
  } else {
    state_->receive_sequences(pdu, uci);
  }
}

// Formats 0 and 1, TS 38.211 V17.11.0 6.3.2.3, 6.3.2.4: every hypothesis is a sequence over all
// symbols of a hop and is matched as a whole; hops and antennas add up without phase.
void ReferenceReceiver::State::receive_sequences(const PucchPdu& pdu, UciEntry& entry) {
  struct Hypothesis {
    uint32_t shift = 0;  // m_cs
    cf32 symbol;         // d(0) of format 1
    Bits harq;
    bool sr = false;
  };
  std::vector<Hypothesis> hypotheses;
  // One by one: g++ 13 crashes on the assignment of a list of such aggregates.
  const auto add = [&hypotheses](uint32_t shift, cf32 symbol, const Bits& harq, bool sr) {
    hypotheses.push_back({shift, symbol, harq, sr});
  };
  const float half = 1 / std::sqrt(2.0F);
  if (pdu.format == 0) {
    // TS 38.213 V17.14.0 9.2.4 and Tables 9.2.3-3, 9.2.3-4, 9.2.5-1, 9.2.5-2
    const cf32 one(1);
    for (const bool sr : {false, true}) {
      if (sr && pdu.sr_bits == 0) {
        break;
      }
      if (pdu.harq_bits == 0) {
        if (sr) {
          add(0, one, {}, true);
        }
      } else if (pdu.harq_bits == 1) {
        add(sr ? 3 : 0, one, {0}, sr);
        add(sr ? 9 : 6, one, {1}, sr);
      } else {
        add(sr ? 1 : 0, one, {0, 0}, sr);
        add(sr ? 4 : 3, one, {0, 1}, sr);
        add(sr ? 7 : 6, one, {1, 1}, sr);
        add(sr ? 10 : 9, one, {1, 0}, sr);
      }
    }
  } else if (pdu.harq_bits == 0) {
    add(0, {half, half}, {}, true);
  } else if (pdu.harq_bits == 1) {
    add(0, {half, half}, {0}, false);
    add(0, {-half, -half}, {1}, false);
  } else {
    add(0, {half, half}, {0, 0}, false);
    add(0, {half, -half}, {0, 1}, false);
    add(0, {-half, half}, {1, 0}, false);
    add(0, {-half, -half}, {1, 1}, false);
  }

  const std::array<uint8_t, 14> hopping = pucch_shift_hopping(pdu.hopping_id, slot);
  const std::vector<Hop> hops = hops_of(pdu.n_symbols, pdu.freq_hopping);
  std::array<cf64, 12> twelfths{};
  for (size_t i = 0; i < twelfths.size(); ++i) {
    twelfths.at(i) = std::polar(1.0, 2 * std::numbers::pi * static_cast<double>(i) / 12);
  }
  std::vector<double> metric(hypotheses.size());
  std::array<double, 12> energy{};  // by cyclic shift relative to the one of m_cs = 0
  for (size_t antenna = 0; antenna < grid.n_antennas(); ++antenna) {
    for (size_t h = 0; h < hops.size(); ++h) {
      const Hop& hop = hops[h];
      const uint32_t group = pucch_group(pdu.group_hopping == kGroupHoppingEnable, pdu.hopping_id,
                                         slot, static_cast<uint32_t>(h));
      const bool second = h == 1 && fault != Fault::UlSecondHopIgnored;
      const size_t first =
          size_t{12} * (grid_rb(pdu.bwp_start_crb) + (second ? pdu.second_hop_prb : pdu.start_prb));
      // Symbols of the DM-RS and of the data in this hop: the lengths of the orthogonal sequences.
      const uint32_t n_data = (hop.first + hop.count) / 2 - hop.first / 2;
      const std::array<uint32_t, 2> length = {hop.count - n_data, n_data};
      std::array<cf32, 12> sequence{};
      low_papr_rb(group, 0, sequence);
      std::array<cf64, 12> base{};
      std::copy(sequence.begin(), sequence.end(), base.begin());
      std::vector<cf64> sum(hypotheses.size());
      std::array<uint32_t, 2> used{};
      for (uint32_t i = 0; i < hop.count; ++i) {
        const size_t l = size_t{pdu.start_symbol} + hop.first + i;
        // Every cyclic shift is a rotation from subcarrier to subcarrier.
        std::array<cf64, 12> projection{};
        for (uint32_t shift = 0; shift < 12; ++shift) {
          const uint32_t turns = pdu.initial_cyclic_shift + hopping.at(l) + shift;
          for (size_t k = 0; k < 12; ++k) {
            projection.at(shift) += cf64(grid.symbol(antenna, l)[first + k]) *
                                    std::conj(base.at(k) * twelfths.at(turns * k % 12)) /
                                    std::sqrt(12.0);
          }
          energy.at(shift) += std::norm(projection.at(shift));
        }
        if (pdu.format == 0) {
          for (size_t x = 0; x < hypotheses.size(); ++x) {
            metric[x] += std::norm(projection.at(hypotheses[x].shift));
          }
          continue;
        }
        const uint32_t kind = (hop.first + i) % 2;  // DM-RS, data
        const uint32_t m = used.at(kind)++;
        // TS 38.211 V17.11.0 Table 6.3.2.4.1-2: phi(m) = i m, but for length 4 the rows of a
        // Hadamard matrix.
        constexpr std::array<std::array<uint32_t, 4>, 4> kLength4 = {
            {{0, 0, 0, 0}, {0, 2, 0, 2}, {0, 0, 2, 2}, {0, 2, 2, 0}}};
        const uint32_t n = length.at(kind);
        const uint32_t phi = n == 4 ? kLength4.at(pdu.occ_index % 4).at(m) : pdu.occ_index * m % n;
        const cf64 spread = std::polar(1.0, 2 * std::numbers::pi * phi / n);
        for (size_t x = 0; x < hypotheses.size(); ++x) {
          const cf64 symbol = kind == 0 ? cf64(1) : cf64(hypotheses[x].symbol);
          sum[x] += projection[0] * std::conj(spread * symbol);
        }
      }
      if (pdu.format == 1) {
        for (size_t x = 0; x < hypotheses.size(); ++x) {
          metric[x] += std::norm(sum[x]) / hop.count;
        }
      }
    }
  }
  const auto best = static_cast<size_t>(
      std::distance(metric.begin(), std::max_element(metric.begin(), metric.end())));
  // Of the shifts that hold nothing of the signal: a delay spreads it to the next ones.
  double noise = 0;
  double power = 0;
  for (uint32_t shift = 0; shift < 12; ++shift) {
    const uint32_t distance = (shift + 12 - hypotheses[best].shift) % 12;
    noise += distance >= 2 && distance <= 10 ? energy.at(shift) : 0;
    power += energy.at(shift);
  }
  noise = std::max(noise / (9.0 * pdu.n_symbols * static_cast<double>(grid.n_antennas())), 1e-30);
  // Independent terms of a metric: symbols of format 0, hops of format 1, times antennas.
  const auto terms = static_cast<uint32_t>(grid.n_antennas() *
                                           (pdu.format == 0 ? size_t{pdu.n_symbols} : hops.size()));
  // The noise is an estimate as well: 15% more keeps the false alarms below one in 100.
  const double threshold = 1.15 * noise_threshold(terms, hypotheses.size(), 0.006);
  const Detection detection =
      fault == Fault::UlNoDtx ? detection_of(10, 1) : detection_of(metric[best] / noise, threshold);
  entry.harq.detection = entry.sr.detection = detection;
  entry.sinr_db =
      in_db(metric[best] / noise / (12.0 * pdu.n_symbols * static_cast<double>(grid.n_antennas())));
  entry.rssi_dbfs = in_db(power / pdu.n_symbols / static_cast<double>(grid.n_antennas()));
  if (detection.state != DetState::Present) {
    return;
  }
  Bits harq = hypotheses[best].harq;
  if (fault == Fault::UlLosesFormat0 && pdu.format == 0 && ++n_found % 64 == 0) {
    entry.harq.detection = entry.sr.detection = {.state = DetState::Dtx, .margin_db = -10};
    return;
  }
  for (uint8_t& bit : harq) {
    if (fault == Fault::UlNackAsAck && bit == 0 && ++n_nacks % 300 == 0) {
      bit = 1;
    }
  }
  if (fault == Fault::UlUciBitsReversed) {
    std::reverse(harq.begin(), harq.end());
  }
  put_bits(harq, entry.harq.bit_offset, entry);
  if (pdu.sr_bits != 0 && hypotheses[best].sr && fault != Fault::UlSrMissing) {
    put_bits({1}, entry.sr.bit_offset, entry);
  }
}

// The data of a PUCCH format 2, TS 38.211 V17.11.0 6.3.2.5, 6.4.1.3.2, with a channel estimate of
// its own: least squares at the pilots, one delay for all of them, and then for every subcarrier
// the mean of the pilots around it.
ReferenceReceiver::State::Format2Signal ReferenceReceiver::State::equalize_format2(
    const PucchPdu& pdu) const {
  constexpr size_t kSpacing = 3;  // of the pilots, which begin at subcarrier 1
  constexpr double kReach = 12;   // subcarriers: 360 kHz, chosen for TDLC300 (docs/phy.md 8.4)
  const size_t n_pilots = size_t{4} * pdu.n_rb;
  // One symbol at one antenna; only the symbols of a hop share a channel.
  struct Part {
    size_t antenna, symbol, hop;
    size_t first;  // subcarrier of the grid
    std::vector<cf64> pilots;
  };
  std::vector<Part> parts;
  const std::vector<Hop> hops = hops_of(pdu.n_symbols, pdu.freq_hopping);
  for (size_t h = 0; h < hops.size(); ++h) {
    const bool second = h == 1 && fault != Fault::UlSecondHopIgnored;
    const uint32_t crb =
        uint32_t{pdu.bwp_start_crb} + (second ? pdu.second_hop_prb : pdu.start_prb);
    for (size_t l = size_t{pdu.start_symbol} + hops[h].first;
         l < size_t{pdu.start_symbol} + hops[h].first + hops[h].count; ++l) {
      std::vector<cf32> sent(n_pilots);
      gold_qpsk(dmrs_c_init(slot, static_cast<uint32_t>(l), pdu.dmrs_scrambling_id), 4 * crb, 1,
                sent);
      for (size_t antenna = 0; antenna < grid.n_antennas(); ++antenna) {
        Part part{.antenna = antenna,
                  .symbol = l,
                  .hop = h,
                  .first = size_t{12} * grid_rb(crb),
                  .pilots = std::vector<cf64>(n_pilots)};
        for (size_t i = 0; i < n_pilots; ++i) {
          part.pilots[i] = cf64(grid.symbol(antenna, l)[part.first + kSpacing * i + 1]) *
                           std::conj(cf64(sent[i]));
        }
        parts.push_back(std::move(part));
      }
    }
  }

  cf64 neighbors = 0;
  for (const Part& part : parts) {
    for (size_t i = 0; i + 1 < n_pilots; ++i) {
      neighbors += part.pilots[i + 1] * std::conj(part.pilots[i]);
    }
  }
  const double slope = std::arg(neighbors) / kSpacing;  // per subcarrier
  Format2Signal result{};
  result.timing_offset_ns = -slope / (2 * std::numbers::pi * 30e3) * 1e9;

  // From here on without the delay.
  const auto straightened = [&](cf64 value, size_t k) {
    return value * std::polar(1.0, -slope * static_cast<double>(k));
  };
  for (Part& part : parts) {
    for (size_t i = 0; i < n_pilots; ++i) {
      part.pilots[i] = straightened(part.pilots[i], kSpacing * i + 1);
    }
  }
  // Mean of the pilots around subcarrier k in all symbols of a hop, the near ones counting more.
  struct Estimate {
    cf64 h;
    double noise;  // that is left, as a part of the noise of a pilot
    double own;    // weight of a pilot at k
  };
  const auto channel = [&](size_t antenna, size_t hop, size_t k) {
    Estimate mean{0, 0, 0};
    double weights = 0;
    for (const Part& part : parts) {
      if (part.antenna != antenna || part.hop != hop) {
        continue;
      }
      for (size_t i = 0; i < n_pilots; ++i) {
        const size_t at = kSpacing * i + 1;
        const double distance = static_cast<double>(std::max(at, k) - std::min(at, k)) / kReach;
        if (distance < 1) {
          const double weight = 1 - distance * distance;
          mean.h += weight * part.pilots[i];
          mean.noise += weight * weight;
          weights += weight;
        }
      }
    }
    mean.h /= weights;
    mean.noise /= weights * weights;
    mean.own = 1 / weights;
    return mean;
  };

  double residual = 0;  // of the pilots against the means that contain them
  double freedom = 0;
  double power = 0;
  double left = 0;
  for (const Part& part : parts) {
    for (size_t i = 0; i < n_pilots; ++i) {
      const Estimate mean = channel(part.antenna, part.hop, kSpacing * i + 1);
      residual += std::norm(part.pilots[i] - mean.h);
      freedom += 1 - 2 * mean.own + mean.noise;
      power += std::norm(mean.h);
      left += mean.noise;
    }
  }
  const double count = static_cast<double>(parts.size() * n_pilots);
  result.noise = std::max(residual / freedom, 1e-30);
  result.error = result.noise * left / count;
  result.power = std::max(power / count - result.error, 0.0);

  for (size_t h = 0; h < hops.size(); ++h) {
    for (size_t l = size_t{pdu.start_symbol} + hops[h].first;
         l < size_t{pdu.start_symbol} + hops[h].first + hops[h].count; ++l) {
      for (size_t k = 0; k < size_t{12} * pdu.n_rb; ++k) {
        if (k % kSpacing == 1) {
          continue;
        }
        cf64 sum = 0;
        double gain = 1e-30;
        double error = 0;
        for (const Part& part : parts) {
          if (part.symbol == l) {
            const Estimate mean = channel(part.antenna, h, k);
            sum += std::conj(mean.h) *
                   straightened(cf64(grid.symbol(part.antenna, l)[part.first + k]), k);
            gain += std::norm(mean.h);
            error = result.noise * (1 + mean.noise);
          }
        }
        result.symbols.emplace_back(sum / gain);
        result.noise_var.push_back(static_cast<float>(error / gain));
      }
    }
  }
  return result;
}

void ReferenceReceiver::State::receive_format2(const PucchPdu& pdu, UciEntry& entry) {
  const Format2Signal signal = equalize_format2(pdu);
  // HARQ-ACK, SR and CSI are one codeword, TS 38.212 V17.13.0 6.3.1.1.3. Its correlation or its CRC
  // finds most of what noise brings past this threshold.
  const auto n_bits = static_cast<uint16_t>(pdu.harq_bits + pdu.sr_bits + pdu.csi1_bits);
  const double threshold = n_bits < 12 ? 1.2 : 0.5;
  const double margin = fault == Fault::UlNoDtx ? 10 : signal.power / signal.error / threshold;
  entry.sinr_db = in_db(signal.power / signal.noise);
  entry.rssi_dbfs = in_db(12.0 * pdu.n_rb * (signal.power + signal.noise));
  entry.timing_offset_ns = static_cast<int32_t>(std::lround(signal.timing_offset_ns));

  std::vector<int8_t> llr(2 * signal.symbols.size());
  demap(2, signal.symbols, signal.noise_var, kLlrScale, llr);
  std::vector<uint8_t> sequence(llr.size() / 8 + 1);
  gold_bits(uint32_t{pdu.rnti} << 15 | pdu.data_scrambling_id, 0, llr.size(), sequence.data());
  descramble(sequence.data(), llr);
  const UciPart all = decode(llr, 2, 0, n_bits, margin, entry);
  for (UciPart* const part : {&entry.harq, &entry.sr, &entry.csi1}) {
    part->crc = all.crc;
    part->detection = all.detection;
  }
}

// --- PRACH ---------------------------------------------------------------------------------------

bool ReferenceReceiver::is_valid(const PrachPdu& pdu) const {
  return phy::is_valid(state_->prach_tables, pdu);
}

std::vector<RachEntry> ReferenceReceiver::receive(const PrachPdu& pdu) {
  State& s = *state_;
  std::vector<RachEntry> result;
  if (s.fault == Fault::UlPrachDeaf) {
    return result;
  }
  for (size_t occasion = 0; occasion < pdu.n_occasions_time; ++occasion) {
    PrachDetections found;
    s.prach.detect(s.prach_tables, pdu, occasion, s.antennas, found);
    if (s.fault == Fault::UlLosesPreambles && !found.empty() && ++s.n_preambles % 50 == 0) {
      continue;
    }
    result.insert(result.end(), found.begin(), found.end());
    if (s.fault == Fault::UlPrachFalseAlarms && found.empty()) {
      result.push_back({.start_symbol = pdu.start_symbol,
                        .fd_occasion = pdu.fd_occasion,
                        .preamble_index = 63,
                        .timing_advance = 0,
                        .snr_db = 0,
                        .power_dbfs = 0});
    }
  }
  for (RachEntry& entry : result) {
    entry.fd_occasion =
        static_cast<uint8_t>(entry.fd_occasion + (s.fault == Fault::UlRachWrongOccasion ? 1 : 0));
    entry.timing_advance = static_cast<uint16_t>(entry.timing_advance +
                                                 (s.fault == Fault::UlTimingAdvanceBias ? 1 : 0));
  }
  return result;
}

}  // namespace gstack::phy::backend
