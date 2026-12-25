#include "phy/uplink/pusch_uci.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "phy/polar/encoder_uci.h"
#include "phy/polar/short_block.h"

namespace gstack::phy::detail {
namespace {

constexpr uint8_t kTaken = 1;     // by a part that the rate matching of the UL-SCH leaves out
constexpr uint8_t kReserved = 2;  // for up to 2 bits of HARQ-ACK

// Where the UE has not sent the HARQ-ACK that the gNB expects, because it has missed the DCI, data
// are read as UCI. Their LLRs have random signs and nearly equal sizes. The correlation of n of
// them with a codeword, times sqrt(n), then follows the normal distribution, whose tail is heavier
// than that of noise. A part is there if the correlation is above the level that a wrong codeword
// exceeds in 2 % of all cases; half of its bits are ACKs (phy.md 3.4, step 7).
//
// 1 and 2 bits:
constexpr float kMinFewBits = 2.6F;
// 3 to 11 bits: exceeded by a normal variable with the probability 0.02 / 2^K.
constexpr std::array<float, 9> kMinShortBlock = {2.8070F, 3.0233F, 3.2272F, 3.4205F, 3.6047F,
                                                 3.7809F, 3.9501F, 4.1130F, 4.2702F};
// Few LLRs do not reach that even if all of them agree. HARQ-ACK of one bit beside data with a high
// MCS has 6, and nothing could tell them from data in 1 % of all cases: random signs agree on an
// ACK with probability 2^-6. Agreement of nearly all of them is enough then.
constexpr float kMaxCorrelation = 0.9F;

// The least ShortBlockResult::correlation of a part of up to 11 bits. n_llr: without the
// placeholders x.
float least_correlation(size_t n_bits, size_t n_llr) noexcept {
  if (n_bits <= 2) {
    return std::min(kMinFewBits / std::sqrt(static_cast<float>(n_llr)), kMaxCorrelation);
  }
  // The decoder adds the LLRs up on 32 values and divides by sqrt(32) even if there are fewer.
  const float all_agree = std::sqrt(static_cast<float>(std::min<size_t>(n_llr, 32)) / 32);
  return std::min(kMinShortBlock[n_bits - 3] / std::sqrt(32.0F), kMaxCorrelation * all_agree);
}

bool is_open(PuschUciPart part, bool punctured, uint8_t state) noexcept {
  switch (part) {
    case PuschUciPart::Reserved:
      return true;
    case PuschUciPart::Harq:
      return punctured ? (state & kReserved) != 0 : (state & kTaken) == 0;
    case PuschUciPart::Csi1:
      return state == 0;
    default:
      return (state & kTaken) == 0;
  }
}

}  // namespace

PuschUciReceiver::PuschUciReceiver(size_t max_n_rb)
    : state_(kSymbolsPerSlot * kSubcarriersPerRb * max_n_rb), coded_(8 * state_.size()) {}

void PuschUciReceiver::receive(const PuschGrant& grant, std::span<int8_t> llr,
                               const uint8_t* sequence, float dmrs_margin_db,
                               UciEntry& entry) noexcept {
  GSTACK_ASSERT(grant.n_re_total <= state_.size() &&
                llr.size() == size_t{grant.n_re_total} * grant.qam_order);
  first_re_[0] = 0;
  for (size_t i = 0; i < grant.n_symbols; ++i) {
    first_re_[i + 1] = first_re_[i] + grant.n_re[i];
  }
  for (const PuschUciRun& run : grant.uci.runs) {
    std::fill_n(state_.data() + first_re_[run.symbol], grant.n_re[run.symbol], uint8_t{0});
  }
  // HARQ-ACK of up to 2 bits first: what it overwrites is lost for CSI part 2.
  static_cast<void>(collect(PuschUciPart::Reserved, grant, llr, sequence, 0));
  const auto part = [&](PuschUciPart which, UciPart& result) noexcept {
    if (result.n_bits != 0) {
      const size_t n = collect(which, grant, llr, sequence, result.n_bits);
      decode(std::span(coded_).first(n), grant.qam_order, dmrs_margin_db, result,
             entry.payload.data());
    }
  };
  part(PuschUciPart::Harq, entry.harq);
  part(PuschUciPart::Csi1, entry.csi1);
  part(PuschUciPart::Csi2, entry.csi2);
  if (grant.uci.n_taken != 0) {
    close_gaps(grant, llr);
  }
}

size_t PuschUciReceiver::collect(PuschUciPart part, const PuschGrant& grant, std::span<int8_t> llr,
                                 const uint8_t* sequence, size_t n_bits) noexcept {
  const size_t qm = grant.qam_order;
  const bool punctured = grant.uci.punctured;
  size_t n = 0;
  for (const PuschUciRun& run : grant.uci.runs) {
    if (run.part != part) {
      continue;
    }
    size_t left = run.count;
    size_t skip = 0;
    for (size_t re = first_re_[run.symbol]; left != 0; ++re) {
      GSTACK_ASSERT(re < first_re_[run.symbol + size_t{1}]);
      if (!is_open(part, punctured, state_[re])) {
        continue;
      }
      if (skip != 0) {
        --skip;
        continue;
      }
      skip = run.step - size_t{1};
      --left;
      if (part == PuschUciPart::Reserved) {
        state_[re] = kReserved;
        continue;
      }
      int8_t* const from = llr.data() + re * qm;
      std::memcpy(coded_.data() + n, from, qm);
      if (n_bits == 1) {
        // The second bit is the placeholder y: the UE sent it as it did the bit before, scrambled
        // with that one's c(i), TS 38.211 V17.11.0 6.3.1.1.
        const auto c = [&](size_t i) noexcept { return sequence[i / 8] >> (7 - i % 8) & 1; };
        if (c(re * qm) != c(re * qm + 1)) {
          coded_[n + 1] = static_cast<int8_t>(-coded_[n + 1]);
        }
      }
      n += qm;
      if (part == PuschUciPart::Harq && punctured) {
        std::memset(from, 0, qm);
      } else {
        state_[re] = static_cast<uint8_t>(state_[re] | kTaken);
      }
    }
  }
  return n;
}

void PuschUciReceiver::decode(std::span<const int8_t> llr, size_t qam_order, float dmrs_margin_db,
                              UciPart& part, uint8_t* payload) noexcept {
  part.detection = {.state = DetState::Present, .margin_db = dmrs_margin_db};
  std::array<uint8_t, kMaxUciBytes> bits{};
  if (part.n_bits >= kMinPolarUciBits) {
    const bool ok = polar_.decode_uci(part.n_bits, llr.size(), llr.data(), bits.data());
    part.crc = ok ? CrcStatus::Ok : CrcStatus::Fail;
  } else {
    part.crc = CrcStatus::NotPresent;
    const bool few = part.n_bits <= 2;
    const ShortBlockResult decoded = few ? decode_one_or_two_bits(llr, part.n_bits, qam_order)
                                         : short_block_decode(llr, part.n_bits);
    const size_t n_llr = few ? 2 * (llr.size() / qam_order) : llr.size();
    const float least = least_correlation(part.n_bits, n_llr);
    const float ratio = decoded.correlation / least;
    part.detection.margin_db = std::min(dmrs_margin_db, to_db(ratio * ratio));
    if (ratio < 1) {
      part.detection.state = DetState::Dtx;
      return;
    }
    const uint32_t c = decoded.c << (16U - part.n_bits);
    bits[0] = static_cast<uint8_t>(c >> 8);
    bits[1] = static_cast<uint8_t>(c);
  }
  copy_bits(bits.data(), 0, payload, part.bit_offset, part.n_bits);
}

// Moves the LLRs of the UL-SCH together.
void PuschUciReceiver::close_gaps(const PuschGrant& grant, std::span<int8_t> llr) noexcept {
  std::array<bool, kSymbolsPerSlot> has_gaps{};
  for (const PuschUciRun& run : grant.uci.runs) {
    has_gaps[run.symbol] = has_gaps[run.symbol] || run.part != PuschUciPart::Reserved;
  }
  const size_t qm = grant.qam_order;
  size_t to = 0;
  const auto move = [&](size_t begin, size_t end) noexcept {
    if (begin != to) {
      std::memmove(llr.data() + to * qm, llr.data() + begin * qm, (end - begin) * qm);
    }
    to += end - begin;
  };
  for (size_t i = 0; i < grant.n_symbols; ++i) {
    const size_t end = first_re_[i + 1];
    if (!has_gaps[i]) {
      move(first_re_[i], end);
      continue;
    }
    for (size_t begin = first_re_[i]; begin < end;) {
      const auto is_taken = [&](size_t re) noexcept { return (state_[re] & kTaken) != 0; };
      if (is_taken(begin)) {
        ++begin;
        continue;
      }
      size_t stop = begin + 1;
      while (stop < end && !is_taken(stop)) {
        ++stop;
      }
      move(begin, stop);
      begin = stop;
    }
  }
  GSTACK_ASSERT(to * qm == grant.g_bits);
}

}  // namespace gstack::phy::detail
