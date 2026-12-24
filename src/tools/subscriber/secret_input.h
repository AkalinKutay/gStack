#pragma once

#include <string_view>

#include "common/result.h"
#include "core/types.h"

namespace gstack::tools {

// Keys from standard input, one per line, in hexadecimal. They never pass through a buffer that is
// not zeroed, and no message repeats them. A terminal gets a prompt and does not echo.
class SecretInput {
 public:
  // name: for the prompt and the messages. At most 32 octets.
  Result<core::SecretBuffer<32>> read_key(std::string_view name);
  // More input than keys means that the keys are in the wrong place. A terminal is not read.
  Result<void> finish();
};

}  // namespace gstack::tools
