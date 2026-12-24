#pragma once

#include <array>
#include <string_view>
#include <utility>

#include "core/types.h"

// The SIM and the phone of the tests, written from the specifications on top of the AES and HMAC of
// OpenSSL. Nothing of core/security or core/udm is used: an error there must not cancel out here.
namespace gstack::core::test {

// MILENAGE, TS 35.206 V17.0.0 4.1
struct Milenage {
  Bytes k, opc;

  struct Output {
    Bytes mac_a, mac_s, res, ck, ik, ak, ak_star;
  };
  Output operator()(BytesView rand, BytesView sqn, BytesView amf) const;
};

// IND has 5 bits (TS 33.102 V17.0.0 C.3.2).
constexpr uint64_t make_sqn(uint64_t seq, uint64_t ind = 0) { return seq * 32 + ind; }

// A USIM that manages SQN as in TS 33.102 V17.0.0 C.2 and C.3.2: 32 places, Delta = 2^28.
class Usim {
 public:
  enum class Verdict : uint8_t { accepted, mac_failure, synch_failure };
  struct Answer {
    Verdict verdict = Verdict::mac_failure;
    Bytes res, ck, ik;  // accepted
    Auts auts;          // synch_failure
  };

  Usim(Bytes k, Bytes opc) : milenage_{std::move(k), std::move(opc)} {}

  // TS 33.102 6.3.3
  Answer authenticate(const Rand& rand, const Autn& autn);
  // As if the SIM had accepted `sqn` and the 31 numbers before it.
  void accept_up_to(uint64_t sqn);

  uint64_t sqn_ms() const noexcept { return sqn_ms_; }  // highest accepted SEQ || its IND
  // Of an AUTN for this SIM, without looking at the MAC.
  uint64_t sqn_of(const Rand& rand, const Autn& autn) const;

 private:
  Milenage milenage_;
  void accept(uint64_t sqn);
  std::array<uint64_t, 32> seq_{};
  uint64_t sqn_ms_ = 0;
};

// The keys that a phone makes from the answer of its SIM, TS 33.501 V17.16.0 Annex A.
struct PhoneKeys {
  Bytes res_star, kausf, kseaf;
};
PhoneKeys phone_keys(const Usim::Answer& answer, std::string_view snn, const Rand& rand,
                     const Autn& autn);
// A.5, for the check in the AMF
Bytes hres_star(const Rand& rand, const Bytes& res_star);

inline bool separation_bit(const Autn& autn) { return (autn.v[6] & 0x80) != 0; }

}  // namespace gstack::core::test
