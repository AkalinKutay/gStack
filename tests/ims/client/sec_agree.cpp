#include "tests/ims/client/sec_agree.h"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <optional>
#include <string_view>
#include <utility>

#include "tests/ims/client/text.h"

namespace gstack::ims_client {
namespace {

constexpr uint32_t kFirstFreeSpi = 256;  // 0 to 255 are reserved (RFC 4303, 2.1)

std::optional<Integrity> parse_integrity(std::string_view name) noexcept {
  if (iequals(name, "hmac-sha-1-96")) return Integrity::hmac_sha1_96;
  if (iequals(name, "hmac-md5-96")) return Integrity::hmac_md5_96;
  return std::nullopt;
}

std::optional<Encryption> parse_encryption(std::string_view name) noexcept {
  if (iequals(name, "null")) return Encryption::null;
  if (iequals(name, "aes-cbc")) return Encryption::aes_cbc;
  if (iequals(name, "des-ede3-cbc")) return Encryption::des_ede3_cbc;
  return std::nullopt;
}

std::string_view value_or(const std::vector<Param>& params, std::string_view name,
                          std::string_view fallback) noexcept {
  const std::string* value = find_param(params, name);
  return value != nullptr ? std::string_view(*value) : fallback;
}

// q in thousandths; without q the mechanism is the most preferred one.
std::optional<unsigned> parse_preference(std::string_view text) noexcept {
  const std::optional<unsigned> whole = parse_number<unsigned>(take_until(text, '.'));
  if (!whole || *whole > 1 || text.size() > 3) return std::nullopt;
  unsigned value = *whole;
  for (size_t i = 0; i < 3; ++i) {
    const char digit = i < text.size() ? text[i] : '0';
    if (digit < '0' || digit > '9') return std::nullopt;
    value = value * 10 + static_cast<unsigned>(digit - '0');
  }
  return value <= 1000 ? std::optional(value) : std::nullopt;
}

struct Mechanism {
  unsigned preference = 0;
  SaSet sa{};
};

// Nothing if the mechanism cannot be used; defaults as in TS 33.203, Annex H.
std::optional<Mechanism> parse_mechanism(std::string_view text,
                                         std::span<const SecurityOffer> offers) {
  if (!iequals(trim(take_until(text, ';')), "ipsec-3gpp")) return std::nullopt;
  const std::vector<Param> params = parse_params(text, ';');
  const std::string_view alg = value_or(params, "alg", "");
  const std::string_view ealg = value_or(params, "ealg", "null");
  const std::optional<Integrity> integrity = parse_integrity(alg);
  const std::optional<Encryption> encryption = parse_encryption(ealg);
  const bool offered = std::ranges::any_of(offers, [&](const SecurityOffer& offer) {
    return iequals(offer.alg, alg) && iequals(offer.ealg, ealg);
  });
  if (!integrity || !encryption || !offered || !iequals(value_or(params, "prot", "esp"), "esp") ||
      !iequals(value_or(params, "mod", "trans"), "trans")) {
    return std::nullopt;
  }
  const auto preference = parse_preference(value_or(params, "q", "1"));
  const auto spi_c = parse_number<uint32_t>(value_or(params, "spi-c", ""));
  const auto spi_s = parse_number<uint32_t>(value_or(params, "spi-s", ""));
  const auto port_c = parse_number<uint16_t>(value_or(params, "port-c", ""));
  const auto port_s = parse_number<uint16_t>(value_or(params, "port-s", ""));
  if (!preference || !spi_c || !spi_s || !port_c || !port_s) return std::nullopt;
  Mechanism mechanism{.preference = *preference};
  mechanism.sa.pcscf = {.spi_c = *spi_c, .spi_s = *spi_s, .port_c = *port_c, .port_s = *port_s};
  mechanism.sa.integrity = *integrity;
  mechanism.sa.encryption = *encryption;
  return mechanism;
}

// TS 33.203, 7.1: the four SPIs differ, which prevents reflection; 5060 and 5061 stay unprotected.
const char* rule_violation(const SecurityParameters& ue, const SecurityParameters& pcscf) {
  std::array<uint32_t, 4> spis{ue.spi_c, ue.spi_s, pcscf.spi_c, pcscf.spi_s};
  std::ranges::sort(spis);
  if (spis.front() < kFirstFreeSpi) return "reserved SPI in Security-Server";
  if (std::ranges::adjacent_find(spis) != spis.end()) return "the four SPIs are not different";
  for (const uint16_t port : {pcscf.port_c, pcscf.port_s}) {
    if (port == 0 || port == 5060 || port == 5061) return "unprotected port in Security-Server";
  }
  return pcscf.port_c == pcscf.port_s ? "one port for both SA pairs in Security-Server" : nullptr;
}

}  // namespace

std::string security_client(std::span<const SecurityOffer> offers, const SecurityParameters& ue,
                            bool announce_protocol) {
  std::string value;
  for (const SecurityOffer& offer : offers) {
    if (!value.empty()) value += ',';
    value += fmt::format("ipsec-3gpp;alg={};ealg={}{};spi-c={};spi-s={};port-c={};port-s={}",
                         offer.alg, offer.ealg, announce_protocol ? ";prot=esp;mod=trans" : "",
                         ue.spi_c, ue.spi_s, ue.port_c, ue.port_s);
  }
  return value;
}

Result<SecurityAgreement> agree_security(std::span<const std::string> security_server,
                                         std::span<const SecurityOffer> offers,
                                         const SecurityParameters& ue) {
  SecurityAgreement agreement;
  std::optional<Mechanism> best;
  for (const std::string& line : security_server) {
    if (!agreement.verify.empty()) agreement.verify += ", ";
    agreement.verify += line;
    for (const std::string_view text : split(line, ',')) {
      const std::optional<Mechanism> mechanism = parse_mechanism(text, offers);
      if (mechanism && (!best || mechanism->preference > best->preference)) best = mechanism;
    }
  }
  if (security_server.empty()) return Error{Errc::not_found, "no Security-Server header"};
  if (!best) return Error{Errc::unsupported, "no usable mechanism in Security-Server"};
  if (const char* problem = rule_violation(ue, best->sa.pcscf)) {
    return Error{Errc::invalid_argument, problem};
  }
  agreement.sa = best->sa;
  agreement.sa.ue = ue;
  return agreement;
}

}  // namespace gstack::ims_client
