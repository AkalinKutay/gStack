#include "common/rt/cpu_list.h"

#include <charconv>
#include <cstddef>

namespace gstack::rt {

std::string format_cpu_list(const CpuSet& cpus) {
  std::string text;
  for (size_t first = 0; first < cpus.size(); ++first) {
    if (!cpus[first]) {
      continue;
    }
    size_t last = first;
    while (last + 1 < cpus.size() && cpus[last + 1]) {
      ++last;
    }
    if (!text.empty()) {
      text += ',';
    }
    text += std::to_string(first);
    if (last != first) {
      text += '-' + std::to_string(last);
    }
    first = last;
  }
  return text;
}

std::optional<CpuSet> parse_cpu_list(std::string_view text) {
  CpuSet cpus;
  if (text.empty()) {
    return cpus;
  }
  const char* at = text.data();
  const char* const end = at + text.size();
  const auto number = [&](size_t& value) {
    const auto [next, error] = std::from_chars(at, end, value);
    at = next;
    return error == std::errc() && value < cpus.size();
  };
  for (;;) {
    size_t first = 0;
    if (!number(first)) {
      return std::nullopt;
    }
    size_t last = first;
    if (at != end && *at == '-') {
      ++at;
      if (!number(last) || last < first) {
        return std::nullopt;
      }
    }
    for (size_t cpu = first; cpu <= last; ++cpu) {
      cpus.set(cpu);
    }
    if (at == end) {
      return cpus;
    }
    if (*at++ != ',') {
      return std::nullopt;
    }
  }
}

}  // namespace gstack::rt
