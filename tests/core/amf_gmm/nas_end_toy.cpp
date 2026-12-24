#include "tests/core/amf_gmm/support.h"
#include "tests/core/fakes/toy_hash.h"

// The algorithms of tests/core/fakes/fake_security.cpp. FakeNasUe has no first NAS COUNT.
namespace gstack::core::amf::test {

Bytes NasEnd::crypt(uint32_t count, bool downlink, BytesView data) const {
  Bytes out(data.begin(), data.end());
  if (ciphering_ != CipherAlg::nea0) {
    const fakes::ToyHash stream = fakes::ToyHash("nas cipher")
                                      .add(kamf_)
                                      .add_number(static_cast<uint8_t>(ciphering_))
                                      .add_number(count)
                                      .add_number(downlink ? 1 : 0);
    for (size_t i = 0; i < out.size(); ++i) {
      out[i] = static_cast<uint8_t>(out[i] ^ stream.octet(i));
    }
  }
  return out;
}

std::array<uint8_t, 4> NasEnd::mac(uint32_t count, bool downlink, BytesView covered) const {
  if (integrity_ == IntegrityAlg::nia0) {
    return {};
  }
  return fakes::ToyHash("nas mac")
      .add(kamf_)
      .add_number(static_cast<uint8_t>(integrity_))
      .add_number(count)
      .add_number(downlink ? 1 : 0)
      .add(covered)
      .digest<4>();
}

}  // namespace gstack::core::amf::test
