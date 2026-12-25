#pragma once

#include <cstdint>
#include <optional>

#include "common/crypto/secret.h"
#include "ran/api/config.h"
#include "ran/api/ngap.h"
#include "ran/api/types.h"
#include "ran/rrc/codec/messages.h"

// AS keys of a UE (ran-protocols.md 4.4, 6.4, 6.5). Clauses are those of TS 33.501 V17.16.0. Every
// copy of a key that is made here is zeroed when it dies.
namespace gstack::ran::rrc {

// The first algorithm of each list in RrcConfig that the UE has too and that the gNB implements
// (6.7.3.0). A null algorithm is chosen only if it is in the list. nullopt: nothing in common.
std::optional<SecurityAlgorithms> choose_algorithms(const RrcConfig& config,
                                                    const UeSecurityCapabilities& ue);

// K_NG-RAN* from the active K_gNB (horizontal) or from the one that the AMF has just sent (A.11).
crypto::Key256 next_k_gnb(const crypto::Key256& k_gnb, const CellConfig& cell);

// What a bearer gets of the keys below K_gNB (A.8).
class BearerSecurity {
 public:
  BearerSecurity(const BearerSecurity&) = delete;
  BearerSecurity& operator=(const BearerSecurity&) = delete;
  ~BearerSecurity() { crypto::secure_zero(&config_, sizeof(config_)); }

  static BearerSecurity of_srb(const crypto::Key256& k_gnb, SecurityAlgorithms algorithms,
                               bool cipher);
  static BearerSecurity of_drb(const crypto::Key256& k_gnb, SecurityAlgorithms algorithms,
                               bool cipher, bool integrity);

  const SecurityConfig& config() const noexcept { return config_; }

 private:
  BearerSecurity(const crypto::Key256& k_gnb, SecurityAlgorithms algorithms, bool of_drb,
                 bool cipher, bool integrity);

  SecurityConfig config_{};
};

// shortMAC-I of an RRCReestablishmentRequest to this cell (TS 38.331 V17.18.0 5.3.7.4) by a UE that
// had this K_gNB and this C-RNTI in it.
uint16_t short_mac_i(const crypto::Key256& k_gnb, NiaId nia, const CellConfig& cell, Rnti c_rnti);

}  // namespace gstack::ran::rrc
