#pragma once

#include <cstdint>

namespace gstack::phy {

// The CRC at the end of a decoded code block, TS 38.212 V17.13.0 5.2.2, 6.2.1. More than one code
// block: Crc24B. A single one ends in the CRC of the TB, Crc24A or Crc16.
enum class CbCrc : uint8_t { Crc24B, Crc24A, Crc16 };

}  // namespace gstack::phy
