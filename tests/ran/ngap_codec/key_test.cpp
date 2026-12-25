#include <gtest/gtest.h>

#include <algorithm>
#include <span>
#include <string>

#include "ran/ngap/codec/wipe.h"
#include "tests/common/memory_search.h"
#include "tests/ran/ngap_codec/support.h"

// K_gNB leaves decode() in its result only (ran-protocols.md 10.4).
namespace gstack::ran::ngap {
namespace {

using gstack::test::HiddenSecret;

// The Security Key IE of a vector: ID 94, reject, 32 octets, and then the key
std::span<uint8_t> key_in(Bytes& pdu) {
  const Bytes front = {0x00, 94, 0x00, HiddenSecret::kSize};
  const auto ie = std::search(pdu.begin(), pdu.end(), front.begin(), front.end());
  const auto place = static_cast<size_t>(ie - pdu.begin()) + front.size();
  if (place + HiddenSecret::kSize > pdu.size()) return {};
  return std::span(pdu).subspan(place, HiddenSecret::kSize);
}

// How often a half of the key is in memory after the message was decoded
size_t traces_after_decode(const HiddenSecret& key, Bytes pdu, bool executed) {
  key.reveal(key_in(pdu));
  Received received = decode(pdu);
  HiddenSecret::wipe(pdu);
  const size_t traces = key.traces();
  EXPECT_EQ(received.message.has_value(), executed);
  if (received.message) wipe_k_gnb(*received.message);
  EXPECT_EQ(key.traces(), 0U);
  return traces;
}

TEST(NgapKeys, OnlyTheResultHasTheKey) {
  uint8_t seed = 0;
  for (const char* const name : {"InitialContextSetupRequest", "UEContextModificationRequest"}) {
    SCOPED_TRACE(name);
    const HiddenSecret key(++seed), refused(static_cast<uint8_t>(seed + 100));
    Bytes pdu = test::vector_octets("downlink.txt", name);
    ASSERT_FALSE(key_in(pdu).empty());
    EXPECT_EQ(traces_after_decode(key, pdu, true), 2U);
    // With an IE behind the key that is not understood and has criticality reject there is no
    // result.
    const std::span<uint8_t> place = key_in(pdu);
    const auto next_ie = static_cast<size_t>(place.data() - pdu.data()) + place.size();
    pdu.at(next_ie) = 0xFD;  // ID, first octet
    pdu.at(next_ie + 2) = 0x00;
    EXPECT_EQ(traces_after_decode(refused, pdu, false), 0U);
  }
}

}  // namespace
}  // namespace gstack::ran::ngap
