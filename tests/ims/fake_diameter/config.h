#pragma once

#include <string>
#include <vector>

#include "common/result.h"
#include "tests/ims/fake_diameter/server.h"

namespace gstack::fake_diameter {

struct ProgramConfig {
  Server::Config server;
  std::vector<Subscriber> subscribers;
};

// The keys are shown in example.yaml. Unknown keys are an error.
Result<ProgramConfig> parse_config(const std::string& yaml);
Result<ProgramConfig> load_config(const std::string& path);

}  // namespace gstack::fake_diameter
