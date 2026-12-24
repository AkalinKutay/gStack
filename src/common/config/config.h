#pragma once

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "common/result.h"

namespace gstack {

template <class T>
concept ConfigNumber = std::is_arithmetic_v<T> && !std::is_same_v<T, bool>;
template <class T>
concept ConfigScalar = ConfigNumber<T> || std::is_same_v<T, bool> || std::is_same_v<T, std::string>;

template <ConfigNumber T>
struct Range {  // both ends included
  T min = std::numeric_limits<T>::lowest(), max = std::numeric_limits<T>::max();
};

// One key that was read, with the value in force.
struct ConfigEntry {
  std::string path, value;  // value: "***" for a secret key
  bool from_file;           // false: the default
};

// One place in a YAML file. Each module maps its part of the file with a function
//   void bind(ConfigNode&, ModuleConfig&);
// Problems are collected, not returned: the file is valid only if finish() on the root succeeds.
// Reading a bad value leaves the output unchanged. Copies refer to the same file.
class ConfigNode {
 public:
  // Fails if the file cannot be read or is not YAML; all other problems are left to finish().
  static Result<ConfigNode> load(const std::string& path);

  // A missing or empty section reads as one without keys, so its required keys report the error.
  ConfigNode child(std::string_view key);

  // Whether the file has the key, with a value or without. Neither a read nor a problem.
  bool has(std::string_view key) const;

  // Elements of a list in order; empty if the key is missing.
  std::vector<ConfigNode> items();

  template <ConfigScalar T>
  void required(std::string_view key, T& out) {
    child(key).value(out);
  }
  template <ConfigNumber T>
  void required(std::string_view key, T& out, std::type_identity_t<Range<T>> range) {
    child(key).value(out, range);
  }

  // The value already in out is the default.
  template <ConfigScalar T>
  void optional(std::string_view key, T& out) {
    if (ConfigNode node = child(key); node.node_ != nullptr) {
      node.value(out);
    } else {
      node.record(out);
    }
  }
  template <ConfigNumber T>
  void optional(std::string_view key, T& out, std::type_identity_t<Range<T>> range) {
    if (ConfigNode node = child(key); node.node_ != nullptr) {
      node.value(out, range);
    } else {
      node.record(out);
    }
  }

  // The node itself, for elements of items().
  template <ConfigScalar T>
  void value(T& out) {
    if constexpr (ConfigNumber<T>) {
      value(out, Range<T>{});
    } else {
      read(out);
      record(out);
    }
  }
  template <ConfigNumber T>
  void value(T& out, std::type_identity_t<Range<T>> range) {
    if constexpr (std::is_integral_v<T>) {
      using Wide = std::conditional_t<std::is_signed_v<T>, int64_t, uint64_t>;
      Wide wide = 0;
      if (read(wide, Wide{range.min}, Wide{range.max})) out = static_cast<T>(wide);
    } else {
      read(out, range.min, range.max);
    }
    record(out);
  }

  // Names for the values of an enum; a missing key keeps the value in out.
  template <class E>
  void choice(std::string_view key, E& out,
              std::initializer_list<std::pair<std::string_view, E>> options) {
    ConfigNode node = child(key);
    if (node.node_ == nullptr) {
      const auto* const it = std::find_if(options.begin(), options.end(),
                                          [&](const auto& option) { return option.second == out; });
      node.record_text(it != options.end() ? std::string(it->first) : "unset");
      return;
    }
    const std::string* text = node.text();
    if (text == nullptr) return;
    std::string names;
    for (const auto& [name, option] : options) {
      if (name == *text) {
        out = option;
        node.record_text(*text);
        return;
      }
      names.append(names.empty() ? "" : ", ").append(name);
    }
    node.report("expected one of: " + names + "; got '" + node.shown() + "'");
  }

  // Reports a rule that a type and a range cannot express, e.g. between two keys. Only the first
  // problem of a node is kept.
  void fail(std::string_view reason);

  // Root only: every problem and every key that nobody read, one 'file:line: key.path: reason' per
  // line, in file order.
  Result<void> finish();

  // Hides the value of the key and of everything below it: effective() and the problems show "***"
  // instead. Call it before the key is read. fail() hides the value of its own node only; a reason
  // must not contain the value of another secret key.
  void secret(std::string_view key);

  // Root only, after finish() succeeded: every key that was read, once, in the order of the first
  // read. A choice whose default has no name is "unset".
  std::vector<ConfigEntry> effective() const;

 private:
  struct Item;
  struct Problem;
  struct File;
  class Builder;

  ConfigNode(std::shared_ptr<File> file, Item* node, std::string path, int line, bool muted);

  const std::string* text();  // nullptr: not a scalar, reported
  const std::string* number_text(std::string_view expected);
  void read(std::string& out);
  void read(bool& out);
  bool read(int64_t& out, int64_t min, int64_t max);
  bool read(uint64_t& out, uint64_t min, uint64_t max);
  bool read(float& out, float min, float max);
  bool read(double& out, double min, double max);
  bool read(long double& out, long double min, long double max);
  template <class T>
  bool read_integer(T& out, T min, T max);
  template <class T>
  bool read_real(T& out, T min, T max);
  void mistyped(std::string_view expected);
  void report(std::string_view reason);

  bool is_secret() const;
  std::string shown() const;     // the text of a scalar for a message
  std::string describe() const;  // what the node is, for a message
  template <ConfigScalar T>
  void record(const T& value) {
    if constexpr (std::is_same_v<T, std::string>) {
      record_text(value);
    } else if constexpr (std::is_same_v<T, bool>) {
      record_text(value ? "true" : "false");
    } else if constexpr (std::is_integral_v<T>) {
      record_text(std::to_string(value));
    } else {
      record_text(format_real(value));
    }
  }
  void record_text(std::string value);
  static std::string format_real(float value);
  static std::string format_real(double value);
  static std::string format_real(long double value);
  static void find_unread(const Item& node, const std::string& path, std::vector<Problem>& out);

  std::shared_ptr<File> file_;
  Item* node_;  // nullptr: the file does not have it
  std::string path_;
  int line_;
  bool muted_;  // below a node whose error is already reported
};

}  // namespace gstack
