#include "common/config/config.h"

#include "common/metrics/metrics.h"

namespace gstack::metrics {

void bind(ConfigNode& node, Config& config) {
  node.optional("jsonl_path", config.jsonl_path);
  node.optional("socket_path", config.socket_path);
  node.optional("period_ms", config.period_ms, {1, 3'600'000});
}

}  // namespace gstack::metrics
