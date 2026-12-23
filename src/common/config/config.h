#pragma once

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
    if (ConfigNode node = child(key); node.node_ != nullptr) node.value(out);
  }
  template <ConfigNumber T>
  void optional(std::string_view key, T& out, std::type_identity_t<Range<T>> range) {
    if (ConfigNode node = child(key); node.node_ != nullptr) node.value(out, range);
  }

  // The node itself, for elements of items().
  template <ConfigScalar T>
  void value(T& out) {
    if constexpr (ConfigNumber<T>) {
      value(out, Range<T>{});
    } else {
      read(out);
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
  }

  // Names for the values of an enum; a missing key keeps the value in out.
  template <class E>
  void choice(std::string_view key, E& out,
              std::initializer_list<std::pair<std::string_view, E>> options) {
    ConfigNode node = child(key);
    const std::string* text = node.node_ != nullptr ? node.text() : nullptr;
    if (text == nullptr) return;
    std::string names;
    for (const auto& [name, option] : options) {
      if (name == *text) {
        out = option;
        return;
      }
      names.append(names.empty() ? "" : ", ").append(name);
    }
    node.fail("expected one of: " + names + "; got '" + *text + "'");
  }

  // Reports a rule that a type and a range cannot express, e.g. between two keys. Only the first
  // problem of a node is kept.
  void fail(std::string_view reason);

  // Root only: every problem and every key that nobody read, one 'file:line: key.path: reason' per
  // line, in file order.
  Result<void> finish();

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
  static void find_unread(const Item& node, const std::string& path, std::vector<Problem>& out);

  std::shared_ptr<File> file_;
  Item* node_;  // nullptr: the file does not have it
  std::string path_;
  int line_;
  bool muted_;  // below a node whose error is already reported
};

}  // namespace gstack
