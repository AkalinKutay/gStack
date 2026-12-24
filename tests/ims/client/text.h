#pragma once

#include <charconv>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace gstack::ims_client {

bool iequals(std::string_view a, std::string_view b) noexcept;
std::string_view trim(std::string_view text) noexcept;

// Splits at separators that are outside quotes and angle brackets, as SIP lists and parameters need
// it. Parts are trimmed and empty parts are left out.
std::vector<std::string_view> split(std::string_view text, char separator);

// The part of the text before the first separator; the text keeps what follows it.
std::string_view take_until(std::string_view& text, char separator) noexcept;

struct Param {
  std::string name;
  std::string value;  // without quotes; empty if the parameter has none
};

// "a=1;b;c="x"" as used in SIP headers and URIs, with the given separator.
std::vector<Param> parse_params(std::string_view text, char separator);
const std::string* find_param(const std::vector<Param>& params, std::string_view name) noexcept;

template <class T>
std::optional<T> parse_number(std::string_view text, int base = 10) noexcept {
  T value{};
  const char* end = text.data() + text.size();
  const auto [stop, error] = std::from_chars(text.data(), end, value, base);
  if (text.empty() || error != std::errc{} || stop != end) return std::nullopt;
  return value;
}

std::string to_hex(std::span<const uint8_t> bytes);
bool from_hex(std::string_view text, std::span<uint8_t> out) noexcept;  // the length must match

std::string to_base64(std::span<const uint8_t> bytes);
std::optional<std::vector<uint8_t>> from_base64(std::string_view text);

void random_bytes(std::span<uint8_t> out);
uint32_t random_u32();
std::string random_token();  // 16 hexadecimal digits

}  // namespace gstack::ims_client
