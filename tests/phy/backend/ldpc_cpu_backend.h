#pragma once

#include <string_view>

#include "tests/phy/backend/ldpc_checks.h"

namespace gstack::phy::backend {

// CpuLdpcDecoder with the kernels that GSTACK_SIMD allows: scalar, AVX2 or NEON.
LdpcFactory cpu_ldpc_factory();
// Their name: scalar, avx2 or neon.
std::string_view cpu_ldpc_kernels();

}  // namespace gstack::phy::backend
