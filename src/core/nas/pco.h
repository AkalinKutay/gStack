#pragma once

#include "core/nas/wire.h"

// Extended protocol configuration options, TS 24.008 V17.9.0 10.5.6.3 and 10.5.6.3A
namespace gstack::core::nas {

// Containers of table 10.5.154 that gStack uses
enum class PcoId : uint16_t {
  pcscf_ipv6 = 0x0001,
  ims_signalling_flag = 0x0002,
  dns_ipv6 = 0x0003,
  pcscf_ipv4 = 0x000C,
  dns_ipv4 = 0x000D,
  ipv4_link_mtu = 0x0010,
  pcscf_reselection_support = 0x0012
};
// A protocol or a container
struct PcoUnit {
  PcoId id{};
  Octets contents{};
  friend bool operator==(const PcoUnit&, const PcoUnit&) = default;
};

// The value of the element. The decoder has checked that it consists of whole units.
struct Pco {
  Octets contents{};
  friend bool operator==(const Pco&, const Pco&) = default;
};

// The coding of some units depends on the direction of the message.
class PcoReader {
 public:
  PcoReader(const Pco&, Direction) noexcept;
  bool next(PcoUnit&) noexcept;  // false: no more units
  bool ok() const noexcept { return in_.ok(); }

 private:
  Reader in_;
  Direction direction_;
};

// Writes the value of the element for Pco::contents and returns its size.
Result<size_t> encode_pco(std::span<const PcoUnit>, Direction, std::span<uint8_t> out);

}  // namespace gstack::core::nas
