#pragma once

#include <cstdint>
#include <span>

namespace gstack::crypto::test {

// Octet strings are hexadecimal and hold ceil(bits / 8) octets.
struct CipherVector {
  const char* key;
  uint32_t count;
  uint8_t bearer;
  uint8_t dir;
  uint32_t bits;
  const char* plaintext;
  const char* ciphertext;
};
struct MacVector {
  const char* key;
  uint32_t count;
  uint8_t bearer;
  uint8_t dir;
  uint32_t bits;
  const char* message;
  uint32_t mac;
};
struct Uia2Vector {
  const char* key;
  uint32_t count;
  uint32_t fresh;
  uint8_t dir;
  uint32_t bits;
  const char* message;
  uint32_t mac;
};

// 128-NEA1. ETSI/SAGE, Specification of the 3GPP Confidentiality and Integrity Algorithms UEA2 &
// UIA2, Document 3: Implementors' Test Data, v1.1 (25-10-2012), 4.3-4.7. It is the content of
// TS 35.217 V17.0.0 (its clause 4) and applies to 128-NEA1 by TS 33.501 V17.16.0 D.4.2.
// https://www.gsma.com/security/wp-content/uploads/2019/05/Doc3-UEA2-UIA2-Spec-Implementors-Test-Data.pdf
// Set 5 prints plaintext word 19 without its leading zero; keystream XOR ciphertext gives 060876A0.
std::span<const CipherVector> uea2_vectors() noexcept;

// UIA2 with free FRESH values. Same document, 5.3-5.8.
std::span<const Uia2Vector> uia2_vectors() noexcept;

// 128-NEA2, 128-NIA1 and 128-NIA2. TS 33.401 V17.7.0 C.1, C.4 and C.2; they apply to 5G by
// TS 33.501 V17.16.0 D.4.4, D.4.3 and D.4.5.
// https://www.etsi.org/deliver/etsi_ts/133400_133499/133401/17.07.00_60/
std::span<const CipherVector> eea2_vectors() noexcept;
std::span<const MacVector> eia1_vectors() noexcept;
std::span<const MacVector> eia2_vectors() noexcept;

}  // namespace gstack::crypto::test
