// Proves the fuzz preset: random bytes hit the four-byte key with probability 2^-32, so reaching
// the overflow needs working coverage and comparison feedback, and reporting it needs ASan.

#include <cstddef>
#include <cstdint>

#include "common/types.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, std::size_t size) {
  if (size >= 4 && data[0] == 'g' && data[1] == 'N' && data[2] == 'B' && data[3] == '!') {
    const gstack::AlignedVector<uint8_t> v(4);
    volatile std::size_t at = 4;
    volatile uint8_t read = v.data()[at];
    static_cast<void>(read);
  }
  return 0;
}
