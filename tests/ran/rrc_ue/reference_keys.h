#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

// The keys of the UE side, worked out with OpenSSL alone from the text of the specifications:
// nothing here is shared with src/common/crypto or src/ran/rrc/ue.
namespace gstack::ran::rrc::test {

using KeyOctets = std::array<uint8_t, 32>;
using HalfKey = std::array<uint8_t, 16>;

// KDF of TS 33.220 V17.4.0 B.2.0. s: FC || P0 || L0 || P1 || L1 ...
KeyOctets kdf(std::span<const uint8_t> key, const std::vector<uint8_t>& s);

struct AsKeys {
  HalfKey rrc_enc, rrc_int, up_enc, up_int;
};
// TS 33.501 V17.16.0 A.8; nea and nia: algorithm identities
AsKeys as_keys(const KeyOctets& k_gnb, uint8_t nea, uint8_t nia);
// K_NG-RAN*, A.11
KeyOctets horizontal_key(const KeyOctets& k_gnb, uint16_t pci, uint32_t ssb_arfcn);

// 128-NIA2 (TS 33.401 V17.7.0 B.2.3)
uint32_t nia2(const HalfKey& key, uint32_t count, uint8_t bearer, uint8_t direction,
              std::span<const uint8_t> message);

// TS 38.331 V17.18.0 5.3.7.4, for NIA2
uint16_t short_mac_i(const HalfKey& k_rrc_int, uint16_t pci, uint64_t cell_identity,
                     uint16_t c_rnti);

}  // namespace gstack::ran::rrc::test
