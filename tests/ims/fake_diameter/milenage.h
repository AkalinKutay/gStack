#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "tests/ims/fake_diameter/bytes.h"

namespace gstack::fake_diameter {

using Block = std::array<uint8_t, 16>;
using Sqn = std::array<uint8_t, 6>;
using AmfField = std::array<uint8_t, 2>;

struct AkaKeys {
  Block k{};
  Block opc{};
};

// OPc = OP xor E_K(OP): TS 35.206 V17.0.0 4.1
Block derive_opc(const Block& k, const Block& op);

struct MilenageOutput {
  std::array<uint8_t, 8> mac_a{};  // f1
  std::array<uint8_t, 8> mac_s{};  // f1*
  std::array<uint8_t, 8> res{};    // f2
  Block ck{};                      // f3
  Block ik{};                      // f4
  std::array<uint8_t, 6> ak{};     // f5
  std::array<uint8_t, 6> ak_s{};   // f5*
};

MilenageOutput milenage(const AkaKeys& keys, const Block& rand, const Sqn& sqn,
                        const AmfField& amf);

struct AkaVector {
  Block rand{};
  Block autn{};  // SQN xor AK || AMF || MAC-A: TS 33.102 6.3.2
  std::array<uint8_t, 8> xres{};
  Block ck{};
  Block ik{};
};

AkaVector make_vector(const AkaKeys& keys, const Block& rand, uint64_t sqn, const AmfField& amf);

// AUTS = SQN_MS xor AK* || MAC-S, with an all-zero AMF: TS 33.102 6.3.3.
// Empty if the length or MAC-S is wrong.
std::optional<uint64_t> sqn_from_auts(const AkaKeys& keys, const Block& rand, ByteView auts);

}  // namespace gstack::fake_diameter
