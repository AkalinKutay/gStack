#pragma once

#include <span>
#include <string_view>

#include "common/config/config.h"

namespace gstack::log {

// Writes the configuration in force (ConfigNode::effective()), one info message per key:
//   config <file> key=<path> value=<value> source=file|default
// Call it once per file, after finish() and init().
void log_config(std::string_view file, std::span<const ConfigEntry> entries);

}  // namespace gstack::log
