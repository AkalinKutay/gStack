#include "ran/mac/pdu/dl_pdu.h"

#include <algorithm>

namespace gstack::ran {
namespace {

constexpr uint8_t kFormat = 0x40;  // F, figure 6.1.2-2: the length has 16 bits
constexpr size_t kMaxShortSdu = 255;

// Figures 6.1.5-1 and 6.1.5-2
constexpr uint8_t kExtension = 0x80;
constexpr uint8_t kRapid = 0x40;

uint8_t* put16(uint8_t* out, uint32_t value) noexcept {
  out[0] = static_cast<uint8_t>(value >> 8);
  out[1] = static_cast<uint8_t>(value);
  return out + 2;
}

}  // namespace

bool DlPduWriter::add_timing_advance(uint8_t tag, uint8_t t_a) noexcept {
  GSTACK_ASSERT(!has_sdu_ && tag < 4 && t_a < 64);
  if (tb_.size() - used_ < kTimingAdvanceCeBytes) {
    return false;
  }
  tb_[used_] = kDlLcidTimingAdvance;
  tb_[used_ + 1] = static_cast<uint8_t>(tag << 6 | t_a);
  used_ += kTimingAdvanceCeBytes;
  return true;
}

bool DlPduWriter::add_contention_resolution(std::span<const uint8_t, 6> ccch_sdu) noexcept {
  GSTACK_ASSERT(!has_sdu_);
  if (tb_.size() - used_ < kContentionResolutionCeBytes) {
    return false;
  }
  tb_[used_] = kDlLcidContentionResolution;
  std::copy(ccch_sdu.begin(), ccch_sdu.end(), &tb_[used_ + 1]);
  used_ += kContentionResolutionCeBytes;
  return true;
}

// The size of the subheader depends on that of the SDU, which RLC tells only afterwards: room for
// three octets, unless the rest cannot hold an SDU that needs them.
std::span<uint8_t> DlPduWriter::sdu_space() const noexcept {
  const std::span<uint8_t> rest = tb_.subspan(used_);
  const size_t reserve = rest.size() > sdu_with_subheader(kMaxShortSdu) ? 3 : 2;
  return rest.size() > reserve ? rest.subspan(reserve) : std::span<uint8_t>{};
}

void DlPduWriter::commit_sdu(Lcid lcid, size_t sdu_bytes) noexcept {
  const std::span<uint8_t> space = sdu_space();
  GSTACK_ASSERT(lcid <= kMaxChannelLcid && sdu_bytes <= space.size() && sdu_bytes <= 0xFFFF);
  if (sdu_bytes == 0) {
    return;
  }
  uint8_t* const header = &tb_[used_];
  // 6.2.1: F is 0 for every SDU below 256 octets, not only where the length needs it.
  if (sdu_bytes <= kMaxShortSdu) {
    header[0] = lcid;
    header[1] = static_cast<uint8_t>(sdu_bytes);
    if (space.data() != header + 2) {
      std::copy_n(space.data(), sdu_bytes, header + 2);
    }
  } else {
    header[0] = static_cast<uint8_t>(kFormat | lcid);
    put16(header + 1, static_cast<uint32_t>(sdu_bytes));
  }
  used_ += sdu_with_subheader(sdu_bytes);
  has_sdu_ = true;
}

bool DlPduWriter::add_sdu(Lcid lcid, std::span<const uint8_t> sdu) noexcept {
  const std::span<uint8_t> space = sdu_space();
  if (sdu.size() > space.size()) {
    return false;
  }
  std::copy(sdu.begin(), sdu.end(), space.begin());
  commit_sdu(lcid, sdu.size());
  return true;
}

void DlPduWriter::finish() noexcept {
  if (used_ < tb_.size()) {
    tb_[used_] = kLcidPadding;
    // The block may hold data of another UE.
    std::fill(tb_.begin() + static_cast<ptrdiff_t>(used_) + 1, tb_.end(), uint8_t{0});
  }
}

bool write_rar_pdu(std::span<uint8_t> tb, std::optional<uint8_t> backoff_index,
                   std::span<const RandomAccessResponse> responses) noexcept {
  GSTACK_ASSERT(backoff_index || !responses.empty());
  if ((backoff_index ? kBackoffBytes : 0) + responses.size() * kRarBytes > tb.size()) {
    return false;
  }
  uint8_t* out = tb.data();
  if (backoff_index) {
    GSTACK_ASSERT(*backoff_index < 16);
    *out++ = static_cast<uint8_t>((responses.empty() ? 0 : kExtension) | *backoff_index);
  }
  for (size_t i = 0; i < responses.size(); ++i) {
    const RandomAccessResponse& rar = responses[i];
    const RarUlGrant& grant = rar.grant;
    GSTACK_ASSERT(rar.preamble < 64 && rar.t_a < 4096 && grant.freq_alloc < 1U << 14 &&
                  grant.time_alloc < 16 && grant.mcs < 16 && grant.tpc < 8);
    const uint32_t grant_bits = uint32_t{grant.freq_hopping} << 26 |
                                uint32_t{grant.freq_alloc} << 12 | uint32_t{grant.time_alloc} << 8 |
                                uint32_t{grant.mcs} << 4 | uint32_t{grant.tpc} << 1 |
                                uint32_t{grant.csi_request};
    *out++ =
        static_cast<uint8_t>((i + 1 < responses.size() ? kExtension : 0) | kRapid | rar.preamble);
    // R(1), timing advance command(12), UL grant(27), temporary C-RNTI(16); figure 6.2.3-1
    out = put16(out, uint32_t{rar.t_a} << 3 | grant_bits >> 24);
    out = put16(out, grant_bits >> 8);
    *out++ = static_cast<uint8_t>(grant_bits);
    out = put16(out, rar.tc_rnti);
  }
  std::fill(out, tb.data() + tb.size(), uint8_t{0});
  return true;
}

}  // namespace gstack::ran
