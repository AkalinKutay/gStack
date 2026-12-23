#pragma once

#include "common/result.h"

namespace gstack::core::security {

// Makes OpenSSL zero every block that it frees. OpenSSL 3.0.2 leaves the private key in one when it
// multiplies a point of P-256, which is the key of the home network in SUCI profile B. For the
// whole process: call it at the start, before anything uses OpenSSL. invalid_state: too late,
// OpenSSL has memory already.
Result<void> zero_openssl_memory();

}  // namespace gstack::core::security
