#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

#include "common/types.h"

namespace gstack {

enum class Errc : uint8_t {
  invalid_argument,
  out_of_range,
  parse_error,
  unsupported,
  not_found,
  invalid_state,
  no_memory,
  no_resource,
  permission_denied,
  io_error,
  timeout,
  internal
};

struct Error {
  Errc code;
  std::string message;  // English; left empty on the RT path, where it must not allocate
};

namespace detail {
// Numbers, enums and pointers that a bool parameter accepts silently.
template <class U, class T>
concept BecomesBool = std::is_same_v<T, bool> && std::is_scalar_v<std::decay_t<U>> &&
    !std::is_same_v<std::decay_t<U>, bool>;
}  // namespace detail

// std::expected is missing in the standard library of g++ 11 (platform.md 4.8).
template <class T>
class [[nodiscard]] Result {
  static_assert(!std::is_reference_v<T> && !std::is_same_v<std::remove_cv_t<T>, Error>);

 public:
  // NOLINTNEXTLINE(google-explicit-constructor)
  Result(T value) noexcept(std::is_nothrow_move_constructible_v<T>)
      : state_(std::in_place_index<0>, std::move(value)) {}
  // NOLINTNEXTLINE(google-explicit-constructor)
  Result(Error error) noexcept : state_(std::in_place_index<1>, std::move(error)) {}
  // Result<bool> f() { return "text"; } would convert the pointer to true.
  template <detail::BecomesBool<T> U>
  Result(const U&) = delete;

  explicit operator bool() const noexcept { return state_.index() == 0; }

  T& value() & noexcept { return *checked<0>(state_); }
  const T& value() const& noexcept { return *checked<0>(state_); }
  T&& value() && noexcept { return std::move(*checked<0>(state_)); }
  const Error& error() const noexcept { return *checked<1>(state_); }

 private:
  template <size_t I, class State>
  static auto* checked(State& state) noexcept {
    auto* alternative = std::get_if<I>(&state);
    if constexpr (I == 0) {
      GSTACK_ASSERT(alternative != nullptr && "Result holds a value");
    } else {
      GSTACK_ASSERT(alternative != nullptr && "Result holds an error");
    }
    return alternative;
  }

  std::variant<T, Error> state_;
};

template <>
class [[nodiscard]] Result<void> {
 public:
  Result() noexcept = default;
  // NOLINTNEXTLINE(google-explicit-constructor)
  Result(Error error) noexcept : error_(std::move(error)) {}

  explicit operator bool() const noexcept { return !error_.has_value(); }
  const Error& error() const noexcept {
    GSTACK_ASSERT(error_.has_value() && "Result holds an error");
    return *error_;
  }

 private:
  std::optional<Error> error_;
};

}  // namespace gstack
