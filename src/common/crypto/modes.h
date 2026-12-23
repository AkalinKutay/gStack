#pragma once

// 128-NEA/NIA on top of the kernels. Internal to crypto/ and its tests. Lengths are in bits as in
// the standards; the public classes only pass whole octets.

#include <cstdint>

#include "common/crypto/integrity.h"
#include "common/crypto/kernels.h"
#include "common/crypto/secret.h"
#include "common/rt/rt_path.h"

namespace gstack::crypto::detail {

// COUNT || BEARER || DIRECTION || 0^26: TS 33.401 V17.7.0 B.1.3 and B.2.3.
GSTACK_RT uint64_t pack_count(uint32_t count, uint8_t bearer, uint8_t dir) noexcept;

CmacKey make_cmac_key(const AesKernels& kernels, const Key128& key) noexcept;

// The CMAC message is prefix || message (NIST SP 800-38B, 6.2).
GSTACK_RT CbcMacJob make_cmac_job(const CmacKey& key, uint64_t prefix, const uint8_t* message,
                                  uint64_t bits) noexcept;

// UEA2 (f8) and UIA2 (f9): ETSI/SAGE, Specification of the 3GPP Confidentiality and Integrity
// Algorithms UEA2 & UIA2, Document 1, v2.1, clauses 3 and 4.
GSTACK_RT void uea2_xor(const Snow3gKernels& kernels, const Key128& key, uint32_t count,
                        uint8_t bearer, uint8_t dir, uint8_t* data, size_t size) noexcept;
GSTACK_RT uint32_t uia2(const Snow3gKernels& kernels, const Key128& key, uint32_t count,
                        uint32_t fresh, uint8_t dir, const uint8_t* message,
                        uint64_t bits) noexcept;

}  // namespace gstack::crypto::detail
