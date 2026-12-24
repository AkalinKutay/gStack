#pragma once

#include <variant>

#include "common/log/log.h"
#include "core/amf/gmm/gmm.h"

// Shared by the source files of the state machine. Clauses are those of TS 24.501 V17.18.1.
namespace gstack::core::amf {

// A request that can be the initial NAS message of a connection (4.4.6)
struct Gmm::InitialNas {
  Bytes message;                       // plain; out of the NAS message container if there is one
  bool verified = false;               // the MAC proves that it is from the UE of the connection
  bool complete = false;               // every element is known, not only the cleartext ones
  UeContext* claimed = nullptr;        // owner of its 5G-GUTI; the UE itself only if verified
  std::optional<nas::Guti> used_guti;  // if it is one of ours
};

struct Gmm::Input {
  Event event = Event::undecodable;
  const nas::UplinkMm* message = nullptr;
  InitialNas* initial = nullptr;
  uint32_t ul_count = 0;
  const nas::DecodeError* error = nullptr;
  uint8_t pdu_session_id = 0;  // nas_not_delivered
  NgapCause cause{};           // of the release, like sm_cause
  AnReleaseCause sm_cause = AnReleaseCause::other;
};

// Of every entry into the state machine; see Gmm::closed_.
class Gmm::Scope {
 public:
  explicit Scope(Gmm& gmm) noexcept : gmm_(gmm) { ++gmm_.depth_; }
  ~Scope() {
    if (gmm_.depth_ == 1) {
      gmm_.closed_.clear();
      gmm_.forgotten_.clear();
    }
    --gmm_.depth_;
  }
  Scope(const Scope&) = delete;
  Scope& operator=(const Scope&) = delete;

 private:
  Gmm& gmm_;
};

constexpr uint8_t kMaxExpiries = 5;  // 5.4.1.3.7 b, 5.4.2.7 b, 5.4.3.6 b, 5.5.1.2.8 c

constexpr bool is_initial(nas::RegistrationKind kind) noexcept {
  switch (kind) {
    case nas::RegistrationKind::mobility_updating:
    case nas::RegistrationKind::periodic_updating:
    case nas::RegistrationKind::disaster_roaming_mobility_updating:
      return false;
    default:
      return true;
  }
}

constexpr bool is_registration_request(const nas::DecodeError& error) noexcept {
  return error.message_type == static_cast<uint8_t>(nas::MmType::registration_request);
}

// The message in `plain`, which was decoded before; it views `plain`.
template <class Message>
Message decoded(const Bytes& plain) {
  const nas::Decoded<nas::UplinkMm> result = nas::decode_uplink_mm(plain);
  GSTACK_ASSERT(result && std::holds_alternative<Message>(*result.message));
  return std::get<Message>(*result.message);
}

}  // namespace gstack::core::amf
