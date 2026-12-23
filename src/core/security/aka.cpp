#include "core/security/milenage.h"
#include "core/security/tuak/tuak.h"

namespace gstack::core {

namespace {

security::Milenage milenage(const AkaKeys& keys, const Rand& rand) {
  return {Key128(keys.k.bytes().first<16>()), Key128(keys.opc.bytes().first<16>()), rand};
}

security::Tuak tuak(const AkaKeys& keys, const Rand& rand) {
  return {keys.k.bytes(), keys.opc.bytes(), keys.tuak_iterations, rand};
}

// kFunctions returns the functions f1 to f5* for one RAND.
template <auto kFunctions>
class Aka final : public AkaAlgorithm {
 public:
  explicit Aka(const AkaKeys& keys) : keys_(keys) {}

  AkaVector generate(const Rand& rand, Sqn sqn, AmfField amf) const override {
    auto functions = kFunctions(keys_, rand);
    AkaVector vector;
    vector.res.resize(keys_.res_len);
    functions.f1(sqn, amf, vector.mac_a);
    functions.f2345(vector.res.bytes(), vector.ck.bytes(), vector.ik.bytes(), vector.ak.bytes());
    return vector;
  }

  ResyncResult resync(const Rand& rand, const Auts& auts) const override {
    auto functions = kFunctions(keys_, rand);
    const std::span<const uint8_t, 14> octets(auts.v);
    crypto::SecretBytes<6> ak;
    functions.f5_star(ak.bytes());
    ResyncResult result;
    for (size_t i = 0; i < ak.size(); ++i) {
      result.sqn_ms = result.sqn_ms << 8 | static_cast<uint8_t>(octets[i] ^ ak.data()[i]);
    }
    crypto::SecretBytes<8> mac_s;
    functions.f1_star(result.sqn_ms, 0, mac_s.bytes());  // AMF is 0: TS 33.102 V17.0.0 6.3.3
    result.mac_s_valid = crypto::ct_equal(mac_s.bytes(), octets.last<8>());
    return result;
  }

 private:
  AkaKeys keys_;
};

}  // namespace

Result<std::unique_ptr<AkaAlgorithm>> make_aka(const AkaKeys& keys) {
  // MILENAGE: TS 35.206 V17.0.0 2.4. TUAK: TS 35.231 V17.0.0 5.1, RES as in TS 33.102 6.3.7.
  if (keys.kind == AkaKind::milenage) {
    if (keys.k.size() != 16 || keys.opc.size() != 16 || keys.res_len != 8) {
      return Error{Errc::invalid_argument, "MILENAGE: wrong length of K, OPc or RES"};
    }
    return std::unique_ptr<AkaAlgorithm>(std::make_unique<Aka<milenage>>(keys));
  }
  if ((keys.k.size() != 16 && keys.k.size() != 32) || keys.opc.size() != 32 ||
      (keys.res_len != 4 && keys.res_len != 8 && keys.res_len != 16)) {
    return Error{Errc::invalid_argument, "TUAK: wrong length of K, TOPc or RES"};
  }
  if (keys.tuak_iterations == 0) {
    return Error{Errc::invalid_argument, "TUAK: no Keccak iteration"};
  }
  return std::unique_ptr<AkaAlgorithm>(std::make_unique<Aka<tuak>>(keys));
}

}  // namespace gstack::core
