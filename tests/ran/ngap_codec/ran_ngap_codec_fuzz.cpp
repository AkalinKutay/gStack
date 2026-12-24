#include "ran/ngap/codec/codec.h"

// Anything the AMF sends is decoded, and what decode() wants to send back can be encoded.
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  using gstack::ran::ngap::decode;
  const auto received = decode({data, size});
  if (received.reply) GSTACK_ASSERT(gstack::ran::ngap::encode(*received.reply));
  return 0;
}
