#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <variant>

namespace gstack::ims_client {

using Block = std::array<uint8_t, 16>;
using Sqn = std::array<uint8_t, 6>;
using Mac = std::array<uint8_t, 8>;
using Auts = std::array<uint8_t, 14>;

// MILENAGE (TS 35.206 V17.0.0, clause 4). Written apart from src/core/security on purpose: the
// client has to catch a wrong key derivation there, not repeat it.
class Milenage {
 public:
  struct Response {
    Mac res;      // f2
    Block ck;     // f3
    Block ik;     // f4
    Sqn ak;       // f5
    Sqn ak_star;  // f5*
  };
  struct Codes {
    Mac mac_a;  // f1
    Mac mac_s;  // f1*
  };

  Milenage(const Block& k, const Block& opc) noexcept : k_(k), opc_(opc) {}
  static Block derive_opc(const Block& k, const Block& op);

  Response respond(const Block& rand) const;
  Codes authenticate(const Block& rand, const Sqn& sqn, const std::array<uint8_t, 2>& amf) const;

 private:
  // OUTx = E[rot(TEMP ^ OPc, r) ^ c] ^ OPc; r in bytes and c in its last byte, as in clause 4.1.
  Block output(const Block& temp, unsigned rotation, uint8_t constant) const;

  Block k_;
  Block opc_;
};

// The SIM: checks a challenge and answers it (TS 33.102 V17.0.0, 6.3.3 and Annex C.2).
class Usim {
 public:
  struct Success {
    Mac res;
    Block ck;
    Block ik;
    std::array<uint8_t, 2> amf;
  };
  struct MacFailure {};
  struct SyncFailure {
    Auts auts;
  };
  using Outcome = std::variant<Success, MacFailure, SyncFailure>;

  Usim(const Block& k, const Block& opc, uint64_t sqn) noexcept : milenage_(k, opc) {
    set_sqn(sqn);
  }

  Outcome authenticate(const Block& rand, const Block& autn);

  // Highest accepted SQN. Setting it is how a scenario puts the network's counter out of range.
  uint64_t sqn() const noexcept;
  void set_sqn(uint64_t sqn) noexcept;

 private:
  static constexpr unsigned kIndexBits = 5;                // Annex C.3.2
  static constexpr uint64_t kMaxStep = uint64_t{1} << 28;  // Annex C.3.2, delta

  bool accept(uint64_t sqn) noexcept;

  Milenage milenage_;
  std::array<uint64_t, 1U << kIndexBits> seq_{};
  size_t latest_ = 0;  // index of the highest entry
};

}  // namespace gstack::ims_client
