#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "common/result.h"
#include "tests/ims/client/aka.h"

namespace gstack::ims_client {

// An AKA challenge from a WWW-Authenticate header (RFC 3310, 3.2).
struct Challenge {
  std::string realm;
  std::string nonce;
  std::string algorithm;
  std::string opaque{};
  bool qop_auth = false;
  Block rand{};
  Block autn{};
};

// The topmost header with a supported algorithm (TS 24.229 V17.19.0, 5.1.1.5.1). Only AKAv1-MD5 is
// supported, the algorithm of the chosen server (ims.md 2.4).
Result<Challenge> select_challenge(std::span<const std::string> headers);

struct Credentials {
  std::string username;
  std::string realm;
  std::string uri;
  std::string nonce;
  std::string algorithm;
  std::string opaque;
  std::string password;  // RES in binary form (RFC 3310, 3.3)
  std::string cnonce;
  uint32_t nonce_count = 1;
  bool qop_auth = false;
};

// How a UE may report a wrong SQN; ims.md 2.3 expects the network to handle all three.
enum class AutsForm : uint8_t { empty_response, no_response, computed_response };

std::string digest_response(const Credentials& credentials, std::string_view method);  // RFC 2617

// Values of the Authorization header of a REGISTER.
std::string first_authorization(std::string_view impi, std::string_view domain);
std::string answer_authorization(const Credentials& credentials);
std::string mac_failure_authorization(const Credentials& credentials);
std::string sync_failure_authorization(Credentials credentials, const Auts& auts, AutsForm form);

}  // namespace gstack::ims_client
