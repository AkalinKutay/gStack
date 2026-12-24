#pragma once

#include "core/types.h"

namespace gstack::core::store {

// Key pairs of the home network for SUCI, TS 33.501 V17.16.0 C.3.4: scheme 1 is profile A (X25519),
// scheme 2 profile B (secp256r1).

Result<Key256> generate_home_key(uint8_t scheme);
// 32 octets for profile A; 33 for profile B, which uses point compression (C.3.4.2).
// invalid_argument: unknown scheme, or not a private key of the curve
Result<Bytes> home_public_key(uint8_t scheme, const Key256& private_key);

}  // namespace gstack::core::store
