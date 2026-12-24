#pragma once

#include <functional>
#include <optional>

#include "core/security/api.h"
#include "core/udm/store/store.h"

namespace gstack::core::udm {

struct AuthenticationVector {
  Rand rand;
  Autn autn;  // begins with SQN xor AK, the input of derive_kausf()
  SecretBuffer<16> res;
  Key128 ck, ik;
};

using RandSource = std::function<Rand()>;
Rand random_rand();

// The only place that moves the SQN counters of the subscribers (core-network.md 3.3), for 5G AKA
// and IMS AKA alike: both use the counter of the USIM, so their vectors never have the same SQN.
//
// A vector is returned after its SQN is on disk. With ResyncInfo the counter first goes to that of
// the SIM if the SIM would refuse the next SQN and AUTS is genuine; a wrong or outdated AUTS leaves
// the counter alone and is answered with a vector as well (TS 33.102 V17.0.0 6.3.5).
//
// Errors: not_found: no such subscriber, or for AuthApp::isim no ISIM keys; io_error: the database
// failed or holds unusable keys; no_resource: the counter is at its end.
class Arpf {
 public:
  explicit Arpf(SubscriberStore& store, RandSource rand_source = random_rand);

  // Separation bit 1 (TS 33.501 V17.16.0 6.1.3.2.0)
  Result<AuthenticationVector> vector_5g(const Supi& supi, const std::optional<ResyncInfo>& resync);
  // Separation bit 0: CK and IK leave the UDM (TS 33.401 6.1.2)
  Result<AuthenticationVector> vector_ims(const Supi& supi, AuthApp app,
                                          const std::optional<ResyncInfo>& resync);

 private:
  Result<AuthenticationVector> make(const Supi& supi, AuthApp app, bool separation_bit,
                                    const std::optional<ResyncInfo>& resync);

  SubscriberStore& store_;
  RandSource rand_source_;
};

}  // namespace gstack::core::udm
