#pragma once

#include <cstddef>
#include <variant>

#include "core/nas/messages.h"
#include "core/smf/api.h"
#include "core/smf/session/config.h"
#include "core/smf/session/messages.h"
#include "core/udm/api.h"

namespace gstack::core::smf {

// What the network grants for a PDU SESSION ESTABLISHMENT REQUEST.
struct Admission {
  size_t dnn_index = 0;
  SmSubscription subscription;
  UpSecurity security;
  IntegrityRates max_integrity;
  uint16_t max_packet_filters = 16;
  PcoRequest pco;
  bool only_ipv4 = false;  // instead of IPv4v6
  bool always_on_requested = false;
};
// Everything but the resources: subscription, DNN, session type and SSC mode (core-network.md 2.6).
// The other alternative is the cause of the REJECT.
std::variant<Admission, nas::SmCause> admit(const SmfConfig&, Udm&, const CreateSmContext&,
                                            const nas::EstablishmentRequest&);

}  // namespace gstack::core::smf
