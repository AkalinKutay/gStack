#include "ran/pdcp/protection.h"

#include <array>
#include <variant>

#include "common/crypto/secret.h"
#include "common/types.h"

namespace gstack::ran::pdcp {
namespace {

using crypto::Key128;

// RRC chooses from the algorithms the gNB has (ran-protocols.md 4.4).
crypto::AnyCipher make_cipher(const SecurityConfig& config) noexcept {
  if (!config.cipher) {
    return crypto::Nea0{};
  }
  const Key128 key(config.k_enc);
  switch (config.nea) {
    case NeaId::Nea0:
      return crypto::make_cipher(crypto::CipherAlgorithm::kNea0, key);
    case NeaId::Nea1:
      return crypto::make_cipher(crypto::CipherAlgorithm::kNea1, key);
    case NeaId::Nea2:
      return crypto::make_cipher(crypto::CipherAlgorithm::kNea2, key);
    case NeaId::Nea3:
      break;
  }
  fatal(__FILE__, __LINE__, "there is no such ciphering algorithm");
}

crypto::AnyIntegrity make_integrity(const SecurityConfig& config) noexcept {
  if (!config.integrity) {
    return crypto::Nia0{};
  }
  const Key128 key(config.k_int);
  switch (config.nia) {
    case NiaId::Nia0:
      return crypto::make_integrity(crypto::IntegrityAlgorithm::kNia0, key);
    case NiaId::Nia1:
      return crypto::make_integrity(crypto::IntegrityAlgorithm::kNia1, key);
    case NiaId::Nia2:
      return crypto::make_integrity(crypto::IntegrityAlgorithm::kNia2, key);
    case NiaId::Nia3:
      break;
  }
  fatal(__FILE__, __LINE__, "there is no such integrity algorithm");
}

// Without optimization the compiler gives every value a place on the stack, also the round keys
// that the kernels of common/crypto otherwise have in registers only. Nothing else clears them
// there.
#ifdef __OPTIMIZE__
void clear_stack() noexcept {}
#else
[[gnu::noinline]] void clear_stack() noexcept {
  std::array<uint8_t, 16'384> used_by_the_last_call{};
  crypto::secure_zero(used_by_the_last_call.data(), used_by_the_last_call.size());
}
#endif

// std::visit() for a function that must not throw: a variant always has a value here, because the
// algorithms are copied without exceptions.
template <size_t kIndex = 0, class... Types, class F>
auto with(const std::variant<Types...>& variant, const F& f) noexcept {
  const auto* const value = std::get_if<kIndex>(&variant);
  if constexpr (kIndex + 1 == sizeof...(Types)) {
    GSTACK_ASSERT(value != nullptr);
    return f(*value);
  } else {
    return value != nullptr ? f(*value) : with<kIndex + 1>(variant, f);
  }
}

void write_mac(std::span<uint8_t> pdu, uint32_t mac) noexcept {
  const std::span<uint8_t> field = pdu.last(4);
  field[0] = static_cast<uint8_t>(mac >> 24);
  field[1] = static_cast<uint8_t>(mac >> 16);
  field[2] = static_cast<uint8_t>(mac >> 8);
  field[3] = static_cast<uint8_t>(mac);
}

uint32_t read_mac(std::span<const uint8_t> pdu) noexcept {
  const std::span<const uint8_t> field = pdu.last(4);
  return uint32_t{field[0]} << 24 | uint32_t{field[1]} << 16 | uint32_t{field[2]} << 8 | field[3];
}

}  // namespace

Protection::Protection(const SecurityConfig& config, const Channel& channel) noexcept
    : cipher_(make_cipher(config)),
      integrity_(make_integrity(config)),
      channel_(channel),
      mac_bytes_(channel.srb || config.integrity ? 4 : 0),
      // The receiver does not check the MAC-I of NIA0 (TS 33.501 V17.16.0 D.1).
      checks_integrity_(config.integrity && config.nia != NiaId::Nia0) {
  // TS 33.501 D.1: NIA0 is not for DRBs. TS 38.331 V17.18.0 5.3.1.2: an SRB that is ciphered has
  // integrity protection, too.
  GSTACK_ASSERT(channel.srb || !config.integrity || config.nia != NiaId::Nia0);
  GSTACK_ASSERT(!channel.srb || !config.cipher || config.integrity);
  clear_stack();
}

void Protection::protect(std::span<const PduJob> jobs) const noexcept {
  if (mac_bytes_ != 0) {
    with(integrity_, [&](const auto& integrity) noexcept {
      const auto mac_job = [&](const PduJob& job) noexcept {
        return crypto::MacJob{.count = job.count,
                              .bearer = channel_.bearer,
                              .dir = channel_.direction,
                              .message = job.pdu.first(job.pdu.size() - mac_bytes_)};
      };
      std::span<const PduJob> rest = jobs;
      for (; rest.size() >= 4; rest = rest.subspan(4)) {
        const crypto::MacJob four[4] = {mac_job(rest[0]), mac_job(rest[1]), mac_job(rest[2]),
                                        mac_job(rest[3])};
        uint32_t macs[4];
        integrity.mac4(four, macs);
        for (size_t i = 0; i < 4; ++i) {
          write_mac(rest[i].pdu, macs[i]);
        }
      }
      for (const PduJob& job : rest) {
        const crypto::MacJob one = mac_job(job);
        write_mac(job.pdu, integrity.mac(one.count, one.bearer, one.dir, one.message));
      }
    });
  }
  crypt(jobs);
}

void Protection::crypt(std::span<const PduJob> jobs) const noexcept {
  with(cipher_, [&](const auto& cipher) noexcept {
    for (const PduJob& job : jobs) {
      cipher.crypt(job.count, channel_.bearer, channel_.direction,
                   job.pdu.subspan(channel_.clear_bytes));
    }
  });
  clear_stack();
}

bool Protection::verify(const PduJob& job) const noexcept {
  if (!checks_integrity_) {
    return true;
  }
  const uint32_t mac = with(integrity_, [&](const auto& integrity) noexcept {
    return integrity.mac(job.count, channel_.bearer, channel_.direction,
                         job.pdu.first(job.pdu.size() - mac_bytes_));
  });
  clear_stack();
  return crypto::ct_equal(mac, read_mac(job.pdu));
}

void PendingKeys::add(uint16_t epoch, const Protection& keys) noexcept {
  std::optional<Entry>& entry = entries_[entries_[0] ? 1 : 0];
  GSTACK_ASSERT(!entry && "a third re-establishment before the first one was applied (9.5)");
  GSTACK_ASSERT((!entries_[0] || newer_epoch(epoch, entries_[0]->epoch)) && "epochs go up");
  entry = Entry{.epoch = epoch, .keys = keys};
}

std::optional<Protection> PendingKeys::take(uint16_t epoch) noexcept {
  std::optional<Protection> keys;
  if (entries_[0] && entries_[0]->epoch == epoch) {
    keys = entries_[0]->keys;
    entries_[0] = entries_[1];
    entries_[1].reset();
  } else if (entries_[1] && entries_[1]->epoch == epoch) {
    keys = entries_[1]->keys;
    clear();
  }
  return keys;
}

void PendingKeys::clear() noexcept {
  entries_[0].reset();
  entries_[1].reset();
}

}  // namespace gstack::ran::pdcp
