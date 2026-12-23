#include "tests/ims/fake_diameter/milenage.h"

#include <openssl/evp.h>

#include <algorithm>
#include <memory>

#include "common/types.h"

namespace gstack::fake_diameter {
namespace {

Block aes(const Block& key, const Block& input) {
  const std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> context(
      EVP_CIPHER_CTX_new(), &EVP_CIPHER_CTX_free);
  GSTACK_ASSERT(context != nullptr);
  Block output{};
  int written = 0;
  const bool done =
      EVP_EncryptInit_ex(context.get(), EVP_aes_128_ecb(), nullptr, key.data(), nullptr) == 1 &&
      EVP_CIPHER_CTX_set_padding(context.get(), 0) == 1 &&
      EVP_EncryptUpdate(context.get(), output.data(), &written, input.data(),
                        static_cast<int>(input.size())) == 1;
  GSTACK_ASSERT(done && written == static_cast<int>(output.size()));
  return output;
}

Block operator^(const Block& a, const Block& b) {
  Block out{};
  std::ranges::transform(a, b, out.begin(),
                         [](uint8_t x, uint8_t y) { return static_cast<uint8_t>(x ^ y); });
  return out;
}

// Cyclic rotation towards the most significant bit; every r of MILENAGE is a multiple of 8.
Block rotate(const Block& in, size_t octets) {
  Block out{};
  std::ranges::rotate_copy(in, in.begin() + static_cast<std::ptrdiff_t>(octets), out.begin());
  return out;
}

Block constant(uint8_t last_octet) {
  Block c{};
  c.back() = last_octet;
  return c;
}

template <size_t N>
std::array<uint8_t, N> part(const Block& in, size_t offset) {
  std::array<uint8_t, N> out{};
  std::copy_n(in.begin() + static_cast<std::ptrdiff_t>(offset), N, out.begin());
  return out;
}

Sqn sqn_octets(uint64_t value) {
  Sqn sqn{};
  for (size_t i = sqn.size(); i > 0; --i, value >>= 8U) {
    sqn[i - 1] = static_cast<uint8_t>(value & 0xFFU);
  }
  return sqn;
}

}  // namespace

Block derive_opc(const Block& k, const Block& op) { return op ^ aes(k, op); }

// TS 35.206 V17.0.0 4.1
MilenageOutput milenage(const AkaKeys& keys, const Block& rand, const Sqn& sqn,
                        const AmfField& amf) {
  const Block temp = aes(keys.k, rand ^ keys.opc);
  Block in1{};
  std::ranges::copy(sqn, in1.begin());
  std::ranges::copy(amf, in1.begin() + 6);
  std::ranges::copy(sqn, in1.begin() + 8);
  std::ranges::copy(amf, in1.begin() + 14);

  const Block out1 = aes(keys.k, temp ^ rotate(in1 ^ keys.opc, 8)) ^ keys.opc;
  const Block out2 = aes(keys.k, (temp ^ keys.opc) ^ constant(1)) ^ keys.opc;
  const Block out3 = aes(keys.k, rotate(temp ^ keys.opc, 4) ^ constant(2)) ^ keys.opc;
  const Block out4 = aes(keys.k, rotate(temp ^ keys.opc, 8) ^ constant(4)) ^ keys.opc;
  const Block out5 = aes(keys.k, rotate(temp ^ keys.opc, 12) ^ constant(8)) ^ keys.opc;

  MilenageOutput output;
  output.mac_a = part<8>(out1, 0);
  output.mac_s = part<8>(out1, 8);
  output.res = part<8>(out2, 8);
  output.ck = out3;
  output.ik = out4;
  output.ak = part<6>(out2, 0);
  output.ak_s = part<6>(out5, 0);
  return output;
}

AkaVector make_vector(const AkaKeys& keys, const Block& rand, uint64_t sqn, const AmfField& amf) {
  const Sqn octets = sqn_octets(sqn);
  const MilenageOutput output = milenage(keys, rand, octets, amf);
  AkaVector vector;
  vector.rand = rand;
  for (size_t i = 0; i < octets.size(); ++i) {
    vector.autn[i] = static_cast<uint8_t>(octets[i] ^ output.ak[i]);
  }
  std::ranges::copy(amf, vector.autn.begin() + 6);
  std::ranges::copy(output.mac_a, vector.autn.begin() + 8);
  vector.xres = output.res;
  vector.ck = output.ck;
  vector.ik = output.ik;
  return vector;
}

std::optional<uint64_t> sqn_from_auts(const AkaKeys& keys, const Block& rand, ByteView auts) {
  if (auts.size() != 14) return std::nullopt;
  const auto ak = milenage(keys, rand, Sqn{}, AmfField{}).ak_s;
  Sqn octets{};
  uint64_t sqn = 0;
  for (size_t i = 0; i < octets.size(); ++i) {
    octets[i] = static_cast<uint8_t>(auts[i] ^ ak[i]);
    sqn = (sqn << 8U) | octets[i];
  }
  const auto mac_s = milenage(keys, rand, octets, AmfField{}).mac_s;
  if (!std::ranges::equal(auts.subspan(6), mac_s)) return std::nullopt;
  return sqn;
}

}  // namespace gstack::fake_diameter
