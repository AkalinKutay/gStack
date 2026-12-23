#include <cstdio>
#include <cstdlib>

#include "common/asn1/ngap_envelope.h"
#include "tests/fuzz/asn1/fuzz_codec.h"

namespace {

using namespace gstack;

// The envelope of every message that can be decoded must be readable, and an unknown procedure
// must be told apart from it.
void check_envelope(std::span<const uint8_t> pdu) {
  const bool readable = static_cast<bool>(asn1::read_ngap_envelope(pdu));
  asn1::UnknownValues values;
  const auto message = asn1::decode_aper<ngap_NGAP_PDU_t>(pdu, values);
  const bool unknown = asn1::is_unknown_ngap_procedure(pdu);
  const bool unsupported = !message && message.error().code == Errc::unsupported;
  if ((message && (!readable || unknown)) || unsupported != (!message && unknown)) {
    std::fprintf(stderr, "envelope and message disagree\n");
    std::abort();
  }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size > 0) check_envelope({data + 1, size - 1});
  return asn1::test::fuzz_codec(asn1::test::kNgapCodecs, {data, size});
}
