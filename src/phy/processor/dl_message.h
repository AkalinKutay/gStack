#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "common/buffer/buffer_ptr.h"
#include "common/rt/rt_path.h"
#include "phy/api/messages.h"
#include "phy/api/rings.h"

namespace gstack::phy {

// An element of phy_dl. The rights to its TBs belong to the object from take() to release(),
// whatever becomes of the message: each of them is dropped exactly once (phy.md 6.1).
class DlMessage {
 public:
  // Replaces the last message; false: the ring is empty.
  [[nodiscard]] GSTACK_RT bool take(PhyDlRing& ring) noexcept;
  GSTACK_RT void release() noexcept;

  const DlSlotRequest& request() const noexcept { return request_; }
  // The bytes of tx_data.tbs[i]; empty without a block or if they are not all inside of it.
  GSTACK_RT std::span<const uint8_t> tb(size_t i) const noexcept;

 private:
  DlSlotRequest request_{};
  std::array<BufferPtr, kMaxPdsch> tbs_;
};

// The lists of a message carry their length, and a wrong one must not lead beyond the message.
// False: a list is longer than its type allows.
[[nodiscard]] GSTACK_RT bool has_valid_lists(const DlTtiRequest& request) noexcept;
[[nodiscard]] GSTACK_RT bool has_valid_lists(const UlDciRequest& request) noexcept;
[[nodiscard]] GSTACK_RT inline bool has_valid_lists(const TxDataRequest& request) noexcept {
  return request.tbs.size() <= request.tbs.capacity();
}

// Symbols in which the PDUs ask for a signal, as a set mask; has_valid_lists() holds. The SS/PBCH
// blocks and the periodic CSI-RS do not come from the message.
[[nodiscard]] GSTACK_RT uint16_t requested_symbols(const DlTtiRequest& request) noexcept;
[[nodiscard]] GSTACK_RT uint16_t requested_symbols(const UlDciRequest& request) noexcept;

}  // namespace gstack::phy
