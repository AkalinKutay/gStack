#pragma once

#include "tests/core/security/support.h"

// OpenSSL as second implementation; the caller writes the inputs down octet by octet.
namespace gstack::core::test {

Bytes hmac_sha256(const Bytes& key, const Bytes& message);
Bytes sha256(const Bytes& message);
Bytes aes128_cmac(const Bytes& key, const Bytes& message);
Bytes aes128_ctr(const Bytes& key, const Bytes& counter_block, const Bytes& data);

// The last n octets: "the n least significant bits" of a KDF output.
inline Bytes last(const Bytes& octets, size_t n) {
  return {octets.end() - static_cast<std::ptrdiff_t>(n), octets.end()};
}

}  // namespace gstack::core::test
