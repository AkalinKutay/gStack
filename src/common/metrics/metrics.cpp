#include "common/metrics/metrics.h"

#include <array>
#include <charconv>
#include <cmath>

#include "common/metrics/registry.h"

namespace gstack::metrics {
namespace {

template <class T>
T& find_or_create(detail::Family<T> detail::Registry::*family, std::string_view name,
                  std::string_view label) {
  detail::Registry& registry = detail::Registry::instance();
  const std::lock_guard lock(registry.mutex);
  std::unique_ptr<T>& object = (registry.*family)[std::string(name)][std::string(label)];
  if (object == nullptr) {
    object = std::make_unique<T>();
  }
  return *object;
}

template <class T>
void append_number(std::string& out, T value) {
  std::array<char, 32> digits{};  // 24 are the most a double needs
  const auto end = std::to_chars(digits.data(), digits.data() + digits.size(), value).ptr;
  out.append(digits.data(), end);
}

void append_string(std::string& out, std::string_view text) {
  constexpr std::string_view kHex = "0123456789abcdef";
  out += '"';
  for (const char c : text) {
    const auto code = static_cast<unsigned char>(c);
    if (c == '"' || c == '\\') {
      out += '\\';
      out += c;
    } else if (code < 0x20) {
      out += "\\u00";
      out += kHex[code >> 4];
      out += kHex[code & 15];
    } else {
      out += c;
    }
  }
  out += '"';
}

void append_value(std::string& out, const Counter& counter) { append_number(out, counter.value()); }

void append_value(std::string& out, const Gauge& gauge) {
  const double value = gauge.value();
  if (std::isfinite(value)) {
    append_number(out, value);
  } else {
    out += "null";  // JSON has neither infinities nor NaN
  }
}

void append_value(std::string& out, const Histogram& histogram) {
  const Histogram::Snapshot snapshot = histogram.snapshot();
  out += "{\"count\":";
  append_number(out, snapshot.count);
  out += ",\"sum\":";
  append_number(out, snapshot.sum);
  out += ",\"max\":";
  append_number(out, snapshot.max);
  out += ",\"buckets\":[";
  const char* separator = "";
  for (size_t i = 0; i < Histogram::kBuckets; ++i) {
    if (snapshot.buckets[i] != 0) {
      out += separator;
      out += '[';
      append_number(out, Histogram::upper_bound(i));
      out += ',';
      append_number(out, snapshot.buckets[i]);
      out += ']';
      separator = ",";
    }
  }
  out += "]}";
}

template <class T>
void append_family(std::string& out, std::string_view key, const detail::Family<T>& family) {
  out += ',';
  append_string(out, key);
  out += ":{";
  const char* name_separator = "";
  for (const auto& [name, objects] : family) {
    out += name_separator;
    name_separator = ",";
    append_string(out, name);
    out += ":{";
    const char* label_separator = "";
    for (const auto& [label, object] : objects) {
      out += label_separator;
      label_separator = ",";
      append_string(out, label);
      out += ':';
      append_value(out, *object);
    }
    out += '}';
  }
  out += '}';
}

}  // namespace

uint64_t Counter::value() const noexcept {
  uint64_t sum = 0;
  for (const Cell& cell : cells_) {
    sum += cell.value.load(std::memory_order_relaxed);
  }
  return sum;
}

Histogram::Snapshot Histogram::snapshot() const noexcept {
  Snapshot total;
  for (const Cells& cells : cells_) {
    for (size_t i = 0; i < kBuckets; ++i) {
      const uint64_t n = cells.buckets[i].load(std::memory_order_relaxed);
      total.buckets[i] += n;
      total.count += n;
    }
    total.sum += cells.sum.load(std::memory_order_relaxed);
    total.max = std::max(total.max, cells.max.load(std::memory_order_relaxed));
  }
  return total;
}

Counter& counter(std::string_view name, std::string_view label) {
  return find_or_create(&detail::Registry::counters, name, label);
}
Gauge& gauge(std::string_view name, std::string_view label) {
  return find_or_create(&detail::Registry::gauges, name, label);
}
Histogram& histogram(std::string_view name, std::string_view label) {
  return find_or_create(&detail::Registry::histograms, name, label);
}

detail::Registry& detail::Registry::instance() {
  static Registry& registry = *new Registry;
  return registry;
}

std::string detail::to_json(Registry& registry, int64_t unix_ms) {
  const std::lock_guard lock(registry.mutex);
  std::string line = "{\"time_ms\":";
  append_number(line, unix_ms);
  append_family(line, "counters", registry.counters);
  append_family(line, "gauges", registry.gauges);
  append_family(line, "histograms", registry.histograms);
  line += "}\n";
  return line;
}

}  // namespace gstack::metrics
