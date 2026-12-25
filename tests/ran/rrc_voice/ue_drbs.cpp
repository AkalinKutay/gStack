#include "tests/ran/rrc_voice/ue_drbs.h"

#include <gtest/gtest.h>
#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <memory>
#include <stdexcept>

namespace gstack::ran::rrc::test {
namespace {

constexpr uint8_t kUplink = 0, kDownlink = 1;  // DIRECTION
constexpr size_t kMacOctets = 4;

size_t header_octets(const TestUe::UeDrb& drb) { return drb.sn_bits == 12 ? 2 : 3; }

bool same_keys(const AsKeys& a, const AsKeys& b) {
  return a.up_enc == b.up_enc && a.up_int == b.up_int;
}

// 5.2.2.1; the receiving window is half the space of the SN.
uint32_t count_of(uint32_t sn, uint32_t rx_deliv, uint8_t sn_bits) {
  const uint32_t space = uint32_t{1} << sn_bits, window = space / 2;
  const int64_t deliv_sn = rx_deliv % space;
  int64_t hfn = rx_deliv / space;
  if (sn < deliv_sn - window) {
    ++hfn;
  } else if (sn >= deliv_sn + window) {
    --hfn;
  }
  return static_cast<uint32_t>(hfn * space + sn);
}

uint32_t mac_at_end(std::span<const uint8_t> octets) {
  uint32_t mac = 0;
  for (const uint8_t octet : octets.last(kMacOctets)) mac = mac << 8 | octet;
  return mac;
}

}  // namespace

Bytes nea2(const HalfKey& key, uint32_t count, uint8_t bearer, uint8_t direction,
           std::span<const uint8_t> in) {
  std::array<uint8_t, 16> first{};
  for (size_t i = 0; i < 4; ++i) first.at(i) = static_cast<uint8_t>(count >> (24 - 8 * i));
  first[4] = static_cast<uint8_t>(bearer << 3 | direction << 2);
  const std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> context(
      EVP_CIPHER_CTX_new(), &EVP_CIPHER_CTX_free);
  Bytes out(in.size());
  int size = 0;
  if (EVP_EncryptInit_ex(context.get(), EVP_aes_128_ctr(), nullptr, key.data(), first.data()) !=
          1 ||
      EVP_EncryptUpdate(context.get(), out.data(), &size, in.data(), static_cast<int>(in.size())) !=
          1 ||
      static_cast<size_t>(size) != in.size()) {
    throw std::runtime_error("AES-128-CTR");
  }
  return out;
}

// A new key re-establishes PDCP: COUNT starts again on RLC UM and goes on over AM (5.1.2).
void UeDrbs::follow(const TestUe& ue) {
  std::map<DrbId, Drb>& drbs = ues_[&ue];
  std::erase_if(drbs, [&](const auto& drb) { return !ue.drbs.contains(drb.first); });
  for (const auto& [id, now] : ue.drbs) {
    const auto [it, is_new] = drbs.try_emplace(id);
    Drb& drb = it->second;
    if (!is_new && !same_keys(drb.keys, now.keys) && !now.am) drb = {};
    drb.keys = now.keys;
  }
}

UeDrbs::Drb& UeDrbs::at(const TestUe& ue, DrbId id) {
  follow(ue);
  return ues_.at(&ue).at(id);
}

std::pair<uint32_t, uint32_t> UeDrbs::next_counts(const TestUe& ue, DrbId id) {
  const Drb& drb = at(ue, id);
  return {drb.rx_next, drb.tx_next};
}

void UeDrbs::on_air(const HalfKey& key, DrbId drb, bool downlink, uint32_t count,
                    std::span<const uint8_t> pdu) {
  const auto [before, is_new] =
      air_.try_emplace({key, drb, downlink, count}, pdu.begin(), pdu.end());
  if (is_new) {
    ++protected_pdus;
  } else if (!std::equal(pdu.begin(), pdu.end(), before->second.begin(), before->second.end())) {
    ADD_FAILURE() << "TS 38.331 5.3.1.2: DRB " << int{drb} << (downlink ? " DL" : " UL")
                  << " used COUNT " << count << " twice with one key";
  }
}

std::optional<Bytes> UeDrbs::receive(const TestUe& ue, DrbId id, std::span<const uint8_t> pdu) {
  if (!ue.drbs.contains(id)) {
    ADD_FAILURE() << "data on DRB " << int{id} << ", which the UE does not have";
    return std::nullopt;
  }
  const TestUe::UeDrb& config = ue.drbs.at(id);
  const size_t header = header_octets(config);
  if (pdu.size() <= header) {
    ADD_FAILURE() << "a PDCP PDU of " << pdu.size() << " octets";
    return std::nullopt;
  }
  if ((pdu[0] & 0x80) == 0) {
    ++control_pdus;
    EXPECT_TRUE(config.am) << "a status report on an UM DRB";
    return std::nullopt;
  }
  Drb& drb = at(ue, id);
  uint32_t sn = pdu[0] & (config.sn_bits == 12 ? 0x0F : 0x03);
  for (size_t i = 1; i < header; ++i) sn = sn << 8 | pdu[i];
  const uint32_t count = count_of(sn, drb.rx_next, config.sn_bits);
  const auto bearer = static_cast<uint8_t>(id - 1);
  on_air(drb.keys.up_enc, id, true, count, pdu);

  // The gNB configures no SDAP header in the DL, so all behind the PDCP header is ciphered (5.8).
  Bytes octets(pdu.begin(), pdu.begin() + static_cast<std::ptrdiff_t>(header));
  const std::span<const uint8_t> text = pdu.subspan(header);
  const Bytes plain = config.cipher ? nea2(drb.keys.up_enc, count, bearer, kDownlink, text)
                                    : Bytes(text.begin(), text.end());
  octets.insert(octets.end(), plain.begin(), plain.end());
  if (config.integrity) {
    const std::span<const uint8_t> all = octets;
    EXPECT_EQ(mac_at_end(all),
              nia2(drb.keys.up_int, count, bearer, kDownlink, all.first(all.size() - kMacOctets)))
        << "integrity failure on DRB " << int{id} << ", COUNT " << count;
    octets.resize(octets.size() - kMacOctets);
  }
  Bytes sdu(octets.begin() + static_cast<std::ptrdiff_t>(header), octets.end());
  if (count < drb.rx_next) {
    ++resent;
    const auto before = drb.received.find(count);
    if (before == drb.received.end() || before->second != sdu) {
      ADD_FAILURE() << "DRB " << int{id} << ": COUNT " << count << " again with another SDU";
    }
    return std::nullopt;
  }
  EXPECT_EQ(count, drb.rx_next) << "DRB " << int{id} << ": an SDU is missing";
  drb.rx_next = count + 1;
  if (config.am) drb.received[count] = sdu;
  return sdu;
}

Bytes UeDrbs::send(const TestUe& ue, DrbId id, Qfi qfi, std::span<const uint8_t> sdu) {
  const TestUe::UeDrb& config = ue.drbs.at(id);
  Drb& drb = at(ue, id);
  const uint32_t count = drb.tx_next++;
  const auto bearer = static_cast<uint8_t>(id - 1);
  Bytes octets;
  if (config.sn_bits == 12) {
    octets = {static_cast<uint8_t>(0x80 | (count >> 8 & 0x0F)), static_cast<uint8_t>(count)};
  } else {
    octets = {static_cast<uint8_t>(0x80 | (count >> 16 & 0x03)), static_cast<uint8_t>(count >> 8),
              static_cast<uint8_t>(count)};
  }
  // TS 37.324 6.2.2.3. Neither the PDCP header nor this one is ciphered.
  if (config.ul_header) octets.push_back(static_cast<uint8_t>(0x80 | qfi));
  const size_t clear = octets.size();
  octets.insert(octets.end(), sdu.begin(), sdu.end());
  if (config.integrity) {
    const uint32_t mac = nia2(drb.keys.up_int, count, bearer, kUplink, octets);
    for (const int shift : {24, 16, 8, 0}) octets.push_back(static_cast<uint8_t>(mac >> shift));
  }
  if (config.cipher) {
    const Bytes text = nea2(drb.keys.up_enc, count, bearer, kUplink,
                            std::span<const uint8_t>(octets).subspan(clear));
    std::copy(text.begin(), text.end(), octets.begin() + static_cast<std::ptrdiff_t>(clear));
  }
  on_air(drb.keys.up_enc, id, false, count, octets);
  return octets;
}

}  // namespace gstack::ran::rrc::test
