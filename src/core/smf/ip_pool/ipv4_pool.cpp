#include "core/smf/ip_pool/ipv4_pool.h"

namespace gstack::core::smf {
namespace {

constexpr uint32_t host_mask(uint8_t prefix_length) {
  GSTACK_ASSERT(prefix_length >= 8 && prefix_length <= 30 && "prefix length of the pool");
  return 0xFFFFFFFFU >> prefix_length;
}

}  // namespace

Ipv4Pool::Ipv4Pool(Ipv4Subnet subnet, Ipv4 gateway, std::span<const Ipv4> static_addresses)
    : broadcast_(subnet.address.addr | host_mask(subnet.prefix_length)),
      first_((subnet.address.addr & ~host_mask(subnet.prefix_length)) + 1),
      gateway_(gateway.addr),
      next_unused_(first_) {
  for (const Ipv4 address : static_addresses) {
    static_.insert(address.addr);
  }
}

std::optional<Ipv4> Ipv4Pool::allocate() {
  while (next_unused_ != broadcast_) {
    const uint32_t address = next_unused_++;
    if (address != gateway_ && !static_.contains(address)) {
      in_use_.insert(address);
      return Ipv4{address};
    }
  }
  while (!released_.empty()) {
    const uint32_t address = released_.front();
    released_.pop_front();
    if (!static_.contains(address)) {
      in_use_.insert(address);
      return Ipv4{address};
    }
  }
  return std::nullopt;
}

Result<void> Ipv4Pool::allocate_static(Ipv4 address) {
  if (address.addr < first_ || address.addr >= broadcast_ || address.addr == gateway_) {
    return Error{Errc::out_of_range, "static address outside of the pool"};
  }
  static_.insert(address.addr);
  if (!in_use_.insert(address.addr).second) {
    return Error{Errc::no_resource, "static address in use"};
  }
  return {};
}

void Ipv4Pool::release(Ipv4 address) {
  const size_t erased = in_use_.erase(address.addr);
  GSTACK_ASSERT(erased == 1 && "release of an address that is not in use");
  // allocate() would skip it, but the queue would grow with every session of its owner.
  if (!static_.contains(address.addr)) {
    released_.push_back(address.addr);
  }
}

}  // namespace gstack::core::smf
