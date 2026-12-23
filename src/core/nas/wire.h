#pragma once

#include <algorithm>

#include "core/types.h"

namespace gstack::core::nas {

// Octets that stay where they are: a view into the decoded PDU, or into memory of the caller of the
// encoder. What outlives the PDU has to be copied.
class Octets : public BytesView {
 public:
  using BytesView::BytesView;
  constexpr Octets() noexcept = default;
  // NOLINTNEXTLINE(google-explicit-constructor)
  constexpr Octets(BytesView view) noexcept : BytesView(view) {}
  friend constexpr bool operator==(const Octets& a, const Octets& b) noexcept {
    return std::equal(a.begin(), a.end(), b.begin(), b.end());
  }
};

// Big endian. Reading past the end gives zeros and clears ok().
class Reader {
 public:
  explicit constexpr Reader(BytesView in) noexcept : in_(in) {}

  constexpr size_t left() const noexcept { return in_.size(); }
  constexpr bool ok() const noexcept { return ok_; }

  constexpr Octets octets(size_t n) noexcept {
    if (n > in_.size()) {
      ok_ = false;
      in_ = {};
      return {};
    }
    const Octets taken = in_.first(n);
    in_ = in_.subspan(n);
    return taken;
  }
  constexpr Octets rest() noexcept { return octets(in_.size()); }
  constexpr uint8_t u8() noexcept { return static_cast<uint8_t>(number(1)); }
  constexpr uint16_t u16() noexcept { return static_cast<uint16_t>(number(2)); }
  constexpr uint32_t u24() noexcept { return number(3); }
  constexpr uint32_t u32() noexcept { return number(4); }
  template <size_t N>
  constexpr std::array<uint8_t, N> array() noexcept {
    std::array<uint8_t, N> value{};
    const Octets taken = octets(N);
    std::copy(taken.begin(), taken.end(), value.begin());
    return value;
  }

 private:
  constexpr uint32_t number(size_t n) noexcept {
    uint32_t value = 0;
    for (const uint8_t octet : octets(n)) {
      value = value << 8 | octet;
    }
    return value;
  }

  BytesView in_;
  bool ok_ = true;
};

// Big endian. Past the end it only counts, so a run without a buffer gives the size.
class Writer {
 public:
  explicit constexpr Writer(std::span<uint8_t> out) noexcept : out_(out) {}

  constexpr size_t size() const noexcept { return size_; }
  constexpr bool fits() const noexcept { return size_ <= out_.size(); }

  constexpr void u8(uint32_t value) noexcept {
    set_u8(size_, value);
    ++size_;
  }
  constexpr void u16(uint32_t value) noexcept {
    u8(value >> 8);
    u8(value);
  }
  constexpr void u24(uint32_t value) noexcept {
    u8(value >> 16);
    u16(value);
  }
  constexpr void u32(uint32_t value) noexcept {
    u16(value >> 16);
    u16(value);
  }
  constexpr void octets(BytesView value) noexcept {
    for (const uint8_t octet : value) {
      u8(octet);
    }
  }
  // For lengths that are known afterwards.
  constexpr void set_u8(size_t position, uint32_t value) noexcept {
    if (position < out_.size()) {
      out_[position] = static_cast<uint8_t>(value);
    }
  }
  constexpr void set_u16(size_t position, uint32_t value) noexcept {
    set_u8(position, value >> 8);
    set_u8(position + 1, value);
  }

 private:
  std::span<uint8_t> out_;
  size_t size_ = 0;
};

}  // namespace gstack::core::nas
