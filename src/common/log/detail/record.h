#pragma once

// How a message travels from GSTACK_LOG to the log thread: the caller copies the arguments as they
// are, the log thread formats them with the function that the macro stored for its place.

#include <fmt/core.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>

#include "common/log/level.h"
#include "common/rt/rt_path.h"

namespace gstack::log::detail {

// The complete list on purpose. Everything else does not compile: owners of memory and pointers,
// and above all the key types of common/crypto/secret.h.
template <class T>
concept Argument =
    std::is_arithmetic_v<T> || std::is_enum_v<T> || std::is_same_v<T, std::string_view>;

struct Record;

// One GSTACK_LOG in the source.
struct Site {
  Module module;
  Level level;
  std::string_view format;
  std::string (*text)(const Record&);  // the formatted message
};

inline constexpr uint32_t kNoSlot = UINT32_MAX;

struct Record {
  static constexpr size_t kPayloadBytes = 108;

  uint64_t ticks;
  const Site* site;
  uint32_t slot;  // slot_index() or kNoSlot
  std::array<std::byte, kPayloadBytes> payload;
};
static_assert(sizeof(Record) == 128 && std::is_trivially_copyable_v<Record>);

GSTACK_RT void push(Record& record) noexcept;  // sets ticks and slot

// Type of an argument in the record and for fmt; an enum is its number.
template <class T>
struct WireOf {
  using Type = T;
};
template <class T>
requires std::is_enum_v<T>
struct WireOf<T> {
  using Type = decltype(+std::underlying_type_t<T>{});
};
template <class T>
using Wire = typename WireOf<T>::Type;

// A text has at least its length byte.
template <class T>
inline constexpr size_t kMinBytes = sizeof(Wire<T>);
template <>
inline constexpr size_t kMinBytes<std::string_view> = 1;

template <class... Args>
class Message {
  static_assert((Argument<Args> && ...),
                "log arguments are numbers, bool, enums and std::string_view");
  static constexpr size_t kFixedBytes = (size_t{0} + ... + kMinBytes<Args>);
  static_assert(kFixedBytes <= Record::kPayloadBytes, "log arguments need more than 128 bytes");

 public:
  // The same text twice: fmt checks `checked` against the types while compiling, but 8.1.1 cannot
  // give it back in a constant expression.
  static constexpr Site site(Module module, Level level, std::string_view format,
                             fmt::format_string<Wire<Args>...> /*checked*/) noexcept {
    return {module, level, format, &text};
  }

  GSTACK_RT static void write(const Site& site, const Args&... args) noexcept {
    Record record;  // NOLINT(cppcoreguidelines-pro-type-member-init): the rest is never read
    record.site = &site;
    [[maybe_unused]] Writer writer{record.payload.data(), Record::kPayloadBytes - kFixedBytes};
    (writer.put(args), ...);
    push(record);
  }

 private:
  struct Writer {
    std::byte* at;
    size_t spare;  // bytes that texts may still take

    template <class T>
    GSTACK_RT void put(const T& value) noexcept {
      if constexpr (std::is_same_v<T, std::string_view>) {
        const size_t n = std::min(value.size(), spare);
        *at++ = static_cast<std::byte>(n);
        std::copy_n(value.data(), n, reinterpret_cast<char*>(at));
        if (n < value.size()) {
          std::fill_n(reinterpret_cast<char*>(at) + n - std::min<size_t>(n, 3),
                      std::min<size_t>(n, 3), '.');
        }
        at += n;
        spare -= n;
      } else {
        const auto wire = static_cast<Wire<T>>(value);
        std::memcpy(at, &wire, sizeof(wire));
        at += sizeof(wire);
      }
    }
  };

  struct Reader {
    const std::byte* at;

    template <class T>
    T get() noexcept {
      if constexpr (std::is_same_v<T, std::string_view>) {
        const auto n = static_cast<size_t>(*at++);
        const std::string_view text(reinterpret_cast<const char*>(at), n);
        at += n;
        return text;
      } else {
        T value;
        std::memcpy(&value, at, sizeof(value));
        at += sizeof(value);
        return value;
      }
    }
  };

  // vformat() is in the fmt library. vformat_to() of fmt 9 would compile the whole formatter into
  // every file that logs, and g++ 13 reports an array-bounds error in its floating-point part.
  static std::string text(const Record& record) {
    [[maybe_unused]] Reader reader{record.payload.data()};
    // Braces: the elements are read in this order.
    const std::tuple<Wire<Args>...> values{reader.template get<Wire<Args>>()...};
    const fmt::string_view format(record.site->format.data(), record.site->format.size());
    return std::apply(
        [&](const auto&... value) { return fmt::vformat(format, fmt::make_format_args(value...)); },
        values);
  }
};

// Only for decltype(): the message type for these arguments.
template <class... Args>
Message<Args...> message_of(const Args&...);

}  // namespace gstack::log::detail
