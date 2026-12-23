#pragma once

#include "core/nas/wire.h"

namespace gstack::core::nas {

// Unit and value of TS 24.501 V17.18.1 9.11.4.12 and 9.11.4.14, three octets; bit/s. The rate is
// rounded up, so the UE never gets less than was granted.
void encode_bit_rate(Writer&, uint64_t rate) noexcept;
uint64_t decode_bit_rate(Reader&) noexcept;  // saturates

}  // namespace gstack::core::nas
