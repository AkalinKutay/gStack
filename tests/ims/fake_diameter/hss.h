#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "tests/ims/fake_diameter/answer.h"
#include "tests/ims/fake_diameter/codec.h"
#include "tests/ims/fake_diameter/milenage.h"

namespace gstack::fake_diameter {

struct PublicIdentity {
  std::string uri;
  bool barred = false;
};

struct Subscriber {
  std::string private_identity;
  AkaKeys keys;
  AmfField amf{};
  uint64_t sqn = 0;                        // of the last vector
  std::vector<PublicIdentity> identities;  // one implicit registration set, default first

  // Of the whole set: TS 29.228 V17.1.0 6.1.2.1. Unregistered means that an S-CSCF holds the
  // profile for calls to a user who is not registered.
  enum class State : uint8_t { not_registered, unregistered, registered };

  // Set by MAR and SAR.
  std::string scscf_name;
  std::string scscf_host;  // Origin-Host of the last SAR: where RTR goes
  State state = State::not_registered;
};

// The HSS side of Cx for one S-CSCF at a time: TS 29.228 V17.1.0 6.1 and 6.3. The requests have
// passed check_request (grammar.h).
class Hss {
 public:
  using RandSource = std::function<Block()>;

  // Without a source, RAND is random.
  explicit Hss(std::vector<Subscriber> subscribers, RandSource rand = {});

  Answer user_authorization(const AvpList& request);
  Answer multimedia_auth(const AvpList& request);
  Answer server_assignment(const AvpList& request);
  Answer location_info(const AvpList& request);

  // What an RTR carries after the common AVPs, and the S-CSCF it goes to.
  struct Deregistration {
    std::string scscf_host;
    AvpList avps;
  };
  // Clears the registration. Empty if the subscriber is not registered.
  std::optional<Deregistration> deregister(std::string_view private_identity, uint32_t reason_code,
                                           std::string_view reason_info);

  const std::vector<Subscriber>& subscribers() const { return subscribers_; }

 private:
  Subscriber* find_private(std::string_view identity);
  Subscriber* find_public(std::string_view identity);
  // The subscriber that User-Name and every Public-Identity belong to, as far as they are present.
  // The error is set if the result is null.
  Subscriber* identify(const AvpList& request, Answer& error);

  std::vector<Subscriber> subscribers_;
  RandSource rand_;
};

// TS 29.228 V17.1.0 Annex B and E: the IMSSubscription document of User-Data.
std::string user_profile(const Subscriber& subscriber);

}  // namespace gstack::fake_diameter
