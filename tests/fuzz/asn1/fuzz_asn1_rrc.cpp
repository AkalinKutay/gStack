#include "tests/fuzz/asn1/fuzz_codec.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  return gstack::asn1::test::fuzz_codec(gstack::asn1::test::kRrcCodecs, {data, size});
}
