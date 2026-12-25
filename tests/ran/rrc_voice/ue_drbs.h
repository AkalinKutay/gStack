#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

#include "ran/api/types.h"
#include "tests/ran/rrc_ue/network.h"

// The DRBs at the far end: PDCP and SDAP of the UE as far as calls need them, written from
// TS 38.323 V17.5.0 and TS 37.324 V17.0.0 with OpenSSL alone (NEA2, NIA2). It hears both
// directions, so it knows which COUNT was used with which key.
namespace gstack::ran::rrc::test {

class UeDrbs {
 public:
  // Whenever the DRBs of the UE may have changed
  void follow(const TestUe& ue);
  // A PDCP PDU of the DL. nullopt: a Control PDU, or an SDU that the UE has already. Fails the test
  // if the UE does not have the DRB or the SDU is not intact.
  std::optional<Bytes> receive(const TestUe& ue, DrbId drb, std::span<const uint8_t> pdu);
  // The PDCP PDU with this SDU
  Bytes send(const TestUe& ue, DrbId drb, Qfi qfi, std::span<const uint8_t> sdu);

  // COUNT of the next SDU in the DL and UL
  std::pair<uint32_t, uint32_t> next_counts(const TestUe& ue, DrbId drb);

  size_t control_pdus = 0;
  size_t resent = 0;          // DL SDUs that came again
  size_t protected_pdus = 0;  // distinct (key, DRB, direction, COUNT) that were on the air

 private:
  struct Drb {
    AsKeys keys{};
    uint32_t rx_next = 0, tx_next = 0;
    std::map<uint32_t, Bytes> received;  // AM: under the present key or one before
  };
  Drb& at(const TestUe& ue, DrbId id);
  // Fails the test if another PDU had the same key, BEARER, DIRECTION and COUNT.
  void on_air(const HalfKey& key, DrbId drb, bool downlink, uint32_t count,
              std::span<const uint8_t> pdu);

  std::map<const TestUe*, std::map<DrbId, Drb>> ues_;
  std::map<std::tuple<HalfKey, DrbId, bool, uint32_t>, Bytes> air_;
};

// 128-NEA2 (TS 33.501 V17.16.0 D.2.1.3): AES in counter mode
Bytes nea2(const HalfKey& key, uint32_t count, uint8_t bearer, uint8_t direction,
           std::span<const uint8_t> in);

}  // namespace gstack::ran::rrc::test
