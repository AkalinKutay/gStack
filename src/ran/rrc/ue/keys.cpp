#include "ran/rrc/ue/keys.h"

#include <algorithm>
#include <array>
#include <span>

#include "common/crypto/integrity.h"
#include "common/crypto/kdf/kdf.h"

namespace gstack::ran::rrc {
namespace {

using crypto::Key128;
using crypto::Key256;

// Table A.8-1
enum class KeyType : uint8_t { RrcEnc = 0x03, RrcInt = 0x04, UpEnc = 0x05, UpInt = 0x06 };

template <class Algorithm>
void derive(const Key256& k_gnb, KeyType type, Algorithm algorithm, std::array<uint8_t, 16>& out) {
  const std::array<uint8_t, 1> p0{static_cast<uint8_t>(type)};
  const std::array<uint8_t, 1> p1{static_cast<uint8_t>(algorithm)};
  const Key128 key = crypto::low_128(crypto::kdf(k_gnb.bytes(), 0x69, {p0, p1}));
  std::copy(key.bytes().begin(), key.bytes().end(), out.begin());
}

// NGAP bit string, TS 38.413 V17.15.0 9.3.1.86: algorithm 1 is the most significant bit.
bool has_algorithm(uint16_t mask, uint8_t algorithm) { return (mask >> (16 - algorithm) & 1) != 0; }

}  // namespace

std::optional<SecurityAlgorithms> choose_algorithms(const RrcConfig& config,
                                                    const UeSecurityCapabilities& ue) {
  // Every UE has the null algorithms, so the AMF does not list them. NEA3 and NIA3 come later
  // (4.4).
  const auto* const nia =
      std::find_if(config.integrity_order.begin(), config.integrity_order.end(), [&](NiaId id) {
        return id == NiaId::Nia0 ||
               (id <= NiaId::Nia2 && has_algorithm(ue.nia_mask, static_cast<uint8_t>(id)));
      });
  const auto* const nea =
      std::find_if(config.cipher_order.begin(), config.cipher_order.end(), [&](NeaId id) {
        return id == NeaId::Nea0 ||
               (id <= NeaId::Nea2 && has_algorithm(ue.nea_mask, static_cast<uint8_t>(id)));
      });
  if (nia == config.integrity_order.end()) return std::nullopt;
  // Without integrity protection there is no ciphering either (TS 38.331 V17.18.0 5.3.1.2).
  if (*nia == NiaId::Nia0) return SecurityAlgorithms{NeaId::Nea0, NiaId::Nia0};
  if (nea == config.cipher_order.end()) return std::nullopt;
  return SecurityAlgorithms{*nea, *nia};
}

Key256 next_k_gnb(const Key256& k_gnb, const CellConfig& cell) {
  const uint16_t pci = cell.phy.phys_cell_id;
  const uint32_t arfcn = cell.phy.ssb_arfcn;  // not of the carrier (TS 38.300 V17.17.0 13.3)
  const std::array<uint8_t, 2> p0{static_cast<uint8_t>(pci >> 8), static_cast<uint8_t>(pci)};
  const std::array<uint8_t, 3> p1{static_cast<uint8_t>(arfcn >> 16),
                                  static_cast<uint8_t>(arfcn >> 8), static_cast<uint8_t>(arfcn)};
  return crypto::kdf(k_gnb.bytes(), 0x70, {p0, p1});
}

BearerSecurity::BearerSecurity(const Key256& k_gnb, SecurityAlgorithms algorithms, bool of_drb,
                               bool cipher, bool integrity) {
  config_.nea = algorithms.nea;
  config_.nia = algorithms.nia;
  config_.cipher = cipher;
  config_.integrity = integrity;
  derive(k_gnb, of_drb ? KeyType::UpEnc : KeyType::RrcEnc, algorithms.nea, config_.k_enc);
  derive(k_gnb, of_drb ? KeyType::UpInt : KeyType::RrcInt, algorithms.nia, config_.k_int);
}

BearerSecurity BearerSecurity::of_srb(const Key256& k_gnb, SecurityAlgorithms algorithms,
                                      bool cipher) {
  return {k_gnb, algorithms, false, cipher, true};
}
BearerSecurity BearerSecurity::of_drb(const Key256& k_gnb, SecurityAlgorithms algorithms,
                                      bool cipher, bool integrity) {
  return {k_gnb, algorithms, true, cipher, integrity};
}

uint16_t short_mac_i(const Key256& k_gnb, NiaId nia, const CellConfig& cell, Rnti c_rnti) {
  // VarShortMAC-Input (TS 38.331 7.4) in UPER: PhysCellId in 10 bits, CellIdentity in 36,
  // RNTI-Value in 16, padded to octets (8.5).
  const uint64_t input =
      uint64_t{cell.phy.phys_cell_id} << 54 | cell.nr_cell_identity << 18 | uint64_t{c_rnti} << 2;
  std::array<uint8_t, 8> octets{};
  for (size_t i = 0; i < octets.size(); ++i)
    octets[i] = static_cast<uint8_t>(input >> (56 - 8 * i));
  const BearerSecurity security =
      BearerSecurity::of_srb(k_gnb, {.nea = NeaId::Nea0, .nia = nia}, false);
  const crypto::AnyIntegrity integrity =
      crypto::make_integrity(static_cast<crypto::IntegrityAlgorithm>(nia),
                             Key128(std::span<const uint8_t, 16>(security.config().k_int)));
  // All bits of COUNT, BEARER and DIRECTION are 1 (5.3.7.4).
  const uint32_t mac = std::visit(
      [&](const auto& algorithm) { return algorithm.mac(0xFFFFFFFF, 31, 1, octets); }, integrity);
  return static_cast<uint16_t>(mac);
}

}  // namespace gstack::ran::rrc
