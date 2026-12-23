#include "core/security/api.h"
#include "core/security/ecies.h"

namespace gstack::core {

namespace {

// TS 23.003 V17.11.0 2.2
constexpr size_t kMaxImsi = 15;

bool is_number(std::string_view text, size_t min, size_t max) {
  return text.size() >= min && text.size() <= max &&
         std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// Digit 1 is in bits 1 to 4, and 0xF follows an odd last digit: TS 33.501 V17.16.0 C.3.1, TS 24.501
// V17.18.1 figure 9.11.3.4.3a.
std::optional<std::string> msin_digits(BytesView packed) {
  std::string digits;
  for (size_t i = 0; i < packed.size(); ++i) {
    const auto first = static_cast<uint8_t>(packed[i] & 0x0F);
    const auto second = static_cast<uint8_t>(packed[i] >> 4);
    const bool odd_end = second == 0x0F && i + 1 == packed.size();
    if (first > 9 || (second > 9 && !odd_end)) {
      return std::nullopt;
    }
    digits += static_cast<char>('0' + first);
    if (!odd_end) {
      digits += static_cast<char>('0' + second);
    }
  }
  return digits;
}

Result<Bytes> decrypt(const Suci& suci, std::span<const HomeNetworkKey> keys) {
  const auto key = std::find_if(keys.begin(), keys.end(), [&](const HomeNetworkKey& candidate) {
    return candidate.key_id == suci.key_id && candidate.scheme == suci.scheme;
  });
  const auto profile = static_cast<security::EciesProfile>(suci.scheme);
  if (key == keys.end() ||
      (profile != security::EciesProfile::a && profile != security::EciesProfile::b)) {
    return Error{Errc::not_found, "no home network key with the id and scheme of the SUCI"};
  }
  return security::ecies_decrypt(profile, key->private_key, suci.output);
}

}  // namespace

Result<Supi> deconceal(const Suci& suci, std::span<const HomeNetworkKey> keys) {
  constexpr uint8_t kNullScheme = 0;
  const Result<Bytes> msin =
      suci.scheme == kNullScheme ? Result<Bytes>(suci.output) : decrypt(suci, keys);
  if (!msin) {
    return msin.error();
  }
  const std::optional<std::string> digits = msin_digits(msin.value());
  if (!digits || digits->empty() || !is_number(suci.home.mcc, 3, 3) ||
      !is_number(suci.home.mnc, 2, 3)) {
    return Error{Errc::parse_error, "the SUCI does not hold an IMSI"};
  }
  Supi supi{suci.home.mcc + suci.home.mnc + *digits};
  if (supi.imsi.size() > kMaxImsi) {
    return Error{Errc::parse_error, "the IMSI in the SUCI is too long"};
  }
  return supi;
}

}  // namespace gstack::core
