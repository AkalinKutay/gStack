#include "core/security/tuak/tuak.h"

#include "core/security/sqn_amf.h"

namespace gstack::core::security {

namespace {

// First octet of each field in IN and OUT: TS 35.231 V17.0.0 6.2 and 6.4, bit numbers / 8.
constexpr size_t kTopcOffset = 0;
constexpr size_t kInstanceOffset = 32;
constexpr size_t kNameOffset = 33;
constexpr size_t kRandOffset = 40;
constexpr size_t kSqnAmfOffset = 56;
constexpr size_t kKeyOffset = 64;
constexpr size_t kPaddingOffset = 96;
constexpr size_t kPaddingEndOffset = 135;
constexpr size_t kMacOffset = 0;
constexpr size_t kResOffset = 0;
constexpr size_t kCkOffset = 32;
constexpr size_t kIkOffset = 64;
constexpr size_t kAkOffset = 96;

constexpr std::array<uint8_t, 7> kAlgorithmName = {'T', 'U', 'A', 'K', '1', '.', '0'};

// INSTANCE[0] and INSTANCE[1]; INSTANCE[0] is the most significant bit.
constexpr uint8_t kF1 = 0x00;
constexpr uint8_t kF1Star = 0x80;
constexpr uint8_t kF2345 = 0x40;
constexpr uint8_t kF5Star = 0xC0;

// INSTANCE[2] to INSTANCE[4] are the length of the MAC or RES in units of 64 bits: 0 for 32 bits.
constexpr uint8_t length_bits(size_t octets) { return static_cast<uint8_t>(octets & 0x38); }

}  // namespace

void Tuak::State::put(size_t offset, BytesView field) noexcept {
  for (size_t i = 0; i < field.size(); ++i) {
    const size_t at = offset + field.size() - 1 - i;
    lanes_[at / 8] |= uint64_t{field[i]} << (8 * (at % 8));
  }
}

void Tuak::State::get(size_t offset, std::span<uint8_t> field) const noexcept {
  for (size_t i = 0; i < field.size(); ++i) {
    const size_t at = offset + field.size() - 1 - i;
    field[i] = static_cast<uint8_t>(lanes_[at / 8] >> (8 * (at % 8)));
  }
}

void Tuak::State::permute(uint8_t iterations) noexcept {
  for (unsigned i = 0; i < iterations; ++i) {
    keccak_f1600(lanes_);
  }
}

Tuak::Tuak(BytesView k, BytesView topc, uint8_t iterations, const Rand& rand) noexcept
    : instance_(k.size() == 32 ? 1 : 0), iterations_(iterations) {
  GSTACK_ASSERT((k.size() == 16 || k.size() == 32) && topc.size() == 32 && iterations > 0);
  in_.put(kTopcOffset, topc);
  in_.put(kNameOffset, kAlgorithmName);
  in_.put(kRandOffset, rand.v);
  in_.put(kKeyOffset, k);
  in_.put(kPaddingOffset, std::array<uint8_t, 1>{0x1F});
  in_.put(kPaddingEndOffset, std::array<uint8_t, 1>{0x80});
}

void Tuak::mac(uint8_t function, Sqn sqn, AmfField amf, std::span<uint8_t> out) const noexcept {
  GSTACK_ASSERT(out.size() == 8 || out.size() == 16 || out.size() == 32);
  State state = in_;
  const auto instance = static_cast<uint8_t>(function | length_bits(out.size()) | instance_);
  state.put(kInstanceOffset, std::array{instance});
  state.put(kSqnAmfOffset, sqn_amf(sqn, amf));
  state.permute(iterations_);
  state.get(kMacOffset, out);
}

void Tuak::f1(Sqn sqn, AmfField amf, std::span<uint8_t> mac_a) const noexcept {
  mac(kF1, sqn, amf, mac_a);
}

void Tuak::f1_star(Sqn sqn, AmfField amf, std::span<uint8_t> mac_s) const noexcept {
  mac(kF1Star, sqn, amf, mac_s);
}

void Tuak::f2345(std::span<uint8_t> res, std::span<uint8_t> ck, std::span<uint8_t> ik,
                 std::span<uint8_t, 6> ak) const noexcept {
  GSTACK_ASSERT(res.size() == 4 || res.size() == 8 || res.size() == 16 || res.size() == 32);
  GSTACK_ASSERT((ck.size() == 16 || ck.size() == 32) && (ik.size() == 16 || ik.size() == 32));
  State state = in_;
  const auto instance =
      static_cast<uint8_t>(kF2345 | length_bits(res.size()) | (ck.size() == 32 ? 4 : 0) |
                           (ik.size() == 32 ? 2 : 0) | instance_);
  state.put(kInstanceOffset, std::array{instance});
  state.permute(iterations_);
  state.get(kResOffset, res);
  state.get(kCkOffset, ck);
  state.get(kIkOffset, ik);
  state.get(kAkOffset, ak);
}

void Tuak::f5_star(std::span<uint8_t, 6> ak) const noexcept {
  State state = in_;
  state.put(kInstanceOffset, std::array{static_cast<uint8_t>(kF5Star | instance_)});
  state.permute(iterations_);
  state.get(kAkOffset, ak);
}

}  // namespace gstack::core::security
