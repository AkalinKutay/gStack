#include "common/log/config_log.h"

#include <fmt/format.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string_view>
#include <utility>

#include "common/log/log.h"

namespace gstack::log {

void bind(ConfigNode& node, Config& config) {
  constexpr std::array<std::pair<std::string_view, Module>, detail::kModules> kModuleKeys = {{
      {"common", Module::common},
      {"radio", Module::radio},
      {"phy", Module::phy},
      {"mac", Module::mac},
      {"rlc", Module::rlc},
      {"pdcp", Module::pdcp},
      {"rrc", Module::rrc},
      {"ngap", Module::ngap},
      {"gnb", Module::gnb},
      {"core", Module::core},
  }};
  const std::initializer_list<std::pair<std::string_view, Level>> level_names = {
      {"trace", Level::trace}, {"debug", Level::debug}, {"info", Level::info},
      {"warn", Level::warn},   {"error", Level::error}, {"fatal", Level::fatal},
  };

  node.optional("path", config.path);
  node.optional("console", config.console);
  uint64_t rotate_mib = config.rotate_bytes >> 20;
  node.optional("rotate_mib", rotate_mib, {0, uint64_t{1} << 20});
  config.rotate_bytes = rotate_mib << 20;
  node.optional("keep_files", config.keep_files, {0, 1000});

  Level level = Level::info;
  node.choice("level", level, level_names);
  config.levels = detail::all_modules(level);
  ConfigNode levels = node.child("levels");
  for (const auto& [key, module] : kModuleKeys) {
    levels.choice(key, config.levels[static_cast<size_t>(module)], level_names);
  }
}

void log_config(std::string_view file, std::span<const ConfigEntry> entries) {
  for (const ConfigEntry& entry : entries) {
    // Not GSTACK_LOG: a long value would be cut, a long file would overflow the ring.
    detail::submit(Module::common, Level::info,
                   fmt::format("config {} key={} value={} source={}", file, entry.path, entry.value,
                               entry.from_file ? "file" : "default"));
  }
}

}  // namespace gstack::log
