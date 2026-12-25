#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "tests/phy/backend/bench.h"
#include "tests/phy/backend/signal.h"
#include "tests/vectors/io/vector_file.h"

namespace gstack::phy::backend {

// The bits of a field, one per byte; packed: as in a TB.
std::vector<uint8_t> packed_field(const vectors::Case& c, const char* name);

// A fixed reference channel of docs/phy.md 8.4 from l1/uplink.vec: one TB in all four redundancy
// versions and in the UL slots 8, 9, 18 and 19 of a frame. Its resource blocks are contiguous.
class ReferenceChannel {
 public:
  explicit ReferenceChannel(const char* name);
  ReferenceChannel(const ReferenceChannel&) = delete;  // case_ points into file_
  ReferenceChannel& operator=(const ReferenceChannel&) = delete;

  // A cell of its bandwidth, at a frequency where the phase compensation matters.
  ConfigRequest cell(uint8_t n_rx = 1) const;
  PuschPdu pdu(uint8_t rv, bool new_data) const;
  const std::vector<uint8_t>& tb() const noexcept { return tb_; }

  // Bits as they are modulated, one per byte.
  std::vector<uint8_t> bits(uint8_t rv) const;
  // Version 0 of the TB with a wrong CRC of its own; those of the code blocks hold.
  std::vector<uint8_t> bits_with_wrong_crc() const;
  size_t n_code_blocks() const noexcept { return n_code_blocks_; }
  // Where code block r lies in bits(), TS 38.212 V17.13.0 5.4.2.1.
  struct Range {
    size_t begin, end;
  };
  Range code_block(size_t r) const;

  // The signal in a slot; without bits the data elements are empty and only the DM-RS is sent.
  Grid grid(int64_t slot, std::span<const uint8_t> bits) const;

 private:
  vectors::VectorFile file_;
  const vectors::Case& case_;
  std::vector<uint8_t> tb_;
  size_t qm_, n_code_blocks_;
  size_t first_rb_, n_rb_;
  uint32_t dmrs_symbols_;
};

}  // namespace gstack::phy::backend
