#pragma once

#include <cstdint>
#include <optional>

#include "common/result.h"

namespace gstack::ims_client {

// What tells the network namespace of the calling thread from the one of the machine.
struct NetworkNamespace {
  std::optional<uint64_t> own;      // number of the namespace
  std::optional<uint64_t> machine;  // the one of process 1; only a privileged process may read it
  bool in_child_user_namespace = false;
  bool owned_by_our_user_namespace = false;
};
NetworkNamespace read_network_namespace();

// Fails unless the namespace is certainly a separate one. Whoever changes XFRM asks first: SAs,
// policies or a flush in the machine's own namespace would hit its other connections.
Result<void> require_isolation(const NetworkNamespace& network);

}  // namespace gstack::ims_client
