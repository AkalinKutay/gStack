#include "tools/subscriber/arguments.h"

#include <arpa/inet.h>

#include <algorithm>
#include <array>
#include <charconv>

namespace gstack::tools {
namespace {

struct Known {
  std::string_view name;
  bool has_value;
};
constexpr std::array kKnown{
    Known{"--db", true},
    Known{"--key-file", true},
    Known{"--help", false},
    Known{"--supi", true},
    Known{"--keys", false},
    Known{"--algorithm", true},
    Known{"--tuak-iterations", true},
    Known{"--res-len", true},
    Known{"--amf-field", true},
    Known{"--sqn", true},
    Known{"--ue-ambr-dl", true},
    Known{"--ue-ambr-ul", true},
    Known{"--blocked", true},
    Known{"--slice", true},
    Known{"--dnn", true},
    Known{"--default", true},
    Known{"--ambr-dl", true},
    Known{"--ambr-ul", true},
    Known{"--5qi", true},
    Known{"--arp", true},
    Known{"--arp-can-preempt", true},
    Known{"--arp-preemptable", true},
    Known{"--up-integrity", true},
    Known{"--up-ciphering", true},
    Known{"--ipv4", true},
    Known{"--msisdn", true},
    Known{"--mnc-digits", true},
    Known{"--isim", false},
    Known{"--id", true},
    Known{"--profile", true},
};

// The whole text, without sign or prefix.
std::optional<uint64_t> to_number(std::string_view text, int base) {
  uint64_t value = 0;
  const char* const end = text.data() + text.size();
  const auto [next, error] = std::from_chars(text.data(), end, value, base);
  if (error != std::errc() || next != end) {
    return std::nullopt;
  }
  return value;
}

bool is_digits(std::string_view text) {
  return text.find_first_not_of("0123456789") == std::string_view::npos;
}

// APN Network Identifier, TS 23.003 V17.11.0 9.1 and 9.1.1; the same rules hold for a DNN (9A).
bool is_dnn(std::string_view text) {
  // Every label is coded with a length octet in front of it, at most 63 octets in all.
  if (text.size() + 1 > 63) {
    return false;
  }
  std::string name(text);
  std::transform(name.begin(), name.end(), name.begin(),
                 [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; });
  constexpr std::string_view kEnds = "abcdefghijklmnopqrstuvwxyz0123456789";
  std::string_view rest = name;
  std::string_view label;
  for (bool more = true; more;) {
    const size_t dot = rest.find('.');
    more = dot != std::string_view::npos;
    label = rest.substr(0, dot);
    rest.remove_prefix(more ? dot + 1 : rest.size());
    if (label.empty() || kEnds.find(label.front()) == std::string_view::npos ||
        kEnds.find(label.back()) == std::string_view::npos ||
        label.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") !=
            std::string_view::npos) {
      return false;
    }
  }
  constexpr std::array<std::string_view, 4> kReserved{"rac", "lac", "sgsn", "rnc"};
  const bool reserved =
      std::any_of(kReserved.begin(), kReserved.end(),
                  [&](std::string_view start) { return name.starts_with(start); });
  return !reserved && label != "gprs";
}

}  // namespace

Result<Arguments> Arguments::parse(int argc, const char* const* argv) {
  Arguments arguments;
  const auto wrong = [](int position, const char* what) {
    return Error{Errc::invalid_argument, "argument " + std::to_string(position) + ": " + what};
  };
  for (int i = 1; i < argc; ++i) {
    const std::string_view word = argv[i];
    if (!word.starts_with("-")) {
      arguments.command_ += (arguments.command_.empty() ? "" : " ") + std::string(word);
      continue;
    }
    const auto* const known = std::find_if(
        kKnown.begin(), kKnown.end(), [&](const Known& option) { return option.name == word; });
    if (known == kKnown.end()) {
      return wrong(i, "unknown option");
    }
    const bool twice = std::any_of(arguments.options_.begin(), arguments.options_.end(),
                                   [&](const Option& option) { return option.name == word; });
    if (twice) {
      return Error{Errc::invalid_argument, std::string(word) + ": given twice"};
    }
    Option option{known->name, ""};
    if (known->has_value) {
      if (++i == argc) {
        return Error{Errc::invalid_argument, std::string(word) + ": the value is missing"};
      }
      option.value = argv[i];
    }
    arguments.options_.push_back(option);
  }
  return arguments;
}

std::optional<std::string_view> Arguments::find(std::string_view name) {
  for (Option& option : options_) {
    if (option.name == name) {
      option.read = true;
      return option.value;
    }
  }
  return std::nullopt;
}

void Arguments::fail(std::string_view name, const std::string& reason) {
  if (!error_) {
    error_ = Error{Errc::invalid_argument, std::string(name) + ": " + reason};
  }
}

bool Arguments::flag(std::string_view name) { return find(name).has_value(); }

void Arguments::text(std::string_view name, std::string& out) {
  if (const auto value = find(name)) {
    out = *value;
  }
}

void Arguments::digits(std::string_view name, size_t min, size_t max, std::string& out) {
  const auto value = find(name);
  if (!value) {
    return;
  }
  if (value->size() < min || value->size() > max || !is_digits(*value)) {
    fail(name, "expected " + std::to_string(min) + " to " + std::to_string(max) + " digits");
    return;
  }
  out = *value;
}

std::optional<uint64_t> Arguments::read_number(std::string_view name, uint64_t min, uint64_t max) {
  const auto text = find(name);
  if (!text) {
    return std::nullopt;
  }
  const std::optional<uint64_t> value = to_number(*text, 10);
  if (!value || *value < min || *value > max) {
    fail(name, "expected " + std::to_string(min) + " to " + std::to_string(max));
    return std::nullopt;
  }
  return value;
}

void Arguments::amf_field(std::string_view name, uint16_t& out) {
  const auto text = find(name);
  if (!text) {
    return;
  }
  const std::optional<uint64_t> value = to_number(*text, 16);
  if (text->size() != 4 || !value || *value < 0x8000) {
    fail(name, "expected 8000 to FFFF; the first bit is the separation bit");
    return;
  }
  out = static_cast<uint16_t>(*value);
}

void Arguments::yes_no(std::string_view name, bool& out) {
  choice<bool>(name, {{"yes", true}, {"no", false}}, out);
}

bool Arguments::slice(std::string_view name, core::SNssai& out) {
  const auto text = find(name);
  if (!text) {
    return false;
  }
  const size_t dash = text->find('-');
  const std::optional<uint64_t> sst = to_number(text->substr(0, dash), 10);
  std::optional<uint64_t> sd = core::SNssai::kNoSd;
  if (dash != std::string_view::npos) {
    const std::string_view digits = text->substr(dash + 1);
    sd = digits.size() == 6 ? to_number(digits, 16) : std::nullopt;
  }
  if (!sst || *sst > 255 || !sd) {
    fail(name, "expected SST or SST-SD, for example 1 or 1-0000AB");
    return true;
  }
  out = {static_cast<uint8_t>(*sst), static_cast<uint32_t>(*sd)};
  return true;
}

bool Arguments::dnn(std::string_view name, std::string& out) {
  const auto value = find(name);
  if (!value) {
    return false;
  }
  if (!is_dnn(*value)) {
    fail(name,
         "expected a DNN of TS 23.003 9.1.1: labels of letters, digits and \"-\", at most 62"
         " characters, not rac..., lac..., sgsn..., rnc... or ....gprs");
    return true;
  }
  out = *value;
  return true;
}

void Arguments::address(std::string_view name, std::optional<core::Ipv4>& out) {
  const auto value = find(name);
  if (!value) {
    return;
  }
  if (*value == "none") {
    out.reset();
    return;
  }
  in_addr address{};
  if (inet_pton(AF_INET, std::string(*value).c_str(), &address) != 1 ||
      address.s_addr == INADDR_ANY || address.s_addr == INADDR_BROADCAST) {
    fail(name, "expected the IPv4 address of a host, or none");
    return;
  }
  out = core::Ipv4{ntohl(address.s_addr)};
}

void Arguments::require(std::string_view name) {
  if (!find(name)) {
    fail(name, "missing");
  }
}

size_t Arguments::options_read() const noexcept {
  return static_cast<size_t>(std::count_if(options_.begin(), options_.end(),
                                           [](const Option& option) { return option.read; }));
}

Result<void> Arguments::finish() const {
  if (error_) {
    return *error_;
  }
  for (const Option& option : options_) {
    if (!option.read) {
      return Error{Errc::invalid_argument,
                   std::string(option.name) + ": not an option of this command"};
    }
  }
  return {};
}

std::string format_slice(const core::SNssai& snssai) {
  std::string text = std::to_string(snssai.sst);
  if (snssai.sd != core::SNssai::kNoSd) {
    std::array<char, 8> sd{};
    std::snprintf(sd.data(), sd.size(), "-%06X", snssai.sd & 0xFFFFFF);
    text += sd.data();
  }
  return text;
}

std::string format_address(core::Ipv4 address) {
  const in_addr raw{htonl(address.addr)};
  std::array<char, INET_ADDRSTRLEN> text{};
  return inet_ntop(AF_INET, &raw, text.data(), text.size());
}

}  // namespace gstack::tools
