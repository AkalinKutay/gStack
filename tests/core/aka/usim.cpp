#include "tests/core/aka/usim.h"

#include <algorithm>

#include "tests/core/security/reference.h"

namespace gstack::core::test {
namespace {

Bytes operator^(const Bytes& a, const Bytes& b) {
  EXPECT_EQ(a.size(), b.size());
  Bytes sum = a;
  for (size_t i = 0; i < sum.size(); ++i) {
    sum[i] = static_cast<uint8_t>(sum[i] ^ b[i]);
  }
  return sum;
}

Bytes slice(BytesView octets, size_t from, size_t count) {
  return to_bytes(octets.subspan(from, count));
}

// One block of AES: CTR mode enciphers its counter block and adds the data, here 0.
Bytes aes(const Bytes& key, const Bytes& block) { return aes128_ctr(key, block, Bytes(16)); }

Bytes rotate(const Bytes& block, size_t bits) {
  return slice(block, bits / 8, 16 - bits / 8) + slice(block, 0, bits / 8);
}

Bytes sqn_octets(uint64_t sqn) {
  Bytes octets;
  for (int shift = 40; shift >= 0; shift -= 8) {
    octets.push_back(static_cast<uint8_t>(sqn >> shift));
  }
  return octets;
}

Bytes text_octets(std::string_view text) { return {text.begin(), text.end()}; }

// Pn || Ln of TS 33.220 B.2.0
Bytes parameter(const Bytes& value) {
  return value + Bytes{static_cast<uint8_t>(value.size() >> 8), static_cast<uint8_t>(value.size())};
}

}  // namespace

Milenage::Output Milenage::operator()(BytesView rand, BytesView sqn, BytesView amf) const {
  const Bytes temp = aes(k, to_bytes(rand) ^ opc);
  const Bytes half = to_bytes(sqn) + to_bytes(amf);
  const Bytes out1 = aes(k, temp ^ rotate((half + half) ^ opc, 64)) ^ opc;
  const auto out = [&](size_t rotation, uint8_t constant) {
    Bytes c(16);
    c[15] = constant;
    return aes(k, rotate(temp ^ opc, rotation) ^ c) ^ opc;
  };
  const Bytes out2 = out(0, 1);
  return {slice(out1, 0, 8), slice(out1, 8, 8), slice(out2, 8, 8),      out(32, 2),
          out(64, 4),        slice(out2, 0, 6), slice(out(96, 8), 0, 6)};
}

uint64_t Usim::sqn_of(const Rand& rand, const Autn& autn) const {
  const Bytes none(8);
  const Bytes ak = milenage_(rand.v, slice(none, 0, 6), slice(none, 0, 2)).ak;
  return number(slice(autn.v, 0, 6) ^ ak);
}

Usim::Answer Usim::authenticate(const Rand& rand, const Autn& autn) {
  const uint64_t sqn = sqn_of(rand, autn);
  const Milenage::Output own = milenage_(rand.v, sqn_octets(sqn), slice(autn.v, 6, 2));
  Answer answer;
  if (own.mac_a != slice(autn.v, 8, 8)) {
    return answer;
  }
  const uint64_t seq = sqn / 32;
  const uint64_t seq_ms = sqn_ms_ / 32;
  const bool jump = seq > seq_ms && seq - seq_ms > uint64_t{1} << 28;  // C.2.1
  if (jump || seq <= seq_[sqn % 32]) {                                 // C.2.2
    // AMF is 0 here (6.3.3).
    const Milenage::Output stale = milenage_(rand.v, sqn_octets(sqn_ms_), Bytes(2));
    answer.verdict = Verdict::synch_failure;
    answer.auts = fixed<Auts>((sqn_octets(sqn_ms_) ^ stale.ak_star) + stale.mac_s);
    return answer;
  }
  accept(sqn);
  answer.verdict = Verdict::accepted;
  answer.res = own.res;
  answer.ck = own.ck;
  answer.ik = own.ik;
  return answer;
}

void Usim::accept(uint64_t sqn) {
  seq_[sqn % 32] = sqn / 32;
  if (sqn / 32 > sqn_ms_ / 32) {
    sqn_ms_ = sqn;
  }
}

void Usim::accept_up_to(uint64_t sqn) {
  for (uint64_t back = std::min<uint64_t>(sqn / 32, 31); back > 0; --back) {
    accept(make_sqn(sqn / 32 - back, (sqn - back) % 32));
  }
  accept(sqn);
}

PhoneKeys phone_keys(const Usim::Answer& answer, std::string_view snn, const Rand& rand,
                     const Autn& autn) {
  const Bytes key = answer.ck + answer.ik;
  const Bytes name = parameter(text_octets(snn));
  PhoneKeys keys;
  // A.4, A.2, A.6
  keys.res_star = last(
      hmac_sha256(key, Bytes{0x6B} + name + parameter(to_bytes(rand.v)) + parameter(answer.res)),
      16);
  keys.kausf = hmac_sha256(key, Bytes{0x6A} + name + parameter(slice(autn.v, 0, 6)));
  keys.kseaf = hmac_sha256(keys.kausf, Bytes{0x6C} + name);
  return keys;
}

Bytes hres_star(const Rand& rand, const Bytes& res_star) {
  return last(sha256(to_bytes(rand.v) + res_star), 16);
}

}  // namespace gstack::core::test
