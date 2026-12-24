#pragma once

#include <unordered_map>

#include "core/amf/gmm/config.h"

namespace gstack::core::amf {

struct UeContext;

// Uniformly distributed 32 bits that nobody can predict: RAND_bytes() of OpenSSL
uint32_t secure_random();
using RandomSource = uint32_t (*)();

// The 5G-GUTIs in use and their owners.
class GutiTable {
 public:
  GutiTable(const GmmConfig& config, RandomSource random);

  // A new one with an unpredictable 5G-TMSI that is not in use (TS 33.501 V17.16.0 6.12.3).
  nas::Guti allocate(UeContext& owner);
  void release(const nas::Guti& guti);
  // Null: not ours or not in use
  UeContext* find(const nas::Guti& guti) const;
  UeContext* find(const nas::STmsi& s_tmsi) const;

 private:
  nas::Guti guami_;  // with 5G-TMSI 0
  RandomSource random_;
  std::unordered_map<uint32_t, UeContext*> owners_;  // by 5G-TMSI
};

}  // namespace gstack::core::amf
