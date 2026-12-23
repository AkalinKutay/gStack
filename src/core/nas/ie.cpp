#include "core/nas/ie.h"

namespace gstack::core::nas {
namespace {

constexpr bool is_digit(char c) noexcept { return c >= '0' && c <= '9'; }
constexpr bool is_letter_or_digit(char c) noexcept {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || is_digit(c);
}

using std::chrono::seconds;

// A GPRS timer: unit in bits 6 to 8, value in bits 1 to 5
template <size_t N>
uint8_t timer_at_most(const std::array<std::pair<uint8_t, seconds>, N>& units,
                      seconds limit) noexcept {
  uint8_t best = 0;
  seconds longest{-1};
  for (const auto& [unit, step] : units) {
    const auto count = std::clamp<seconds::rep>(limit / step, 0, 31);
    if (step * count > longest) {
      longest = step * count;
      best = static_cast<uint8_t>(unit << 5 | static_cast<uint8_t>(count));
    }
  }
  return best;
}

}  // namespace

std::optional<Dnn> Dnn::from(std::string_view name) noexcept {
  char previous = '.';
  size_t label = 0;
  Dnn out;
  for (const char c : name) {
    const bool valid = c == '.'   ? is_letter_or_digit(previous)
                       : c == '-' ? previous != '.'
                                  : is_letter_or_digit(c);
    label = c == '.' ? 0 : label + 1;
    const bool upper = c >= 'A' && c <= 'Z';
    if (!valid || label > 63 || !out.name.try_push_back(upper ? static_cast<char>(c + 32) : c)) {
      return std::nullopt;
    }
    previous = c;
  }
  if (!is_letter_or_digit(previous)) {
    return std::nullopt;
  }
  return out;
}

GprsTimer GprsTimer::at_most(seconds limit) noexcept {
  static constexpr std::array<std::pair<uint8_t, seconds>, 3> kUnits = {
      {{0, seconds{2}}, {1, seconds{60}}, {2, seconds{360}}}};
  return {timer_at_most(kUnits, limit)};
}

std::optional<seconds> GprsTimer::duration() const noexcept {
  const seconds::rep count = octet & 0x1F;
  switch (octet >> 5) {
    case 0:
      return seconds{2 * count};
    case 2:
      return seconds{360 * count};
    case 7:
      return std::nullopt;
    default:
      return seconds{60 * count};
  }
}

GprsTimer3 GprsTimer3::at_most(seconds limit) noexcept {
  static constexpr std::array<std::pair<uint8_t, seconds>, 6> kUnits = {{{3, seconds{2}},
                                                                         {4, seconds{30}},
                                                                         {5, seconds{60}},
                                                                         {0, seconds{600}},
                                                                         {1, seconds{3600}},
                                                                         {2, seconds{36000}}}};
  return {timer_at_most(kUnits, limit)};
}

std::optional<seconds> GprsTimer3::duration() const noexcept {
  constexpr std::array<seconds::rep, 7> kStep = {600, 3600, 36000, 2, 30, 60, 1152000};
  const unsigned unit = octet >> 5;
  if (unit >= kStep.size()) {
    return std::nullopt;
  }
  return seconds{kStep[unit] * (octet & 0x1F)};
}

std::optional<Plmn> Plmn::from(const PlmnId& id) noexcept {
  if (id.mcc.size() != 3 || id.mnc.size() < 2 || id.mnc.size() > 3 ||
      !std::all_of(id.mcc.begin(), id.mcc.end(), is_digit) ||
      !std::all_of(id.mnc.begin(), id.mnc.end(), is_digit)) {
    return std::nullopt;
  }
  const auto pair = [](unsigned low, unsigned high) {
    return static_cast<uint8_t>(low | high << 4);
  };
  const auto digit = [](char c) { return static_cast<unsigned>(c - '0'); };
  const unsigned mnc3 = id.mnc.size() == 3 ? digit(id.mnc[2]) : 0xF;
  return Plmn{{pair(digit(id.mcc[0]), digit(id.mcc[1])), pair(digit(id.mcc[2]), mnc3),
               pair(digit(id.mnc[0]), digit(id.mnc[1]))}};
}

std::optional<PlmnId> Plmn::id() const {
  const unsigned a = bcd[0], b = bcd[1], c = bcd[2];
  const std::array<unsigned, 6> digits = {a & 0xF, a >> 4, b & 0xF, c & 0xF, c >> 4, b >> 4};
  const bool two_digit_mnc = digits[5] == 0xF;
  PlmnId out;
  for (size_t i = 0; i < (two_digit_mnc ? 5U : 6U); ++i) {
    if (digits[i] > 9) {
      return std::nullopt;
    }
    (i < 3 ? out.mcc : out.mnc).push_back(static_cast<char>('0' + digits[i]));
  }
  return out;
}

bool Tai::deleted() const noexcept { return tac == 0 || tac == 0xFFFFFE || !plmn.id(); }

Suci SuciIdentity::copy() const {
  return {home.id().value_or(PlmnId{}), std::string(routing_indicator.view()), scheme, key_id,
          Bytes(output.begin(), output.end())};
}

}  // namespace gstack::core::nas
