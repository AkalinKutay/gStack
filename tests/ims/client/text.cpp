#include "tests/ims/client/text.h"

#include <openssl/rand.h>

#include <algorithm>
#include <array>

#include "common/types.h"

namespace gstack::ims_client {
namespace {

constexpr std::string_view kBase64 =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

char to_lower(char c) noexcept {
  return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

}  // namespace

bool iequals(std::string_view a, std::string_view b) noexcept {
  return std::ranges::equal(a, b, {}, to_lower, to_lower);
}

std::string_view trim(std::string_view text) noexcept {
  constexpr std::string_view kSpace = " \t\r\n";
  const size_t begin = text.find_first_not_of(kSpace);
  if (begin == std::string_view::npos) return {};
  return text.substr(begin, text.find_last_not_of(kSpace) - begin + 1);
}

std::vector<std::string_view> split(std::string_view text, char separator) {
  std::vector<std::string_view> parts;
  size_t begin = 0;
  bool quoted = false;
  bool bracketed = false;
  for (size_t i = 0; i <= text.size(); ++i) {
    const char c = i < text.size() ? text[i] : separator;
    if (i < text.size() && quoted) {
      if (c == '\\') {
        ++i;
      } else if (c == '"') {
        quoted = false;
      }
      continue;
    }
    if (i == text.size() || (c == separator && !bracketed)) {
      const size_t end = std::min(i, text.size());
      if (const std::string_view part = trim(text.substr(begin, end - begin)); !part.empty()) {
        parts.push_back(part);
      }
      begin = i + 1;
    } else if (c == '"') {
      quoted = true;
    } else if (c == '<') {
      bracketed = true;
    } else if (c == '>') {
      bracketed = false;
    }
  }
  return parts;
}

std::string_view take_until(std::string_view& text, char separator) noexcept {
  const size_t end = text.find(separator);
  const std::string_view head = text.substr(0, end);
  text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
  return head;
}

std::vector<Param> parse_params(std::string_view text, char separator) {
  std::vector<Param> params;
  for (std::string_view value : split(text, separator)) {
    const std::string_view name = trim(take_until(value, '='));
    value = trim(value);
    if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
      value = value.substr(1, value.size() - 2);
    }
    params.push_back({std::string(name), std::string(value)});
  }
  return params;
}

const std::string* find_param(const std::vector<Param>& params, std::string_view name) noexcept {
  const auto it =
      std::ranges::find_if(params, [&](const Param& p) { return iequals(p.name, name); });
  return it == params.end() ? nullptr : &it->value;
}

std::string to_hex(std::span<const uint8_t> bytes) {
  constexpr std::string_view kDigits = "0123456789abcdef";
  std::string text;
  text.reserve(bytes.size() * 2);
  for (const uint8_t byte : bytes) {
    text.push_back(kDigits[byte >> 4]);
    text.push_back(kDigits[byte & 0xF]);
  }
  return text;
}

bool from_hex(std::string_view text, std::span<uint8_t> out) noexcept {
  if (text.size() != out.size() * 2) return false;
  for (size_t i = 0; i < out.size(); ++i) {
    const std::optional<uint8_t> byte = parse_number<uint8_t>(text.substr(i * 2, 2), 16);
    if (!byte) return false;
    out[i] = *byte;
  }
  return true;
}

std::string to_base64(std::span<const uint8_t> bytes) {
  std::string text;
  text.reserve((bytes.size() + 2) / 3 * 4);
  for (size_t i = 0; i < bytes.size(); i += 3) {
    const size_t count = std::min<size_t>(3, bytes.size() - i);
    uint32_t group = 0;
    for (size_t j = 0; j < 3; ++j) group = group << 8 | (j < count ? bytes[i + j] : 0U);
    for (size_t j = 0; j < 4; ++j) {
      text.push_back(j <= count ? kBase64[group >> (18 - 6 * j) & 0x3F] : '=');
    }
  }
  return text;
}

std::optional<std::vector<uint8_t>> from_base64(std::string_view text) {
  while (!text.empty() && text.back() == '=') text.remove_suffix(1);
  if (text.size() % 4 == 1) return std::nullopt;
  std::vector<uint8_t> bytes;
  bytes.reserve(text.size() * 3 / 4);
  uint32_t group = 0;
  unsigned bits = 0;
  for (const char c : text) {
    const size_t digit = kBase64.find(c);
    if (digit == std::string_view::npos) return std::nullopt;
    group = group << 6 | static_cast<uint32_t>(digit);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      bytes.push_back(static_cast<uint8_t>(group >> bits & 0xFF));
    }
  }
  return bytes;
}

void random_bytes(std::span<uint8_t> out) {
  GSTACK_ASSERT(RAND_bytes(out.data(), static_cast<int>(out.size())) == 1);
}

uint32_t random_u32() {
  std::array<uint8_t, 4> bytes{};
  random_bytes(bytes);
  uint32_t value = 0;
  for (const uint8_t byte : bytes) value = value << 8 | byte;
  return value;
}

std::string random_token() {
  std::array<uint8_t, 8> bytes{};
  random_bytes(bytes);
  return to_hex(bytes);
}

}  // namespace gstack::ims_client
