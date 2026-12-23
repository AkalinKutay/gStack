#pragma once

#include <cstdint>
#include <initializer_list>
#include <span>

#include "common/crypto/secret.h"

namespace gstack::crypto {

// Not for real-time threads: OpenSSL allocates memory. Out of memory is fatal, because a caller
// must never go on with a key that was not derived.
Key256 hmac_sha256(std::span<const uint8_t> key, std::span<const uint8_t> message) noexcept;

// Key derivation function of the 3GPP key hierarchy, TS 33.220 V17.4.0 B.2.0:
// HMAC-SHA-256(key, FC || P0 || L0 || P1 || L1 || ...). A parameter has at most 65535 octets.
Key256 kdf(std::span<const uint8_t> key, uint8_t fc,
           std::initializer_list<std::span<const uint8_t>> parameters) noexcept;

// The 128 least significant bits of a KDF output: algorithm keys, TS 33.501 V17.16.0 A.8.
Key128 low_128(const Key256& derived) noexcept;

}  // namespace gstack::crypto
