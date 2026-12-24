#include "tests/ims/client/digest.h"

#include <fmt/format.h>
#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <optional>

#include "tests/ims/client/text.h"

namespace gstack::ims_client {
namespace {

std::string md5(std::string_view text) {
  std::array<uint8_t, 16> digest{};
  GSTACK_ASSERT(EVP_Digest(text.data(), text.size(), digest.data(), nullptr, EVP_md5(), nullptr) ==
                1);
  return to_hex(digest);
}

std::string common_part(const Credentials& c) {
  return fmt::format(R"(Digest username="{}",realm="{}",uri="{}",nonce="{}")", c.username, c.realm,
                     c.uri, c.nonce);
}

std::string algorithm_part(const Credentials& c) {
  return c.opaque.empty() ? fmt::format(",algorithm={}", c.algorithm)
                          : fmt::format(R"(,algorithm={},opaque="{}")", c.algorithm, c.opaque);
}

}  // namespace

Result<Challenge> select_challenge(std::span<const std::string> headers) {
  for (std::string_view header : headers) {
    header = trim(header);
    const size_t scheme = header.find(' ');
    if (scheme == std::string_view::npos || !iequals(header.substr(0, scheme), "Digest")) continue;
    const std::vector<Param> params = parse_params(header.substr(scheme + 1), ',');
    const std::string* algorithm = find_param(params, "algorithm");
    if (algorithm == nullptr || !iequals(*algorithm, "AKAv1-MD5")) continue;

    const std::string* realm = find_param(params, "realm");
    const std::string* nonce = find_param(params, "nonce");
    if (realm == nullptr || nonce == nullptr) {
      return Error{Errc::parse_error, "challenge without realm or nonce"};
    }
    // Server data may follow RAND and AUTN.
    const std::optional<std::vector<uint8_t>> bytes = from_base64(*nonce);
    Challenge challenge{.realm = *realm, .nonce = *nonce, .algorithm = *algorithm};
    if (!bytes || bytes->size() < challenge.rand.size() + challenge.autn.size()) {
      return Error{Errc::parse_error, "nonce is not base64(RAND || AUTN)"};
    }
    std::copy_n(bytes->begin(), challenge.rand.size(), challenge.rand.begin());
    std::copy_n(bytes->begin() + challenge.rand.size(), challenge.autn.size(),
                challenge.autn.begin());
    if (const std::string* opaque = find_param(params, "opaque")) challenge.opaque = *opaque;
    if (const std::string* qop = find_param(params, "qop")) {
      const std::vector<std::string_view> options = split(*qop, ',');
      challenge.qop_auth =
          std::ranges::any_of(options, [](std::string_view o) { return iequals(o, "auth"); });
    }
    return challenge;
  }
  return Error{Errc::unsupported, "no challenge with algorithm AKAv1-MD5"};
}

std::string digest_response(const Credentials& c, std::string_view method) {
  const std::string a1 = md5(fmt::format("{}:{}:{}", c.username, c.realm, c.password));
  const std::string a2 = md5(fmt::format("{}:{}", method, c.uri));
  if (!c.qop_auth) return md5(fmt::format("{}:{}:{}", a1, c.nonce, a2));
  return md5(fmt::format("{}:{}:{:08x}:{}:auth:{}", a1, c.nonce, c.nonce_count, c.cnonce, a2));
}

std::string first_authorization(std::string_view impi, std::string_view domain) {
  return fmt::format(R"(Digest username="{}",realm="{}",uri="sip:{}",nonce="",response="")", impi,
                     domain, domain);
}

std::string answer_authorization(const Credentials& c) {
  std::string value =
      fmt::format(R"({},response="{}")", common_part(c), digest_response(c, "REGISTER"));
  value += algorithm_part(c);
  if (c.qop_auth) {
    value += fmt::format(R"(,cnonce="{}",qop=auth,nc={:08x})", c.cnonce, c.nonce_count);
  }
  return value;
}

std::string mac_failure_authorization(const Credentials& c) {
  return common_part(c) + R"(,response="")" + algorithm_part(c);
}

std::string sync_failure_authorization(Credentials c, const Auts& auts, AutsForm form) {
  std::string value;
  switch (form) {
    case AutsForm::empty_response:
      value = mac_failure_authorization(c);
      break;
    case AutsForm::no_response:
      value = common_part(c) + algorithm_part(c);
      break;
    case AutsForm::computed_response:
      c.password.clear();  // RFC 3310, 3.4
      value = answer_authorization(c);
      break;
  }
  return value + fmt::format(R"(,auts="{}")", to_base64(auts));
}

}  // namespace gstack::ims_client
