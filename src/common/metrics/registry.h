#pragma once

#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

#include "common/metrics/metrics.h"

namespace gstack::metrics::detail {

// name -> label -> object
template <class T>
using Family =
    std::map<std::string, std::map<std::string, std::unique_ptr<T>, std::less<>>, std::less<>>;

struct Registry {
  std::mutex mutex;
  Family<Counter> counters;
  Family<Gauge> gauges;
  Family<Histogram> histograms;

  // Never destroyed: threads may count until the process is gone.
  static Registry& instance();
};

// One line of the output, with the line feed.
std::string to_json(Registry& registry, int64_t unix_ms);

}  // namespace gstack::metrics::detail
