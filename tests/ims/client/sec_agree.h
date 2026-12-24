#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "common/result.h"

namespace gstack::ims_client {

enum class Integrity : uint8_t { hmac_sha1_96, hmac_md5_96 };
enum class Encryption : uint8_t { null, aes_cbc, des_ede3_cbc };

// One algorithm pair of Security-Client, as text: a scenario may offer a pair that this client
// cannot use, e.g. aes-gcm.
struct SecurityOffer {
  std::string alg;
  std::string ealg;
};

// SPIs and ports that one side chose (TS 33.203 V17.1.0, 7.1): the SPIs of its inbound SAs at its
// protected client and server port.
struct SecurityParameters {
  uint32_t spi_c = 0;
  uint32_t spi_s = 0;
  uint16_t port_c = 0;
  uint16_t port_s = 0;
};

// Two pairs of SAs: UE client <-> P-CSCF server port, UE server <-> P-CSCF client port.
struct SaSet {
  SecurityParameters ue;
  SecurityParameters pcscf;
  Integrity integrity = Integrity::hmac_sha1_96;
  Encryption encryption = Encryption::null;
};

// Security-Client value: all offers with the same SPIs and ports, in the order given. Some phones
// leave out prot and mod (ims.md 5.2); announce_protocol selects the form.
std::string security_client(std::span<const SecurityOffer> offers, const SecurityParameters& ue,
                            bool announce_protocol);

struct SecurityAgreement {
  SaSet sa;
  std::string verify;  // the Security-Server list unchanged, for Security-Verify
};

// Takes the mechanism with the highest q that was offered and is supported (RFC 3329, 2.3.1).
Result<SecurityAgreement> agree_security(std::span<const std::string> security_server,
                                         std::span<const SecurityOffer> offers,
                                         const SecurityParameters& ue);

}  // namespace gstack::ims_client
