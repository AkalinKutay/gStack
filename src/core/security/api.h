#pragma once

#include <memory>

#include "core/types.h"

namespace gstack::core {

using Sqn = uint64_t;       // 48 bits: SEQ || IND
using AmfField = uint16_t;  // bit 0, the most significant one: separation bit
struct AkaVector {
  std::array<uint8_t, 8> mac_a{};
  crypto::SecretBytes<6> ak;
  SecretBuffer<16> res;  // 4, 8 or 16 octets
  Key128 ck, ik;
};
// The caller decides in the order of core-network.md 3.3: range first, then MAC-S.
struct ResyncResult {
  Sqn sqn_ms = 0;
  bool mac_s_valid = false;
};

// Milenage and TUAK
class AkaAlgorithm {
 public:
  virtual ~AkaAlgorithm() = default;
  virtual AkaVector generate(const Rand&, Sqn, AmfField) const = 0;  // f1 to f5
  virtual ResyncResult resync(const Rand&, const Auts&) const = 0;   // f1*, f5*
};
enum class AkaKind : uint8_t { milenage, tuak };
struct AkaKeys {
  AkaKind kind = AkaKind::milenage;
  SecretBuffer<32> k, opc;  // K: 16 or 32 octets; OPc: 16, TOPc: 32 octets
  uint8_t tuak_iterations = 1, res_len = 8;
};
Result<std::unique_ptr<AkaAlgorithm>> make_aka(const AkaKeys&);

struct HomeNetworkKey {
  uint8_t key_id = 0, scheme = 0;
  Key256 private_key;
};
// SIDF. not_found: no key with this id and scheme; permission_denied: wrong MAC tag;
// parse_error: malformed.
Result<Supi> deconceal(const Suci&, std::span<const HomeNetworkKey>);

// Key hierarchy (core-network.md 3.2); snn: "5G:mnc<3 digits>.mcc<3 digits>.3gppnetwork.org"
Key256 derive_kausf(const Key128& ck, const Key128& ik, std::string_view snn,
                    std::span<const uint8_t, 6> sqn_xor_ak);
Key128 derive_res_star(const Key128& ck, const Key128& ik, std::string_view snn, const Rand&,
                       BytesView res);
Key128 derive_hres_star(const Rand&, const Key128& res_star);
Key256 derive_kseaf(const Key256& kausf, std::string_view snn);
Key256 derive_kamf(const Key256& kseaf, const Supi&, uint16_t abba);

// NAS coding, TS 24.501 9.11.3.34 and 9.3
enum class CipherAlg : uint8_t { nea0 = 0, nea1 = 1, nea2 = 2 };
enum class IntegrityAlg : uint8_t { nia0 = 0, nia1 = 1, nia2 = 2 };
enum class SecurityHeader : uint8_t {
  plain = 0,
  integrity = 1,
  integrity_ciphered = 2,
  integrity_new_context = 3,
  integrity_ciphered_new_context = 4
};
// The plain message starts at kHeadroom; protect() writes the security header in front of it. For
// one protect() only: it ciphers in place, and a retransmission needs a new COUNT.
struct NasPduBuffer {
  static constexpr size_t kHeadroom = 7;  // EPD, header type, MAC, SQN
  Bytes data = Bytes(kHeadroom);
};
struct UnprotectedNas {
  BytesView plain;  // points into the input
  SecurityHeader header = SecurityHeader::plain;
  bool integrity_verified = false;  // messages accepted without it: core-network.md 2.4
  uint32_t ul_count = 0;
};
// Reads the header without a context: the message that names the 5G-GUTI, and those accepted
// without integrity (core-network.md 2.4). integrity_verified is false and ul_count 0; behind a
// ciphered header `plain` is still ciphered.
Result<UnprotectedNas> open_unverified(std::span<uint8_t> pdu);
// Move-only; the counts start at 0 (core-network.md 2.4).
class NasSecurityContext {
 public:
  NasSecurityContext(uint8_t ngksi, const Key256& kamf, IntegrityAlg, CipherAlg);
  NasSecurityContext(NasSecurityContext&&) noexcept;
  NasSecurityContext& operator=(NasSecurityContext&&) noexcept;
  ~NasSecurityContext();
  Result<BytesView> protect(NasPduBuffer&, SecurityHeader);  // increments the DL COUNT
  // Checks MAC and replay, deciphers in place; Error: malformed.
  Result<UnprotectedNas> unprotect(std::span<uint8_t> pdu);
  // Value part of the NAS message container IE of a message that is integrity protected only;
  // ul_count of that message (TS 24.501 4.4.6).
  Bytes decipher_container(BytesView value, uint32_t ul_count) const;
  // ul_nas_count: UnprotectedNas::ul_count of the last SECURITY MODE COMPLETE; without one, of the
  // message that began the NAS connection (TS 33.501 V17.16.0 6.8.1.2.2, 6.9.4.4).
  Key256 derive_kgnb(uint32_t ul_nas_count) const;
  uint8_t ngksi() const noexcept;
  IntegrityAlg integrity() const noexcept;
  CipherAlg ciphering() const noexcept;
  uint32_t last_ul_count() const noexcept;  // of the last accepted message; not for K_gNB
  bool needs_rekey() const noexcept;        // a count is close to wrapping

 private:
  struct State;  // K_AMF, K_NASenc, K_NASint, algorithms, UL and DL COUNT (24 bits)
  std::unique_ptr<State> state_;
};

}  // namespace gstack::core
