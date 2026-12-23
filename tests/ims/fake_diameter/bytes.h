#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gstack::fake_diameter {

using Bytes = std::vector<uint8_t>;
using ByteView = std::span<const uint8_t>;

std::string to_hex(ByteView bytes);
// Accepts upper and lower case; spaces between the digits are ignored.
std::optional<Bytes> from_hex(std::string_view text);

}  // namespace gstack::fake_diameter
