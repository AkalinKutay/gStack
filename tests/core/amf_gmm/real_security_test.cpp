#include <gtest/gtest.h>
#include <openssl/hmac.h>

#include <algorithm>

#include "tests/core/amf_gmm/support.h"

// The registrations of a phone with Milenage, NIA2 and NEA2. The NAS security of the phone comes
// from OpenSSL (nas_end_openssl.cpp).
namespace gstack::core::amf::test {
namespace {

using nas::MmType;
using nas::RegistrationKind;

// TS 33.501 V17.16.0 A.9: FC 0x6E, UL NAS COUNT, access type 1 (3GPP)
Key256 kgnb(const Key256& kamf, uint32_t ul_count) {
  std::array<uint8_t, 10> s{0x6E, 0, 0, 0, 0, 0x00, 0x04, 0x01, 0x00, 0x01};
  for (size_t i = 0; i < 4; ++i) {
    s[1 + i] = static_cast<uint8_t>(ul_count >> (24 - 8 * i));
  }
  std::array<uint8_t, 32> out{};
  unsigned size = 0;
  GSTACK_ASSERT(HMAC(EVP_sha256(), kamf.data(), 32, s.data(), s.size(), out.data(), &size) !=
                nullptr);
  return Key256(out);
}

TEST(RealSecurity, FirstRegistrationAndReturn) {
  const fakes::FakeSubscriber subscriber = fakes::make_subscriber(kSupi.imsi);
  Network network;
  network.udm.add(subscriber);
  TestUe ue(subscriber);

  network.attach(kFirst, ue);
  ASSERT_EQ(network.state(kFirst), State::registered);
  EXPECT_EQ(ue.received, (std::vector{MmType::authentication_request, MmType::security_mode_command,
                                      MmType::registration_accept}));
  EXPECT_EQ(network.n2.setups.at(0).setup.kgnb, kgnb(ue.kamf, 0));
  const UeContext& context = *network.gmm.find(kSupi);
  EXPECT_EQ(context.guti, ue.guti);
  EXPECT_EQ(context.imeisv, "3534900698733190");

  // With the message in the ciphered container
  network.release(kFirst, ue);
  const uint32_t count = ue.security->ul_count;
  nas::RegistrationRequest request = ue.request(RegistrationKind::mobility_updating);
  request.requested_drx = nas::DrxCycle::t256;
  network.initial(kSecond, ue.initial(request));
  network.run(kSecond, ue);
  ASSERT_EQ(network.state(kSecond), State::registered);
  EXPECT_EQ(network.ausf.authenticate_calls.size(), 1U);
  EXPECT_EQ(network.n2.setups.at(1).setup.kgnb, kgnb(ue.kamf, count));
  EXPECT_EQ(context.drx, nas::DrxCycle::t256);
  EXPECT_EQ(context.guti, ue.guti);
}

TEST(RealSecurity, WrongMacOfTheUe) {
  const fakes::FakeSubscriber subscriber = fakes::make_subscriber(kSupi.imsi);
  Network network;
  network.udm.add(subscriber);
  TestUe ue(subscriber);
  network.attach(kFirst, ue);
  network.release(kFirst, ue);
  Bytes pdu = ue.initial(RegistrationKind::mobility_updating);
  pdu.at(5) ^= 0x01;
  network.initial(kSecond, pdu);
  EXPECT_EQ(network.state(kSecond), State::authentication);
  network.run(kSecond, ue);
  EXPECT_EQ(network.state(kSecond), State::registered);
  EXPECT_EQ(network.ausf.authenticate_calls.size(), 2U);
}

}  // namespace
}  // namespace gstack::core::amf::test
