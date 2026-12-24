#include "tests/ims/client/aka.h"

#include <openssl/evp.h>

#include <algorithm>
#include <memory>
#include <span>

#include "common/types.h"

namespace gstack::ims_client {
namespace {

Block operator^(const Block& a, const Block& b) noexcept {
  Block out{};
  for (size_t i = 0; i < out.size(); ++i) out[i] = a[i] ^ b[i];
  return out;
}

Sqn operator^(const Sqn& a, const Sqn& b) noexcept {
  Sqn out{};
  for (size_t i = 0; i < out.size(); ++i) out[i] = a[i] ^ b[i];
  return out;
}

Block encrypt(const Block& key, const Block& in) {
  const std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> context(
      EVP_CIPHER_CTX_new(), &EVP_CIPHER_CTX_free);
  Block out{};
  int size = 0;
  GSTACK_ASSERT(context != nullptr);
  GSTACK_ASSERT(
      EVP_EncryptInit_ex(context.get(), EVP_aes_128_ecb(), nullptr, key.data(), nullptr) == 1);
  GSTACK_ASSERT(EVP_CIPHER_CTX_set_padding(context.get(), 0) == 1);
  GSTACK_ASSERT(EVP_EncryptUpdate(context.get(), out.data(), &size, in.data(),
                                  static_cast<int>(in.size())) == 1);
  return out;
}

template <size_t N>
std::array<uint8_t, N> part(std::span<const uint8_t> bytes, size_t offset) noexcept {
  std::array<uint8_t, N> out{};
  std::ranges::copy(bytes.subspan(offset, N), out.begin());
  return out;
}

uint64_t to_number(const Sqn& sqn) noexcept {
  uint64_t value = 0;
  for (const uint8_t byte : sqn) value = value << 8 | byte;
  return value;
}

Sqn to_bytes(uint64_t value) noexcept {
  Sqn sqn{};
  for (size_t i = sqn.size(); i-- > 0; value >>= 8) sqn[i] = static_cast<uint8_t>(value & 0xFF);
  return sqn;
}

}  // namespace

Block Milenage::derive_opc(const Block& k, const Block& op) { return encrypt(k, op) ^ op; }

Block Milenage::output(const Block& temp, unsigned rotation, uint8_t constant) const {
  Block in = temp ^ opc_;
  std::rotate(in.begin(), in.begin() + rotation, in.end());
  in.back() ^= constant;
  return encrypt(k_, in) ^ opc_;
}

Milenage::Response Milenage::respond(const Block& rand) const {
  const Block temp = encrypt(k_, rand ^ opc_);
  // r2..r5 = 0, 32, 64, 96 bits; c2..c5 = 1, 2, 4, 8.
  const Block out2 = output(temp, 0, 1);
  return {.res = part<8>(out2, 8),
          .ck = output(temp, 4, 2),
          .ik = output(temp, 8, 4),
          .ak = part<6>(out2, 0),
          .ak_star = part<6>(output(temp, 12, 8), 0)};
}

Milenage::Codes Milenage::authenticate(const Block& rand, const Sqn& sqn,
                                       const std::array<uint8_t, 2>& amf) const {
  const Block temp = encrypt(k_, rand ^ opc_);
  Block in1{};
  for (size_t half = 0; half < in1.size(); half += 8) {
    std::ranges::copy(sqn, in1.begin() + static_cast<ptrdiff_t>(half));
    std::ranges::copy(amf, in1.begin() + static_cast<ptrdiff_t>(half + sqn.size()));
  }
  // OUT1 = E[TEMP ^ rot(IN1 ^ OPc, r1) ^ c1] ^ OPc with r1 = 64 bits and c1 = 0.
  Block rotated = in1 ^ opc_;
  std::rotate(rotated.begin(), rotated.begin() + 8, rotated.end());
  const Block out1 = encrypt(k_, temp ^ rotated) ^ opc_;
  return {.mac_a = part<8>(out1, 0), .mac_s = part<8>(out1, 8)};
}

Usim::Outcome Usim::authenticate(const Block& rand, const Block& autn) {
  const Milenage::Response keys = milenage_.respond(rand);
  const Sqn sqn = part<6>(autn, 0) ^ keys.ak;
  const auto amf = part<2>(autn, 6);
  if (milenage_.authenticate(rand, sqn, amf).mac_a != part<8>(autn, 8)) return MacFailure{};
  if (!accept(to_number(sqn))) {
    // MAC-S is computed with the dummy AMF 0 (TS 33.102, 6.3.3).
    const Sqn sqn_ms = to_bytes(this->sqn());
    const Mac mac_s = milenage_.authenticate(rand, sqn_ms, {}).mac_s;
    SyncFailure failure{};
    std::ranges::copy(sqn_ms ^ keys.ak_star, failure.auts.begin());
    std::ranges::copy(mac_s, failure.auts.begin() + sqn_ms.size());
    return failure;
  }
  return Success{.res = keys.res, .ck = keys.ck, .ik = keys.ik, .amf = amf};
}

uint64_t Usim::sqn() const noexcept { return seq_[latest_] << kIndexBits | latest_; }

void Usim::set_sqn(uint64_t sqn) noexcept {
  latest_ = sqn & (seq_.size() - 1);
  seq_.fill(sqn >> kIndexBits);
}

bool Usim::accept(uint64_t sqn) noexcept {
  const size_t index = sqn & (seq_.size() - 1);
  const uint64_t seq = sqn >> kIndexBits;
  const uint64_t highest = seq_[latest_];
  if (seq > highest + kMaxStep || seq <= seq_[index]) return false;  // C.2.1, C.2.2
  seq_[index] = seq;
  if (seq > highest) latest_ = index;
  return true;
}

}  // namespace gstack::ims_client
