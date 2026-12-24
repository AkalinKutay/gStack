#pragma once

#include <memory>

#include "common/result.h"
#include "radio/api/radio.h"

namespace gstack::radio {

// What make_radio() calls: gstack_radio_<driver> defines make_<driver>_radio().
Result<std::unique_ptr<Radio>> make_uhd_radio(const RadioEnv& env);
Result<std::unique_ptr<Radio>> make_file_radio(const RadioEnv& env);
Result<std::unique_ptr<Radio>> make_loopback_radio(const RadioEnv& env);

}  // namespace gstack::radio
