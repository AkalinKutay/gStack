// What the UE sends before and after the keys are agreed: NAS security headers and SUCIs.

#include <cstdlib>

#include "core/security/api.h"

namespace gstack::core {
namespace {

void require(bool condition) {
  if (!condition) {
    std::abort();
  }
}

bool inside(BytesView part, BytesView whole) {
  return part.data() >= whole.data() && part.data() + part.size() <= whole.data() + whole.size();
}

void nas(Bytes pdu) {
  const Bytes sent = pdu;
  const Result<UnprotectedNas> opened = open_unverified(pdu);
  require(pdu == sent && (!opened || inside(opened.value().plain, pdu)));
  for (const auto integrity : {IntegrityAlg::nia0, IntegrityAlg::nia2}) {
    pdu = sent;
    NasSecurityContext context(0, {}, integrity, CipherAlg::nea2);
    const Result<UnprotectedNas> received = context.unprotect(pdu);
    require(static_cast<bool>(received) == static_cast<bool>(opened));
    require(!received || inside(received.value().plain, pdu));
    require(!received || received.value().integrity_verified || pdu == sent);
  }
  static_cast<void>(
      NasSecurityContext(0, {}, IntegrityAlg::nia2, CipherAlg::nea1).decipher_container(sent, 1));
}

void suci(uint8_t scheme, Bytes output) {
  std::array<HomeNetworkKey, 2> keys;
  keys[0] = {1, 1, {}};
  keys[1] = {1, 2, {}};
  keys[0].private_key.data()[0] = 8;
  keys[1].private_key.data()[31] = 1;
  const Suci suci{{"001", "01"}, "0", scheme, 1, std::move(output)};
  const Result<Supi> supi = deconceal(suci, keys);
  require(!supi || (supi.value().imsi.size() >= 6 && supi.value().imsi.size() <= 15));
}

// The first octet chooses the protection scheme or, from 4 on, the NAS header.
void run(BytesView input) {
  if (input.empty()) {
    return;
  }
  const Bytes rest(input.begin() + 1, input.end());
  if (input[0] < 4) {
    suci(input[0], rest);
  } else {
    nas(rest);
  }
}

}  // namespace
}  // namespace gstack::core

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  gstack::core::run({data, size});
  return 0;
}
