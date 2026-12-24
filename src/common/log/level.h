#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <utility>

#include "common/rt/rt_path.h"

namespace gstack::log {

enum class Level : uint8_t { trace, debug, info, warn, error, fatal };
enum class Module : uint8_t { common, radio, phy, mac, rlc, pdcp, rrc, ngap, gnb, core, count_ };

namespace detail {

inline constexpr size_t kModules = static_cast<size_t>(Module::count_);

// Modules with code in SCHED_FIFO threads of the cell. The core network has one as well
// (core-upf), but its messages come from the control plane.
constexpr bool real_time(Module module) noexcept {
  switch (module) {
    case Module::radio:
    case Module::phy:
    case Module::mac:
    case Module::rlc:
    case Module::pdcp:
    case Module::gnb:
      return true;
    default:
      return false;
  }
}

constexpr bool compiled(Module module, Level level) noexcept {
  return GSTACK_LOG_RT_DEBUG != 0 || level >= Level::info || !real_time(module);
}

constexpr std::array<Level, kModules> all_modules(Level level) noexcept {
  std::array<Level, kModules> levels{};
  levels.fill(level);
  return levels;
}

template <size_t... I>
constexpr std::array<std::atomic<Level>, sizeof...(I)> info_levels(std::index_sequence<I...>) {
  return {((void)I, Level::info)...};
}
inline constinit std::array<std::atomic<Level>, kModules> levels =
    info_levels(std::make_index_sequence<kModules>{});

// relaxed: a new level may take effect at any time.
GSTACK_RT inline bool enabled(Module module, Level level) noexcept {
  return level >= levels[static_cast<size_t>(module)].load(std::memory_order_relaxed);
}

}  // namespace detail
}  // namespace gstack::log
