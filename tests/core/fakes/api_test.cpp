#include "core/amf/api.h"

#include <gtest/gtest.h>

#include <type_traits>

#include "core/ausf/api.h"
#include "core/dia/api.h"
#include "core/pcf/api.h"
#include "core/security/api.h"
#include "core/smf/api.h"
#include "core/udm/api.h"
#include "core/upf/api.h"

// Values that leave the process: on the air, in Diameter and in the database.
namespace gstack::core {
namespace {

template <class E>
constexpr int code(E value) {
  return static_cast<int>(value);
}

// TS 24.501 V17.18.1 table 9.11.4.11.1
static_assert(code(PduSessionType::ipv4) == 0b001);
static_assert(code(PduSessionType::ipv6) == 0b010);
static_assert(code(PduSessionType::ipv4v6) == 0b011);
static_assert(code(PduSessionType::unstructured) == 0b100);
static_assert(code(PduSessionType::ethernet) == 0b101);
// Table 9.11.3.47.1
static_assert(code(RequestType::initial) == 0b001);
static_assert(code(RequestType::existing) == 0b010);
// Table 9.3.1
static_assert(code(SecurityHeader::plain) == 0b0000);
static_assert(code(SecurityHeader::integrity) == 0b0001);
static_assert(code(SecurityHeader::integrity_ciphered) == 0b0010);
static_assert(code(SecurityHeader::integrity_new_context) == 0b0011);
static_assert(code(SecurityHeader::integrity_ciphered_new_context) == 0b0100);
// Table 9.11.3.34.1
static_assert(code(IntegrityAlg::nia0) == 0 && code(CipherAlg::nea0) == 0);
static_assert(code(IntegrityAlg::nia1) == 1 && code(CipherAlg::nea1) == 1);
static_assert(code(IntegrityAlg::nia2) == 2 && code(CipherAlg::nea2) == 2);
// 9.1.1: EPD, security header type, MAC (4), sequence number
static_assert(NasPduBuffer::kHeadroom == 1 + 1 + 4 + 1);

// TS 29.229 V17.3.0 6.3.15
static_assert(code(ServerAssignment::no_assignment) == 0);
static_assert(code(ServerAssignment::registration) == 1);
static_assert(code(ServerAssignment::re_registration) == 2);
static_assert(code(ServerAssignment::unregistered_user) == 3);
static_assert(code(ServerAssignment::timeout_deregistration) == 4);
static_assert(code(ServerAssignment::user_deregistration) == 5);
static_assert(code(ServerAssignment::administrative_deregistration) == 8);
static_assert(code(ServerAssignment::authentication_failure) == 9);
static_assert(code(ServerAssignment::authentication_timeout) == 10);

// session.up_integrity and up_ciphering in schema.sql
static_assert(code(UpSecurityPolicy::required) == 0);
static_assert(code(UpSecurityPolicy::preferred) == 1);
static_assert(code(UpSecurityPolicy::not_needed) == 2);

// TS 29.214 V17.6.0 5.3.19
static_assert(code(MediaType::audio) == 0 && code(MediaType::video) == 1);
static_assert(code(MediaType::data) == 2 && code(MediaType::application) == 3);
static_assert(code(MediaType::control) == 4 && code(MediaType::text) == 5);
static_assert(code(MediaType::message) == 6);

// Secrets wipe themselves.
template <class T>
constexpr bool kWiped = !std::is_trivially_destructible_v<T>;
static_assert(std::is_same_v<Key128, crypto::Key128> && std::is_same_v<Key256, crypto::Key256>);
static_assert(kWiped<Key128> && kWiped<Key256> && kWiped<SecretBuffer<32>>);
static_assert(kWiped<AkaKeys> && kWiped<HomeNetworkKey> && kWiped<AkaVector>);

// Identifiers of different kinds must not mix.
static_assert(!std::is_convertible_v<AuthCtxId, SmContextRef>);
static_assert(!std::is_convertible_v<uint32_t, UpSessionId>);

// Two contexts with the same key and counts would use a key stream twice.
static_assert(!std::is_copy_constructible_v<NasSecurityContext>);
static_assert(!std::is_copy_assignable_v<NasSecurityContext>);
static_assert(std::is_nothrow_move_constructible_v<NasSecurityContext>);

TEST(SecretBufferTest, KeepsWhatFitsAndWipesTheRest) {
  SecretBuffer<8> secret;
  EXPECT_EQ(secret.size(), 0U);
  ASSERT_TRUE(secret.assign(Bytes{1, 2, 3, 4, 5, 6, 7, 8}));
  EXPECT_FALSE(secret.assign(Bytes(9)));
  EXPECT_EQ(Bytes(secret.bytes().begin(), secret.bytes().end()), (Bytes{1, 2, 3, 4, 5, 6, 7, 8}));

  SecretBuffer<8> copy = secret;
  EXPECT_EQ(copy, secret);
  copy.bytes()[7] = 9;
  EXPECT_FALSE(copy == secret);
  // From its own storage, too.
  ASSERT_TRUE(copy.assign(secret.bytes().first(3)));
  ASSERT_TRUE(secret.assign(secret.bytes().first(3)));
  EXPECT_EQ(copy, secret);
  // The octets behind the end are gone, not only hidden.
  secret.resize(8);
  EXPECT_EQ(Bytes(secret.bytes().begin(), secret.bytes().end()), (Bytes{1, 2, 3, 0, 0, 0, 0, 0}));
  EXPECT_FALSE(copy == secret);
  EXPECT_DEATH(secret.resize(9), "size <= N");
}

}  // namespace
}  // namespace gstack::core
