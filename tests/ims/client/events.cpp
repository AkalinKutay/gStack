#include "tests/ims/client/events.h"

#include <fmt/format.h>

#include <chrono>
#include <type_traits>

namespace gstack::ims_client {
namespace {

std::string quoted(std::string_view text) {
  std::string out = "\"";
  for (const char c : text) {
    if (c == '"' || c == '\\') {
      out += '\\';
      out += c;
    } else if (static_cast<unsigned char>(c) < 0x20) {
      out += fmt::format("\\u{:04x}", static_cast<unsigned>(c));
    } else {
      out += c;
    }
  }
  return out += '"';
}

}  // namespace

void EventLog::emit(std::string_view name, std::initializer_list<Field> fields) const {
  const std::chrono::duration<double> elapsed = timers_.now() - start_;
  std::string line = fmt::format(R"({{"t":{:.3f},"event":{})", elapsed.count(), quoted(name));
  for (const Field& field : fields) {
    line += fmt::format(",{}:", quoted(field.key));
    std::visit(
        [&line](const auto& value) {
          using T = std::decay_t<decltype(value)>;
          if constexpr (std::is_same_v<T, std::string>) {
            line += quoted(value);
          } else if constexpr (std::is_same_v<T, std::vector<std::string>>) {
            line += '[';
            for (const std::string& item : value) {
              if (line.back() != '[') line += ',';
              line += quoted(item);
            }
            line += ']';
          } else if constexpr (std::is_same_v<T, double>) {
            line += fmt::format("{:.3f}", value);
          } else {
            line += fmt::format("{}", value);
          }
        },
        field.value);
  }
  sink_(name, line + '}');
}

}  // namespace gstack::ims_client
