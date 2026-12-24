#include "common/config/config.h"

#include "common/trace/trace.h"

namespace gstack::trace {

void bind(ConfigNode& node, Config& config) {
  node.optional("dir", config.dir);
  node.optional("ring_mib", config.ring_mib, {1, kMaxRingMib});
  node.optional("dump_ms", config.dump_ms, {1, 60'000});
  node.optional("min_dump_interval_s", config.min_dump_interval_s, {0, 86'400});
}

}  // namespace gstack::trace
