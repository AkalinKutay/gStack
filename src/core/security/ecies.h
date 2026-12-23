#pragma once

#include "core/types.h"

namespace gstack::core::security {

enum class EciesProfile : uint8_t { a = 1, b = 2 };  // Protection Scheme Id

// Home network side of ECIES, TS 33.501 V17.16.0 C.3.3 and C.3.4. scheme_output: ephemeral public
// key || ciphertext || MAC tag. permission_denied: wrong MAC tag; parse_error: too short or no
// usable public key; internal: the private key is none of the curve.
Result<Bytes> ecies_decrypt(EciesProfile profile, const Key256& private_key,
                            BytesView scheme_output);

}  // namespace gstack::core::security
