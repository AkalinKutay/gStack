#pragma once

// SNOW 3G state machine, shared by the kernel files. `Fsm` supplies the S-boxes and comes from an
// anonymous namespace, so every instantiation stays inside its own kernel file and its flags.

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "common/crypto/gf256.h"
#include "common/crypto/secret.h"

namespace gstack::crypto::detail {

// ETSI/SAGE, Specification of the 3GPP Confidentiality and Integrity Algorithms UEA2 & UIA2,
// Document 2: SNOW 3G Specification, v1.1.
template <class SBoxes>
class Snow3g {
 public:
  // 4.1. key: K3 || K2 || K1 || K0 (Document 1, 3.4 and 4.4); iv: IV0..IV3.
  Snow3g(const uint8_t* key, const uint32_t* iv) noexcept {
    const uint32_t k3 = load_be32(key);
    const uint32_t k2 = load_be32(key + 4);
    const uint32_t k1 = load_be32(key + 8);
    const uint32_t k0 = load_be32(key + 12);
    s_[0] = ~k0;
    s_[1] = ~k1;
    s_[2] = ~k2;
    s_[3] = ~k3;
    s_[4] = k0;
    s_[5] = k1;
    s_[6] = k2;
    s_[7] = k3;
    s_[8] = ~k0;
    s_[9] = ~k1 ^ iv[3];
    s_[10] = ~k2 ^ iv[2];
    s_[11] = ~k3;
    s_[12] = k0 ^ iv[1];
    s_[13] = k1;
    s_[14] = k2;
    s_[15] = k3 ^ iv[0];
    Fsm fsm;
    for (int round = 0; round < 2; ++round) {
      for (size_t i = 0; i < kBatch; ++i) {
        const uint32_t f = fsm.clock(s_ + i);
        s_[i + 16] = lfsr_feedback(s_ + i) ^ f;
      }
      rewind(kBatch);
    }
    // 4.2: the first FSM output is discarded.
    fsm.clock(s_);
    s_[16] = lfsr_feedback(s_);
    rewind(1);
    fsm_ = fsm;
  }
  Snow3g(const Snow3g&) = delete;
  Snow3g& operator=(const Snow3g&) = delete;
  ~Snow3g() { secure_zero(this, sizeof(*this)); }

  // Ends the keystream: a size that is not a multiple of 4 drops the rest of its last word.
  void xor_keystream(uint8_t* data, size_t size) noexcept {
    // A local copy stays in registers; members would be reloaded after every byte store.
    Fsm fsm = fsm_;
    for (; size >= kBatch * 4; data += kBatch * 4, size -= kBatch * 4) {
      for (size_t i = 0; i < kBatch; ++i) {
        store_be32(data + 4 * i, load_be32(data + 4 * i) ^ next_word(fsm, i));
      }
      rewind(kBatch);
    }
    size_t i = 0;
    for (; size >= 4; ++i, data += 4, size -= 4) {
      store_be32(data, load_be32(data) ^ next_word(fsm, i));
    }
    if (size > 0) {
      const uint32_t z = next_word(fsm, i);
      for (size_t byte = 0; byte < size; ++byte) {
        data[byte] = static_cast<uint8_t>(data[byte] ^ (z >> (24 - 8 * byte)));
      }
    }
  }

 private:
  static constexpr size_t kBatch = 16;

  static uint32_t load_be32(const uint8_t* p) noexcept {
    uint32_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return __builtin_bswap32(v);
  }
  static void store_be32(uint8_t* p, uint32_t v) noexcept {
    v = __builtin_bswap32(v);
    std::memcpy(p, &v, sizeof(v));
  }

  // 3.4.4 and 3.4.5, without the FSM input of the initialisation mode.
  static uint32_t lfsr_feedback(const uint32_t* s) noexcept {
    return (s[0] << 8) ^ kMulAlpha.v[s[0] >> 24] ^ s[2] ^ (s[11] >> 8) ^ kDivAlpha.v[s[11] & 0xff];
  }

  struct Fsm {
    uint32_t r1 = 0;
    uint32_t r2 = 0;
    uint32_t r3 = 0;

    // 3.4.6
    uint32_t clock(const uint32_t* s) noexcept {
      const uint32_t f = (s[15] + r1) ^ r2;
      const uint32_t r = r2 + (r3 ^ s[5]);
      r3 = SBoxes::s2(r2);
      r2 = SBoxes::s1(r1);
      r1 = r;
      return f;
    }
  };

  uint32_t next_word(Fsm& fsm, size_t i) noexcept {
    const uint32_t z = fsm.clock(s_ + i) ^ s_[i];
    s_[i + 16] = lfsr_feedback(s_ + i);
    return z;
  }

  // The LFSR runs through a linear buffer instead of shifting 16 words per clock.
  void rewind(size_t clocks) noexcept { std::memmove(s_, s_ + clocks, 16 * sizeof(uint32_t)); }

  uint32_t s_[16 + kBatch] = {};
  Fsm fsm_;
};

}  // namespace gstack::crypto::detail
