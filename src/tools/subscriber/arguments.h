#pragma once

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "common/result.h"
#include "core/types.h"

namespace gstack::tools {

// The command line: command words and "--name value" pairs in any order. The readers leave `out` as
// it is if the option is missing and keep the first error for finish(); they can be called again.
//
// No message repeats what was typed, except for the names of known options: it could be a key.
class Arguments {
 public:
  static Result<Arguments> parse(int argc, const char* const* argv);

  const std::string& command() const noexcept { return command_; }  // words with one space between

  bool flag(std::string_view name);
  void text(std::string_view name, std::string& out);
  void digits(std::string_view name, size_t min, size_t max, std::string& out);
  template <class T>
  void number(std::string_view name, uint64_t min, uint64_t max, T& out) {
    if (const std::optional<uint64_t> value = read_number(name, min, max)) {
      out = static_cast<T>(*value);
    }
  }
  void amf_field(std::string_view name, uint16_t& out);  // 4 hexadecimal digits
  void yes_no(std::string_view name, bool& out);
  bool slice(std::string_view name, core::SNssai& out);  // "SST" or "SST-SD"
  bool dnn(std::string_view name, std::string& out);
  void address(std::string_view name, std::optional<core::Ipv4>& out);  // or "none"
  template <class T>
  void choice(std::string_view name, std::initializer_list<std::pair<std::string_view, T>> choices,
              T& out) {
    const std::optional<std::string_view> value = find(name);
    if (!value) {
      return;
    }
    std::string expected;
    for (const auto& [word, result] : choices) {
      if (*value == word) {
        out = result;
        return;
      }
      expected += (expected.empty() ? "" : ", ") + std::string(word);
    }
    fail(name, "expected one of " + expected);
  }
  void require(std::string_view name);

  size_t options_read() const noexcept;
  // The first error, or an option that this command does not have.
  Result<void> finish() const;

 private:
  struct Option {
    std::string_view name, value;
    bool read = false;
  };
  std::optional<std::string_view> find(std::string_view name);
  std::optional<uint64_t> read_number(std::string_view name, uint64_t min, uint64_t max);
  void fail(std::string_view name, const std::string& reason);

  std::string command_;
  std::vector<Option> options_;
  std::optional<Error> error_;
};

std::string format_slice(const core::SNssai& snssai);
std::string format_address(core::Ipv4 address);

}  // namespace gstack::tools
