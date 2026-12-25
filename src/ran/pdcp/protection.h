#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "common/crypto/cipher.h"
#include "common/crypto/integrity.h"
#include "common/rt/rt_path.h"
#include "ran/api/types.h"

namespace gstack::ran::pdcp {

// One direction of a bearer.
struct Channel {
  uint8_t bearer;       // RB identity - 1 (TS 38.323 V17.5.0 5.8, 5.9)
  uint8_t direction;    // 0: uplink, 1: downlink (TS 33.501 V17.16.0 D.2.1.1)
  uint8_t clear_bytes;  // PDCP header and, if there is one, SDAP header
  bool srb;             // the PDU has a MAC-I in any case, of zeros without integrity (6.3.4)
};

struct PduJob {
  uint32_t count;
  std::span<uint8_t> pdu;  // from the PDCP header to the MAC-I
};

// The algorithms and keys of one direction (ran-protocols.md 4.4). The MAC-I covers everything in
// front of it, the cipher everything after the clear bytes with the MAC-I (5.8, 5.9). The keys are
// zeroed when the object dies or gets another value.
class Protection {
 public:
  Protection() noexcept = default;  // holds no key; not for use
  Protection(const SecurityConfig& config, const Channel& channel) noexcept;

  size_t mac_bytes() const noexcept { return mac_bytes_; }
  bool checks_integrity() const noexcept { return checks_integrity_; }

  // Writes the MAC-I and ciphers. Fastest with four PDUs of about the same size.
  GSTACK_RT void protect(std::span<const PduJob> jobs) const noexcept;
  // Ciphers or deciphers, which is the same in counter mode.
  GSTACK_RT void crypt(std::span<const PduJob> jobs) const noexcept;
  // Compares the MAC-I of a deciphered PDU in constant time.
  GSTACK_RT bool verify(const PduJob& job) const noexcept;

 private:
  crypto::AnyCipher cipher_;
  crypto::AnyIntegrity integrity_;
  Channel channel_{};
  uint8_t mac_bytes_ = 0;
  bool checks_integrity_ = false;
};

// Keys whose barrier has not come yet in this direction (ran-protocols.md 9.5). At most two: a key
// refresh, and the re-establishment that made it void.
class PendingKeys {
 public:
  GSTACK_RT void add(uint16_t epoch, const Protection& keys) noexcept;
  // The keys of the epoch, which are forgotten here together with all older ones. nullopt: there is
  // no such command.
  GSTACK_RT std::optional<Protection> take(uint16_t epoch) noexcept;
  GSTACK_RT void clear() noexcept;
  bool empty() const noexcept { return !entries_[0]; }

 private:
  struct Entry {
    uint16_t epoch;
    Protection keys;
  };
  std::array<std::optional<Entry>, 2> entries_;  // the older one first
};

// epoch counts modulo 2^16.
constexpr bool newer_epoch(uint16_t epoch, uint16_t than) noexcept {
  return static_cast<int16_t>(static_cast<uint16_t>(epoch - than)) > 0;
}

}  // namespace gstack::ran::pdcp
