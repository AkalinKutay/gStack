#pragma once

#include "core/security/api.h"
#include "core/security/tuak/keccak.h"

namespace gstack::core::security {

// The TUAK functions for one RAND, TS 35.231 V17.0.0 clause 6. K has 16 or 32 octets, TOPc 32. The
// size of an output selects its length: MAC 8, 16 or 32 octets, RES 4, 8, 16 or 32, CK and IK 16 or
// 32. 3GPP systems use a MAC of 8 octets, RES of at most 16, CK and IK of 16 (clause 7.2).
class Tuak {
 public:
  Tuak(BytesView k, BytesView topc, uint8_t iterations, const Rand& rand) noexcept;

  void f1(Sqn sqn, AmfField amf, std::span<uint8_t> mac_a) const noexcept;
  void f1_star(Sqn sqn, AmfField amf, std::span<uint8_t> mac_s) const noexcept;
  void f2345(std::span<uint8_t> res, std::span<uint8_t> ck, std::span<uint8_t> ik,
             std::span<uint8_t, 6> ak) const noexcept;
  void f5_star(std::span<uint8_t, 6> ak) const noexcept;

 private:
  // IN or OUT of the permutation, zeroed when it dies. The octets of a field lie in it from the
  // last to the first.
  class State {
   public:
    State() noexcept = default;
    State(const State&) noexcept = default;
    State& operator=(const State&) = delete;
    ~State() { crypto::secure_zero(lanes_.data(), sizeof(lanes_)); }

    void put(size_t offset, BytesView field) noexcept;
    void get(size_t offset, std::span<uint8_t> field) const noexcept;
    void permute(uint8_t iterations) noexcept;

   private:
    KeccakState lanes_{};
  };

  void mac(uint8_t function, Sqn sqn, AmfField amf, std::span<uint8_t> out) const noexcept;

  State in_;          // what the functions have in common
  uint8_t instance_;  // INSTANCE[7]: K has 256 bits
  uint8_t iterations_;
};

}  // namespace gstack::core::security
