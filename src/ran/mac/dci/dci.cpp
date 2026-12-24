#include "ran/mac/dci/dci.h"

#include <cstddef>

#include "common/types.h"
#include "ran/mac/dci/field_widths.h"

namespace gstack::ran {
namespace {

namespace fw = field_widths;

constexpr uint32_t kUl = 0, kDl = 1;  // identifier for DCI formats
constexpr uint32_t kNoSrs = 0;        // SRS request, Table 7.3.1.1.2-24
constexpr uint32_t kWithUlSch = 1;    // UL-SCH indicator

// The longest format has fewer than 64 bits, so a DCI is one integer, its first bit on top.
class Writer {
 public:
  void put(uint32_t value, uint8_t width) noexcept {
    fits_ = fits_ && value >> width == 0;
    word_ = word_ << width | value;
    n_bits_ = static_cast<uint16_t>(n_bits_ + width);
  }
  void put(const FreqField& field, RbRange rb) noexcept {
    const std::optional<uint32_t> riv = to_riv(field, rb);
    fits_ = fits_ && riv.has_value();
    put(riv.value_or(0), field.bits);
  }
  // Pads with zeros.
  MaybeDci finish(uint16_t payload_bits) const noexcept {
    if (!fits_) {
      return std::nullopt;
    }
    GSTACK_ASSERT(n_bits_ > 0 && n_bits_ <= payload_bits && payload_bits <= 64);
    const uint64_t word = word_ << (64 - n_bits_);
    DciPayload payload{.n_bits = payload_bits, .bits = {}};
    for (size_t i = 0; i < sizeof(word); ++i) {
      payload.bits[i] = static_cast<uint8_t>(word >> (56 - 8 * i));
    }
    return payload;
  }

 private:
  uint64_t word_ = 0;
  uint16_t n_bits_ = 0;
  bool fits_ = true;
};

class Reader {
 public:
  Reader(const DciPayload& payload, uint16_t expected_bits) noexcept
      : valid_(payload.n_bits == expected_bits) {
    for (size_t i = 0; i < sizeof(word_); ++i) {
      word_ = word_ << 8 | payload.bits[i];
    }
  }
  uint32_t get(uint8_t width) noexcept {
    if (width == 0) {
      return 0;
    }
    const auto value = static_cast<uint32_t>(word_ >> (64 - width));
    word_ <<= width;
    return value;
  }
  uint8_t get_u8(uint8_t width) noexcept { return static_cast<uint8_t>(get(width)); }
  bool get_flag() noexcept { return get(1) != 0; }
  RbRange get(const FreqField& field) noexcept {
    const std::optional<RbRange> rb = from_riv(field, get(field.bits));
    valid_ = valid_ && rb.has_value();
    return rb.value_or(RbRange{});
  }
  void expect(uint32_t value, uint8_t width) noexcept { valid_ = get(width) == value && valid_; }
  bool valid() const noexcept { return valid_; }

