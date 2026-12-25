#include "tests/phy/backend/uplink_signals.h"

#include <algorithm>
#include <stdexcept>

#include "tests/phy/backend/messages_from_vectors.h"

namespace gstack::phy::backend {

std::vector<uint8_t> packed_field(const vectors::Case& c, const char* name) {
  const std::span<const uint8_t> bytes = c[name].packed_bits();
  return {bytes.begin(), bytes.end()};
}

ReferenceChannel::ReferenceChannel(const char* name)
    : file_(vectors::VectorFile::open("l1/uplink.vec")),
      case_(file_["harq/" + std::string(name)]),
      tb_(packed_field(case_, "tb")),
      qm_(static_cast<size_t>(case_["qam_order"].integer())),
      n_code_blocks_(static_cast<size_t>(case_["code_blocks"].integer())),
      first_rb_(case_["prb"].array<uint16_t>()[0]),
      n_rb_(case_["prb"].size()),
      dmrs_symbols_(static_cast<uint32_t>(case_["dmrs_symbol_mask"].integer())) {}

ConfigRequest ReferenceChannel::cell(uint8_t n_rx) const {
  return make_cell({.n_rb = static_cast<uint16_t>(case_["carrier_n_rb"].integer()),
                    .n_rx = n_rx,
                    .center_arfcn = kTurningCenter});
}

PuschPdu ReferenceChannel::pdu(uint8_t rv, bool new_data) const {
  PuschPdu pdu = pusch_of(case_);
  pdu.rv = rv;
  pdu.new_data = new_data;
  return pdu;
}

std::vector<uint8_t> ReferenceChannel::bits(uint8_t rv) const {
  const std::vector<uint8_t> all = case_["scrambled"].unpack_bits();
  const auto length = static_cast<ptrdiff_t>(all.size() / 4);
  return {all.begin() + rv * length, all.begin() + (rv + 1) * length};
}

std::vector<uint8_t> ReferenceChannel::bits_with_wrong_crc() const {
  return case_["scrambled_wrong_crc"].unpack_bits();
}

ReferenceChannel::Range ReferenceChannel::code_block(size_t r) const {
  const size_t symbols = case_["scrambled"].shape()[1] / qm_;
  const size_t least = symbols / n_code_blocks_;
  const size_t longer = symbols % n_code_blocks_;  // the last ones have a symbol more
  const size_t short_ones = n_code_blocks_ - longer;
  const size_t begin = r * least + (r > short_ones ? r - short_ones : 0);
  return {begin * qm_, (begin + least + (r >= short_ones ? 1 : 0)) * qm_};
}

Grid ReferenceChannel::grid(int64_t slot, std::span<const uint8_t> bits) const {
  const std::span<const uint8_t> slots = case_["slots"].array<uint8_t>();
  const auto found = std::ranges::find(slots, slot % kSlotsPerFrame);
  if (found == slots.end()) {
    throw std::invalid_argument("no DM-RS for this slot");
  }
  const size_t n_pilots = case_["dmrs"].shape()[1];
  const std::span<const cf32> pilots = case_["dmrs"].array<cf32>().subspan(
      static_cast<size_t>(found - slots.begin()) * n_pilots, n_pilots);
  const std::vector<cf64> symbols = map_bits(bits, qm_);
  Grid grid(static_cast<size_t>(case_["carrier_n_rb"].integer()));
  size_t next_pilot = 0;
  size_t next_symbol = 0;
  for (size_t l = 0; l < kSymbols; ++l) {
    const bool is_dmrs = (dmrs_symbols_ >> l & 1) != 0;
    for (size_t k = 12 * first_rb_; k < 12 * (first_rb_ + n_rb_); ++k) {
      if (is_dmrs) {
        grid.at(l, k) = k % 2 == 0 ? cf64(pilots[next_pilot++]) : cf64{};
      } else if (!symbols.empty()) {
        grid.at(l, k) = symbols.at(next_symbol++);
      }
    }
  }
  return grid;
}

}  // namespace gstack::phy::backend
