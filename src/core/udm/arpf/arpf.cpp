#include "core/udm/arpf/arpf.h"

#include <openssl/rand.h>

#include <utility>

#include "common/log/log.h"
#include "core/udm/arpf/sqn.h"
#include "core/udm/arpf/store_error.h"

namespace gstack::core::udm {
namespace {

constexpr AmfField kSeparationBit = 0x8000;

// The value the counter goes on from after an AUTS: steps 2 to 5 of TS 33.102 V17.0.0 6.3.5.
Sqn resynchronize(const Supi& supi, Sqn sqn_he, const ResyncResult& sim) {
  const std::optional<Sqn> next = next_sqn(sqn_he);
  if (next && usim_accepts(*next, sim.sqn_ms)) {
    return sqn_he;
  }
  const std::string_view imsi = supi.imsi;
  if (!sim.mac_s_valid) {
    GSTACK_LOG(core, warn, "AUTS ignored, wrong MAC-S: supi={}", imsi);
    return sqn_he;
  }
  GSTACK_LOG(core, info, "SQN counter set to that of the SIM: supi={}", imsi);
  return sim.sqn_ms;
}

AuthenticationVector make_vector(const AkaAlgorithm& aka, const Rand& rand, Sqn sqn, AmfField amf) {
  const AkaVector made = aka.generate(rand, sqn, amf);
  AuthenticationVector vector{rand, {}, made.res, made.ck, made.ik};
  auto* out = vector.autn.v.data();
  for (size_t i = 0; i < made.ak.size(); ++i) {
    *out++ = static_cast<uint8_t>(static_cast<uint8_t>(sqn >> (40 - 8 * i)) ^ made.ak.data()[i]);
  }
  *out++ = static_cast<uint8_t>(amf >> 8);
  *out++ = static_cast<uint8_t>(amf);
  std::copy(made.mac_a.begin(), made.mac_a.end(), out);
  return vector;
}

}  // namespace

Rand random_rand() {
  Rand rand;
  GSTACK_ASSERT(RAND_bytes(rand.v.data(), static_cast<int>(rand.v.size())) == 1);
  return rand;
}

Arpf::Arpf(SubscriberStore& store, RandSource rand_source)
    : store_(store), rand_source_(std::move(rand_source)) {}

Result<AuthenticationVector> Arpf::vector_5g(const Supi& supi,
                                             const std::optional<ResyncInfo>& resync) {
  return make(supi, AuthApp::usim, true, resync);
}

Result<AuthenticationVector> Arpf::vector_ims(const Supi& supi, AuthApp app,
                                              const std::optional<ResyncInfo>& resync) {
  return make(supi, app, false, resync);
}

Result<AuthenticationVector> Arpf::make(const Supi& supi, AuthApp app, bool separation_bit,
                                        const std::optional<ResyncInfo>& resync) {
  // Only gstack-subscriber can move a counter between the read and the write here. An operator does
  // not do that several times within milliseconds.
  constexpr int kAttempts = 4;
  for (int attempt = 0; attempt < kAttempts; ++attempt) {
    const Result<AkaRecord> record = store_.aka_record(supi, app);
    if (!record) {
      return store_error(record.error());
    }
    const auto& [keys, amf_field, sqn_he] = record.value();
    const Result<std::unique_ptr<AkaAlgorithm>> aka = make_aka(keys);
    if (!aka) {
      return store_error(aka.error());
    }
    const Sqn from =
        resync ? resynchronize(supi, sqn_he, aka.value()->resync(resync->rand, resync->auts))
               : sqn_he;
    const std::optional<Sqn> sqn = next_sqn(from);
    if (!sqn) {
      return Error{Errc::no_resource, "the SQN counter is at its end"};
    }
    const Result<void> written = store_.write_sqn(supi, app, sqn_he, *sqn);
    if (written) {
      const auto amf = static_cast<AmfField>(separation_bit ? amf_field | kSeparationBit
                                                            : amf_field & ~kSeparationBit);
      return make_vector(*aka.value(), rand_source_(), *sqn, amf);
    }
    if (written.error().code != Errc::invalid_state) {
      return store_error(written.error());
    }
  }
  return Error{Errc::io_error, "somebody else keeps changing the SQN counter"};
}

}  // namespace gstack::core::udm
