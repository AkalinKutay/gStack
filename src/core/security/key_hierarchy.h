#pragma once

#include "core/security/api.h"

namespace gstack::core::security {

// The part of the key tree below K_AMF; api.h has the part above it.
Key128 derive_nas_ciphering_key(const Key256& kamf, CipherAlg algorithm);
Key128 derive_nas_integrity_key(const Key256& kamf, IntegrityAlg algorithm);
Key256 derive_kgnb(const Key256& kamf, uint32_t ul_nas_count);

}  // namespace gstack::core::security
