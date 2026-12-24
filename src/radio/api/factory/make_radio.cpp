#include <array>
#include <memory>
#include <string>
#include <string_view>

#include "common/result.h"
#include "radio/api/drivers.h"
#include "radio/api/radio.h"

namespace gstack::radio {
namespace {

struct Driver {
  std::string_view name;
  Result<std::unique_ptr<Radio>> (*make)(const RadioEnv&);  // nullptr: not in this build
};

constexpr std::array kDrivers = {
#if GSTACK_RADIO_UHD
    Driver{"uhd", make_uhd_radio},
#else
    Driver{"uhd", nullptr},
#endif
#if GSTACK_RADIO_FILE
    Driver{"file", make_file_radio},
#else
    Driver{"file", nullptr},
#endif
#if GSTACK_RADIO_LOOPBACK
    Driver{"loopback", make_loopback_radio},
#else
    Driver{"loopback", nullptr},
#endif
};

}  // namespace

Result<std::unique_ptr<Radio>> make_radio(std::string_view driver, const RadioEnv& env) {
  for (const Driver& known : kDrivers) {
    if (known.name != driver) continue;
    if (known.make == nullptr) {
      return Error{Errc::unsupported,
                   "radio driver '" + std::string(driver) + "' is not part of this build"};
    }
    return known.make(env);
  }
  return Error{Errc::invalid_argument, "unknown radio driver '" + std::string(driver) +
                                           "'; expected uhd, file or loopback"};
}

}  // namespace gstack::radio