 private:
  uint64_t word_ = 0;
  bool valid_;
};

template <class Dci>
std::optional<Dci> checked(const Reader& reader, const Dci& dci) noexcept {
  return reader.valid() ? std::optional<Dci>(dci) : std::nullopt;
}

constexpr uint32_t all_ones(uint8_t width) noexcept { return (1U << width) - 1; }

void put(Writer& w, const FreqField& field, const PdschAlloc& pdsch) noexcept {
  w.put(field, pdsch.rb);
  w.put(pdsch.time_alloc, fw::kFallbackTimeAlloc);
  w.put(pdsch.vrb_interleaved, fw::kVrbMapping);
  w.put(pdsch.mcs, fw::kMcs);
}

PdschAlloc get_pdsch(Reader& r, const FreqField& field) noexcept {
  PdschAlloc pdsch{};
  pdsch.rb = r.get(field);
  pdsch.time_alloc = r.get_u8(fw::kFallbackTimeAlloc);
  pdsch.vrb_interleaved = r.get_flag();
  pdsch.mcs = r.get_u8(fw::kMcs);
  return pdsch;
}

}  // namespace

// === 7.3.1.1.1 Format 0_0 ====================================================================

MaybeDci pack_0_0(const FallbackDci& sizes, const Dci00& dci) noexcept {
  Writer w;
  w.put(kUl, fw::kIdentifier);
  w.put(sizes.ul, dci.rb);
  w.put(dci.time_alloc, fw::kFallbackTimeAlloc);
  w.put(0, fw::kHoppingFlag);
  w.put(dci.mcs, fw::kMcs);
  w.put(dci.ndi, fw::kNdi);
  w.put(dci.rv, fw::kRv);
  w.put(dci.harq_id, fw::kHarqId);
  w.put(dci.tpc, fw::kTpc);
  return w.finish(sizes.payload_bits);
}

std::optional<Dci00> unpack_0_0(const FallbackDci& sizes, const DciPayload& payload) noexcept {
  Reader r(payload, sizes.payload_bits);
  Dci00 dci{};
  r.expect(kUl, fw::kIdentifier);
  dci.rb = r.get(sizes.ul);
  dci.time_alloc = r.get_u8(fw::kFallbackTimeAlloc);
  r.expect(0, fw::kHoppingFlag);
  dci.mcs = r.get_u8(fw::kMcs);
  dci.ndi = r.get_flag();
  dci.rv = r.get_u8(fw::kRv);
  dci.harq_id = r.get_u8(fw::kHarqId);
  dci.tpc = r.get_u8(fw::kTpc);
  return checked(r, dci);
}

// === 7.3.1.1.2 Format 0_1 ====================================================================

MaybeDci pack_0_1(const Dci01Layout& layout, const Dci01& dci) noexcept {
  Writer w;
  w.put(kUl, fw::kIdentifier);
  w.put(layout.freq, dci.rb);
  w.put(dci.time_alloc, layout.time_alloc_bits);
  w.put(dci.mcs, fw::kMcs);
  w.put(dci.ndi, fw::kNdi);
  w.put(dci.rv, fw::kRv);
  w.put(dci.harq_id, fw::kHarqId);
  w.put(dci.dai, fw::kDai);
  w.put(dci.tpc, fw::kTpc);
  w.put(dci.antenna_ports, layout.antenna_ports_bits);
  w.put(kNoSrs, fw::kSrsRequest);
  w.put(dci.n_scid, fw::kDmrsInit);
  w.put(kWithUlSch, fw::kUlSchIndicator);
  return w.finish(layout.payload_bits);
}

std::optional<Dci01> unpack_0_1(const Dci01Layout& layout, const DciPayload& payload) noexcept {
  Reader r(payload, layout.payload_bits);
  Dci01 dci{};
  r.expect(kUl, fw::kIdentifier);
  dci.rb = r.get(layout.freq);
  dci.time_alloc = r.get_u8(layout.time_alloc_bits);
  dci.mcs = r.get_u8(fw::kMcs);
  dci.ndi = r.get_flag();
  dci.rv = r.get_u8(fw::kRv);
  dci.harq_id = r.get_u8(fw::kHarqId);
  dci.dai = r.get_u8(fw::kDai);
  dci.tpc = r.get_u8(fw::kTpc);
  dci.antenna_ports = r.get_u8(layout.antenna_ports_bits);
  r.expect(kNoSrs, fw::kSrsRequest);
  dci.n_scid = r.get_u8(fw::kDmrsInit);
  r.expect(kWithUlSch, fw::kUlSchIndicator);
  return checked(r, dci);
}

// === 7.3.1.2.1 Format 1_0 ====================================================================

MaybeDci pack_1_0(const FallbackDci& sizes, const Dci10& dci) noexcept {
  Writer w;
  w.put(kDl, fw::kIdentifier);
  put(w, sizes.dl, dci.pdsch);
  w.put(dci.ndi, fw::kNdi);
  w.put(dci.rv, fw::kRv);
  w.put(dci.harq_id, fw::kHarqId);
  w.put(dci.dai, fw::kDai);
  w.put(dci.tpc, fw::kTpc);
  w.put(dci.pucch_resource, fw::kPucchResource);
  w.put(dci.harq_timing, fw::kFallbackHarqTiming);
  return w.finish(sizes.payload_bits);
}

std::optional<Dci10> unpack_1_0(const FallbackDci& sizes, const DciPayload& payload) noexcept {
  Reader r(payload, sizes.payload_bits);
  Dci10 dci{};
  r.expect(kDl, fw::kIdentifier);
  dci.pdsch = get_pdsch(r, sizes.dl);
  dci.ndi = r.get_flag();
  dci.rv = r.get_u8(fw::kRv);
  dci.harq_id = r.get_u8(fw::kHarqId);
  dci.dai = r.get_u8(fw::kDai);
  dci.tpc = r.get_u8(fw::kTpc);
  dci.pucch_resource = r.get_u8(fw::kPucchResource);
  dci.harq_timing = r.get_u8(fw::kFallbackHarqTiming);
  return checked(r, dci);
}

MaybeDci pack_1_0_si(const FallbackDci& sizes, const Dci10Si& dci) noexcept {
  Writer w;
  put(w, sizes.dl, dci.pdsch);
  w.put(dci.rv, fw::kRv);
  w.put(dci.other_si, fw::kSystemInfoIndicator);
  w.put(0, fw::kReservedSi);
  return w.finish(sizes.payload_bits);
}

std::optional<Dci10Si> unpack_1_0_si(const FallbackDci& sizes, const DciPayload& payload) noexcept {
  Reader r(payload, sizes.payload_bits);
  Dci10Si dci{};
  dci.pdsch = get_pdsch(r, sizes.dl);
  dci.rv = r.get_u8(fw::kRv);
  dci.other_si = r.get_flag();
  return checked(r, dci);
}

MaybeDci pack_1_0_ra(const FallbackDci& sizes, const Dci10Ra& dci) noexcept {
  Writer w;
  put(w, sizes.dl, dci.pdsch);
  w.put(dci.tb_scaling, fw::kTbScaling);
  w.put(0, fw::kReservedRa);
  return w.finish(sizes.payload_bits);
}

std::optional<Dci10Ra> unpack_1_0_ra(const FallbackDci& sizes, const DciPayload& payload) noexcept {
  Reader r(payload, sizes.payload_bits);
  Dci10Ra dci{};
  dci.pdsch = get_pdsch(r, sizes.dl);
  dci.tb_scaling = r.get_u8(fw::kTbScaling);
  return checked(r, dci);
}

// The short messages indicator of Table 7.3.1.2.1-1 is one bit for each of the two contents.
MaybeDci pack_1_0_paging(const FallbackDci& sizes, const Dci10Paging& dci) noexcept {
  if (!dci.has_short_message && !dci.has_scheduling) {
    return std::nullopt;
  }
  Writer w;
  w.put(dci.has_short_message, 1);
  w.put(dci.has_scheduling, 1);
  w.put(dci.has_short_message ? dci.short_message : 0U, fw::kShortMessage);
  if (dci.has_scheduling) {
    put(w, sizes.dl, dci.pdsch);
    w.put(dci.tb_scaling, fw::kTbScaling);
    w.put(0, fw::kReservedPaging);
  }
  return w.finish(sizes.payload_bits);
}

std::optional<Dci10Paging> unpack_1_0_paging(const FallbackDci& sizes,
                                             const DciPayload& payload) noexcept {
  Reader r(payload, sizes.payload_bits);
  Dci10Paging dci{};
  dci.has_short_message = r.get_flag();
  dci.has_scheduling = r.get_flag();
  if (!dci.has_short_message && !dci.has_scheduling) {
    return std::nullopt;
  }
  const uint8_t short_message = r.get_u8(fw::kShortMessage);
  if (dci.has_short_message) {
    dci.short_message = short_message;
  }
  if (dci.has_scheduling) {
    dci.pdsch = get_pdsch(r, sizes.dl);
    dci.tb_scaling = r.get_u8(fw::kTbScaling);
  }
  return checked(r, dci);
}

MaybeDci pack_pdcch_order(const FallbackDci& sizes, const PdcchOrder& order) noexcept {
  Writer w;
  w.put(kDl, fw::kIdentifier);
  w.put(all_ones(sizes.dl.bits), sizes.dl.bits);
  w.put(order.preamble_index, fw::kPreambleIndex);
  w.put(0, fw::kUlSulIndicator);
  w.put(order.ssb_index, fw::kSsbIndex);
  w.put(order.prach_mask_index, fw::kPrachMaskIndex);
  w.put(0, fw::kReservedOrder);
  return w.finish(sizes.payload_bits);
}

std::optional<PdcchOrder> unpack_pdcch_order(const FallbackDci& sizes,
                                             const DciPayload& payload) noexcept {
  Reader r(payload, sizes.payload_bits);
  PdcchOrder order{};
  r.expect(kDl, fw::kIdentifier);
  r.expect(all_ones(sizes.dl.bits), sizes.dl.bits);
  order.preamble_index = r.get_u8(fw::kPreambleIndex);
  r.get(fw::kUlSulIndicator);
  order.ssb_index = r.get_u8(fw::kSsbIndex);
  order.prach_mask_index = r.get_u8(fw::kPrachMaskIndex);
  return checked(r, order);
}

// === 7.3.1.2.2 Format 1_1 ====================================================================

MaybeDci pack_1_1(const Dci11Layout& layout, const Dci11& dci) noexcept {
  Writer w;
  w.put(kDl, fw::kIdentifier);
  w.put(layout.freq, dci.rb);
  w.put(dci.time_alloc, layout.time_alloc_bits);
  w.put(dci.mcs, fw::kMcs);
  w.put(dci.ndi, fw::kNdi);
  w.put(dci.rv, fw::kRv);
  w.put(dci.harq_id, fw::kHarqId);
  w.put(dci.dai, fw::kDai);
  w.put(dci.tpc, fw::kTpc);
  w.put(dci.pucch_resource, fw::kPucchResource);
  w.put(dci.harq_timing, layout.harq_timing_bits);
  w.put(dci.antenna_ports, layout.antenna_ports_bits);
  w.put(kNoSrs, fw::kSrsRequest);
  w.put(dci.n_scid, fw::kDmrsInit);
  return w.finish(layout.payload_bits);
}

std::optional<Dci11> unpack_1_1(const Dci11Layout& layout, const DciPayload& payload) noexcept {
  Reader r(payload, layout.payload_bits);
  Dci11 dci{};
  r.expect(kDl, fw::kIdentifier);
  dci.rb = r.get(layout.freq);
  dci.time_alloc = r.get_u8(layout.time_alloc_bits);
  dci.mcs = r.get_u8(fw::kMcs);
  dci.ndi = r.get_flag();
  dci.rv = r.get_u8(fw::kRv);
  dci.harq_id = r.get_u8(fw::kHarqId);
  dci.dai = r.get_u8(fw::kDai);
  dci.tpc = r.get_u8(fw::kTpc);
  dci.pucch_resource = r.get_u8(fw::kPucchResource);
  dci.harq_timing = r.get_u8(layout.harq_timing_bits);
  dci.antenna_ports = r.get_u8(layout.antenna_ports_bits);
  r.expect(kNoSrs, fw::kSrsRequest);
  dci.n_scid = r.get_u8(fw::kDmrsInit);
  return checked(r, dci);
}

}  // namespace gstack::ran
