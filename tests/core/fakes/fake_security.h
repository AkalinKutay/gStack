#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "core/security/api.h"
#include "tests/core/fakes/fake_core.h"

// Link gstack_core_fake_security instead of gstack_core_security: it defines every function of
// core/security/api.h with toy algorithms. The key sizes, the use of the counts and the message
// layout are the real ones.
namespace gstack::core::fakes {

// Records and faults of the functions, which have no object to keep them. One per process; tests
// start with fake_security() = {}.
struct FakeSecurity {
  struct Generate {
    SecretBuffer<32> k;
    Rand rand;
    Sqn sqn = 0;
    AmfField amf_field = 0;
  };
  struct Resync {
    SecretBuffer<32> k;
    ResyncInfo info;
  };
  struct Nas {
    bool downlink = false;
    uint8_t ngksi = 0;
    SecurityHeader header = SecurityHeader::plain;
    uint32_t count = 0;
    bool integrity_verified = true;
    Bytes plain;  // still ciphered if the MAC was wrong
  };
  std::vector<Generate> generated;
  std::vector<Resync> resyncs;
  std::vector<Suci> deconcealed;
  std::vector<Nas> nas;
  Faults make_aka, deconceal, protect, unprotect;
  // First COUNT, UL and DL, of the contexts created from now on.
  uint32_t first_nas_count = 0;
};
FakeSecurity& fake_security();

// What make_aka() returns; the USIM side of a test creates its own one with the same keys.
class FakeAka final : public AkaAlgorithm {
 public:
  explicit FakeAka(AkaKeys keys) : keys_(std::move(keys)) {}
  AkaVector generate(const Rand&, Sqn, AmfField) const override;
  ResyncResult resync(const Rand&, const Auts&) const override;
  // The answer of a USIM whose highest accepted SQN is sqn_ms.
  Auts make_auts(const Rand&, Sqn sqn_ms) const;

 private:
  AkaKeys keys_;
};

// The SUCI that deconceal() turns back into `supi`; key.scheme 0 is the null scheme.
Suci conceal(const Supi& supi, const PlmnId& home, const HomeNetworkKey& key = {});

// The UE end of a NasSecurityContext.
class FakeNasUe {
 public:
  struct Received {
    SecurityHeader header = SecurityHeader::plain;
    bool integrity_verified = false;
    uint32_t dl_count = 0;
    Bytes plain;
  };
  FakeNasUe(const Key256& kamf, IntegrityAlg integrity, CipherAlg ciphering);
  Bytes protect(BytesView plain, SecurityHeader header);
  // Empty: malformed.
  std::optional<Received> unprotect(BytesView pdu);
  // Value part of a NAS message container; for the message that the next protect() makes.
  Bytes cipher_container(BytesView plain) const;
  uint32_t next_ul_count() const noexcept { return ul_count_; }

 private:
  Key256 kamf_;
  IntegrityAlg integrity_;
  CipherAlg ciphering_;
  uint32_t ul_count_ = 0;
  uint32_t dl_count_ = 0;
};

}  // namespace gstack::core::fakes
