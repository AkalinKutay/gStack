#include "tests/ran/rrc_ue/reference_keys.h"

#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/params.h>

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <string>

namespace gstack::ran::rrc::test {

KeyOctets kdf(std::span<const uint8_t> key, const std::vector<uint8_t>& s) {
  KeyOctets out{};
  unsigned size = 0;
  if (HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()), s.data(), s.size(), out.data(),
           &size) == nullptr ||
      size != out.size()) {
    throw std::runtime_error("HMAC");
  }
  return out;
}

AsKeys as_keys(const KeyOctets& k_gnb, uint8_t nea, uint8_t nia) {
  const auto derive = [&](uint8_t distinguisher, uint8_t identity) {
    const KeyOctets whole = kdf(k_gnb, {0x69, distinguisher, 0x00, 0x01, identity, 0x00, 0x01});
    HalfKey key{};
    std::copy(whole.begin() + 16, whole.end(), key.begin());
    return key;
  };
  return {.rrc_enc = derive(3, nea),
          .rrc_int = derive(4, nia),
          .up_enc = derive(5, nea),
          .up_int = derive(6, nia)};
}

KeyOctets horizontal_key(const KeyOctets& k_gnb, uint16_t pci, uint32_t ssb_arfcn) {
  const auto octet = [](uint32_t value, unsigned shift) {
    return static_cast<uint8_t>(value >> shift);
  };
  return kdf(k_gnb, {0x70, octet(pci, 8), octet(pci, 0), 0x00, 0x02, octet(ssb_arfcn, 16),
                     octet(ssb_arfcn, 8), octet(ssb_arfcn, 0), 0x00, 0x03});
}

uint32_t nia2(const HalfKey& key, uint32_t count, uint8_t bearer, uint8_t direction,
              std::span<const uint8_t> message) {
  std::vector<uint8_t> input{static_cast<uint8_t>(count >> 24),
                             static_cast<uint8_t>(count >> 16),
                             static_cast<uint8_t>(count >> 8),
                             static_cast<uint8_t>(count),
                             static_cast<uint8_t>(bearer << 3 | direction << 2),
                             0,
                             0,
                             0};
  input.insert(input.end(), message.begin(), message.end());
  const std::unique_ptr<EVP_MAC, decltype(&EVP_MAC_free)> mac(
      EVP_MAC_fetch(nullptr, "CMAC", nullptr), &EVP_MAC_free);
  const std::unique_ptr<EVP_MAC_CTX, decltype(&EVP_MAC_CTX_free)> context(
      EVP_MAC_CTX_new(mac.get()), &EVP_MAC_CTX_free);
  std::string cipher = "AES-128-CBC";
  const std::array<OSSL_PARAM, 2> parameters{
      OSSL_PARAM_construct_utf8_string("cipher", cipher.data(), 0), OSSL_PARAM_construct_end()};
  std::array<uint8_t, 16> out{};
  size_t size = 0;
  if (EVP_MAC_init(context.get(), key.data(), key.size(), parameters.data()) != 1 ||
      EVP_MAC_update(context.get(), input.data(), input.size()) != 1 ||
      EVP_MAC_final(context.get(), out.data(), &size, out.size()) != 1) {
    throw std::runtime_error("CMAC");
  }
  return uint32_t{out[0]} << 24 | uint32_t{out[1]} << 16 | uint32_t{out[2]} << 8 | out[3];
}

uint16_t short_mac_i(const HalfKey& k_rrc_int, uint16_t pci, uint64_t cell_identity,
                     uint16_t c_rnti) {
  // VarShortMAC-Input, bit by bit
  std::string bits;
  const auto put = [&](uint64_t value, int n) {
    for (int i = n - 1; i >= 0; --i) bits.push_back((value >> i & 1) != 0 ? '1' : '0');
  };
  put(pci, 10);
  put(cell_identity, 36);
  put(c_rnti, 16);
  while (bits.size() % 8 != 0) bits.push_back('0');
  std::vector<uint8_t> octets;
  for (size_t i = 0; i < bits.size(); i += 8) {
    octets.push_back(static_cast<uint8_t>(std::stoi(bits.substr(i, 8), nullptr, 2)));
  }
  return static_cast<uint16_t>(nia2(k_rrc_int, 0xFFFFFFFF, 31, 1, octets) & 0xFFFF);
}

}  // namespace gstack::ran::rrc::test
