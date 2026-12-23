#include "core/security/milenage.h"

#include "core/security/sqn_amf.h"

namespace gstack::core::security {

namespace {

constexpr size_t kBlock = Block::size();

Block operator^(const Block& a, const Block& b) {
  Block out;
  for (size_t i = 0; i < kBlock; ++i) {
    out.data()[i] = static_cast<uint8_t>(a.data()[i] ^ b.data()[i]);
  }
  return out;
}

// rot(x, 8 * octets): towards the most significant bit
Block rotate(const Block& x, size_t octets) {
  Block out;
  for (size_t i = 0; i < kBlock; ++i) {
    out.data()[i] = x.data()[(i + octets) % kBlock];
  }
  return out;
}

void copy(std::span<const uint8_t> from, std::span<uint8_t> to) {
  std::copy(from.begin(), from.end(), to.begin());
}

}  // namespace

Milenage::Milenage(const Key128& k, const Key128& opc, const Rand& rand)
    : aes_(k), opc_(opc), temp_(aes_.encrypt(Block(rand.v) ^ opc_)) {}

Block Milenage::out1(Sqn sqn, AmfField amf) {
  const std::array<uint8_t, 8> half = sqn_amf(sqn, amf);
  Block in1;
  copy(half, in1.bytes().first<8>());
  copy(half, in1.bytes().last<8>());
  return aes_.encrypt(temp_ ^ rotate(in1 ^ opc_, 8)) ^ opc_;  // r1 = 64, c1 = 0
}

Block Milenage::out(size_t rotation, uint8_t c) {
  Block in = rotate(temp_ ^ opc_, rotation);
  in.data()[kBlock - 1] ^= c;
  return aes_.encrypt(in) ^ opc_;
}

void Milenage::f1(Sqn sqn, AmfField amf, std::span<uint8_t, 8> mac_a) {
  copy(out1(sqn, amf).bytes().first<8>(), mac_a);
}

void Milenage::f1_star(Sqn sqn, AmfField amf, std::span<uint8_t, 8> mac_s) {
  copy(out1(sqn, amf).bytes().last<8>(), mac_s);
}

void Milenage::f2345(std::span<uint8_t> res, std::span<uint8_t, 16> ck, std::span<uint8_t, 16> ik,
                     std::span<uint8_t, 6> ak) {
  GSTACK_ASSERT(res.size() == 8);
  const Block out2 = out(0, 1);
  copy(out2.bytes().last<8>(), res);
  copy(out2.bytes().first<6>(), ak);
  copy(out(4, 2).bytes(), ck);
  copy(out(8, 4).bytes(), ik);
}

void Milenage::f5_star(std::span<uint8_t, 6> ak) { copy(out(12, 8).bytes().first<6>(), ak); }

}  // namespace gstack::core::security
