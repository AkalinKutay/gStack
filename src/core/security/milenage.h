#pragma once

#include "core/security/aes128.h"
#include "core/security/api.h"

namespace gstack::core::security {

// The MILENAGE functions for one RAND, TS 35.206 V17.0.0 clause 4.
class Milenage {
 public:
  Milenage(const Key128& k, const Key128& opc, const Rand& rand);

  void f1(Sqn sqn, AmfField amf, std::span<uint8_t, 8> mac_a);
  void f1_star(Sqn sqn, AmfField amf, std::span<uint8_t, 8> mac_s);
  // RES has 8 octets.
  void f2345(std::span<uint8_t> res, std::span<uint8_t, 16> ck, std::span<uint8_t, 16> ik,
             std::span<uint8_t, 6> ak);
  void f5_star(std::span<uint8_t, 6> ak);

 private:
  Block out1(Sqn sqn, AmfField amf);
  // OUT2 to OUT5: r = 8 * rotation, c has only the bits of its last octet.
  Block out(size_t rotation, uint8_t c);

  Aes128 aes_;
  Block opc_;
  Block temp_;
};

}  // namespace gstack::core::security
