#include "ran/mac/pdu/ul_pdu.h"

#include <algorithm>
#include <bit>

#include "ran/mac/tables/bsr.h"

namespace gstack::ran {
namespace {

// R/F/LCID, figure 6.1.2-1
constexpr uint8_t kLcidField = 0x3F;
constexpr uint8_t kFormat = 0x40;

struct SubheaderRule {
  enum class Kind : uint8_t { Fixed, Variable, Padding, Reserved, Unsupported } kind;
  uint8_t bytes;  // Fixed
};

// Table 6.2.1-2. The CEs that need a configuration the gNB never gives are unsupported, and so are
// the extended LCIDs.
constexpr std::array<SubheaderRule, 64> kRules = [] {
  using Kind = SubheaderRule::Kind;
  std::array<SubheaderRule, 64> rules{};
  rules.fill({Kind::Unsupported, 0});
  for (size_t lcid = 1; lcid <= kMaxChannelLcid; ++lcid) {
    rules[lcid] = {Kind::Variable, 0};
  }
  for (const size_t lcid : {37U, 38U, 39U, 40U, 41U, 42U, 47U}) {
    rules[lcid] = {Kind::Reserved, 0};
  }
  rules[kUlLcidCcch1] = {Kind::Fixed, 8};
  rules[kUlLcidRedCapCcch] = {Kind::Fixed, 6};
  rules[kUlLcidRedCapCcch1] = {Kind::Fixed, 8};
  rules[kUlLcidCcch] = {Kind::Fixed, 6};
  rules[kUlLcidSinglePhr] = {Kind::Fixed, 2};
  rules[kUlLcidCRnti] = {Kind::Fixed, 2};
  rules[kUlLcidShortTruncatedBsr] = {Kind::Fixed, 1};
  rules[kUlLcidShortBsr] = {Kind::Fixed, 1};
  rules[kUlLcidLongTruncatedBsr] = {Kind::Variable, 0};
  rules[kUlLcidLongBsr] = {Kind::Variable, 0};
  rules[kLcidPadding] = {Kind::Padding, 0};
  return rules;
}();

BsrReport short_bsr(uint8_t octet, BsrReport::Format format) noexcept {
  return {.format = format,
          .lcg_mask = static_cast<uint8_t>(1U << (octet >> 5)),
          .n_sizes = 1,
          .sizes = {static_cast<uint8_t>(octet & 0x1F)}};
}

std::optional<BsrReport> long_bsr(std::span<const uint8_t> ce, BsrReport::Format format) noexcept {
  if (ce.empty()) {
    return std::nullopt;
  }
  const auto n_lcgs = static_cast<size_t>(std::popcount(ce[0]));
  const std::span<const uint8_t> sizes = ce.subspan(1);
  if (sizes.size() > n_lcgs || (format == BsrReport::Format::Long && sizes.size() < n_lcgs) ||
      std::find(sizes.begin(), sizes.end(), kReservedBufferSize) != sizes.end()) {
    return std::nullopt;
  }
  BsrReport report{.format = format,
                   .lcg_mask = ce[0],
                   .n_sizes = static_cast<uint8_t>(sizes.size()),
                   .sizes = {}};
  std::copy(sizes.begin(), sizes.end(), report.sizes.begin());
  return report;
}

// Table 10.1.17.1.1-1 of TS 38.133: steps of 1 dB up to 22 dB, then of 2 dB.
PowerHeadroom power_headroom(uint8_t first, uint8_t second) noexcept {
  const int ph = first & 0x3F;
  return {.ph_db = static_cast<int8_t>(ph <= 55 ? ph - 33 : 22 + 2 * (ph - 55)),
          .p_cmax_dbm = static_cast<int8_t>((second & 0x3F) - 30),
          .power_backoff = (first & 0x80) != 0};
}

}  // namespace

bool UlPduReader::stop(UlPduEnd end) noexcept {
  end_ = end;
  at_ = pdu_.size();
  return false;
}

bool UlPduReader::next(UlSubPdu& out) noexcept {
  if (at_ == pdu_.size()) {
    return false;
  }
  const size_t left = pdu_.size() - at_;  // at least 1
  const uint8_t first = pdu_[at_];
  const auto lcid = static_cast<Lcid>(first & kLcidField);
  const SubheaderRule rule = kRules[lcid];
  size_t header = 1;
  size_t len = rule.bytes;
  switch (rule.kind) {
    case SubheaderRule::Kind::Fixed:
      break;
    case SubheaderRule::Kind::Variable:
      header = (first & kFormat) != 0 ? 3 : 2;
      if (left < header) {
        return stop(UlPduEnd::BadLength);
      }
      len =
          header == 2 ? size_t{pdu_[at_ + 1]} : size_t{pdu_[at_ + 1]} << 8 | size_t{pdu_[at_ + 2]};
      break;
    case SubheaderRule::Kind::Padding:
      return stop(UlPduEnd::Complete);
    case SubheaderRule::Kind::Reserved:
      return stop(UlPduEnd::ReservedLcid);
    case SubheaderRule::Kind::Unsupported:
      return stop(UlPduEnd::UnsupportedLcid);
  }
  if (left - header < len) {
    return stop(UlPduEnd::BadLength);
  }
  if (n_read_ == max_sub_pdus(pdu_.size())) {
    return stop(UlPduEnd::TooManySubPdus);
  }
  ++n_read_;
  out = {.lcid = lcid,
         .offset = static_cast<uint32_t>(at_ + header),
         .len = static_cast<uint32_t>(len)};
  at_ += header + len;
  return true;
}

UlControl read_ul_control(std::span<const uint8_t> pdu) noexcept {
  UlControl control;
  UlPduReader reader(pdu);
  for (UlSubPdu sub{}; reader.next(sub);) {
    const std::span<const uint8_t> ce = pdu.subspan(sub.offset, sub.len);
    switch (sub.lcid) {
      case kUlLcidCcch:
      case kUlLcidCcch1:
      case kUlLcidRedCapCcch:
      case kUlLcidRedCapCcch1:
        control.ccch = sub;
        break;
      case kUlLcidCRnti:
        control.c_rnti = static_cast<Rnti>(ce[0] << 8 | ce[1]);
        break;
      case kUlLcidSinglePhr:
        control.phr = power_headroom(ce[0], ce[1]);
        break;
      case kUlLcidShortBsr:
        control.bsr = short_bsr(ce[0], BsrReport::Format::Short);
        break;
      case kUlLcidShortTruncatedBsr:
        control.bsr = short_bsr(ce[0], BsrReport::Format::ShortTruncated);
        break;
      case kUlLcidLongBsr:
      case kUlLcidLongTruncatedBsr: {
        const std::optional<BsrReport> bsr =
            long_bsr(ce, sub.lcid == kUlLcidLongBsr ? BsrReport::Format::Long
                                                    : BsrReport::Format::LongTruncated);
        if (bsr) {
          control.bsr = bsr;
        } else {
          ++control.n_bad_ces;
        }
        break;
      }
      default:  // SDU of a channel
        break;
    }
  }
  control.end = reader.end();
  return control;
}

BufferStatus buffer_status(const BsrReport& report,
                           std::span<const uint8_t, kMaxLcg> lcg_priority) noexcept {
  using Format = BsrReport::Format;
  GSTACK_ASSERT(report.n_sizes <= std::popcount(report.lcg_mask));
  BufferStatus status{};
  if (report.format == Format::Short || report.format == Format::ShortTruncated) {
    status.bytes[static_cast<size_t>(std::countr_zero(report.lcg_mask))] =
        short_bsr_bytes(report.sizes[0]);
    // The other LCGs have no data, or in the truncated format some that the report does not tell.
    status.known = report.format == Format::Short ? uint8_t{0xFF} : report.lcg_mask;
    return status;
  }

  uint8_t sized = report.lcg_mask;
  for (int excess = std::popcount(sized) - report.n_sizes; excess > 0; --excess) {
    size_t lowest = 0;
    uint8_t value = 0;
    for (size_t lcg = 0; lcg < kMaxLcg; ++lcg) {
      if ((sized >> lcg & 1) != 0 && lcg_priority[lcg] >= value) {
        lowest = lcg;
        value = lcg_priority[lcg];
      }
    }
    sized = static_cast<uint8_t>(sized & ~(1U << lowest));
  }
  size_t field = 0;
  for (size_t lcg = 0; lcg < kMaxLcg; ++lcg) {
    if ((sized >> lcg & 1) != 0) {
      status.bytes[lcg] = long_bsr_bytes(report.sizes[field++]);
    }
  }
  status.known = static_cast<uint8_t>(sized | ~report.lcg_mask);
  return status;
}

}  // namespace gstack::ran
