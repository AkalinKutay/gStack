#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <unordered_set>

#include "core/types.h"

namespace gstack::core::smf {

struct Ipv4Subnet {
  Ipv4 address;  // any address of the subnet
  uint8_t prefix_length = 0;
};

// UE addresses of one DNN (core-network.md 6.5). An address that is released goes to the end of the
// queue: until its turn comes, nobody else gets the traffic or the IPsec associations of its old
// owner.
class Ipv4Pool {
 public:
  // The network and broadcast address and `gateway`, the address of the TUN device, stay out.
  // allocate() never gives one of `static_addresses`. The prefix length is 8 to 30.
  Ipv4Pool(Ipv4Subnet subnet, Ipv4 gateway, std::span<const Ipv4> static_addresses = {});

  std::optional<Ipv4> allocate();  // empty: all addresses are in use
  // An address from the subscription. One that the constructor did not get, because the subscriber
  // is newer than the pool, is not given to anybody else from the first request on.
  // out_of_range: not an address of the pool; no_resource: in use
  Result<void> allocate_static(Ipv4 address);
  void release(Ipv4 address);

  size_t in_use() const noexcept { return in_use_.size(); }

 private:
  const uint32_t broadcast_;
  const uint32_t first_;
  const uint32_t gateway_;
  uint32_t next_unused_;           // no address from here on was allocated by allocate()
  std::deque<uint32_t> released_;  // oldest first
  std::unordered_set<uint32_t> in_use_;
  std::unordered_set<uint32_t> static_;
};

}  // namespace gstack::core::smf
