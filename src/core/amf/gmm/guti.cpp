#include "core/amf/gmm/guti.h"

#include <openssl/rand.h>

#include <array>

namespace gstack::core::amf {

uint32_t secure_random() {
  std::array<uint8_t, 4> octets{};
  GSTACK_ASSERT(RAND_bytes(octets.data(), static_cast<int>(octets.size())) == 1);
  uint32_t value = 0;
  for (const uint8_t octet : octets) {
    value = value << 8 | octet;
  }
  return value;
}

GutiTable::GutiTable(const GmmConfig& config, RandomSource random) : random_(random) {
  const std::optional<nas::Plmn> plmn = nas::Plmn::from(config.plmn);
  GSTACK_ASSERT(plmn && "validate() was not called");
  guami_ = {*plmn, config.region_id, {config.set_id, config.pointer, 0}};
}

nas::Guti GutiTable::allocate(UeContext& owner) {
  nas::Guti guti = guami_;
  do {
    guti.s_tmsi.tmsi = random_();
  } while (!owners_.try_emplace(guti.s_tmsi.tmsi, &owner).second);
  return guti;
}

void GutiTable::release(const nas::Guti& guti) { owners_.erase(guti.s_tmsi.tmsi); }

UeContext* GutiTable::find(const nas::Guti& guti) const {
  const bool ours = guti.plmn == guami_.plmn && guti.amf_region_id == guami_.amf_region_id;
  return ours ? find(guti.s_tmsi) : nullptr;
}

UeContext* GutiTable::find(const nas::STmsi& s_tmsi) const {
  if (s_tmsi.amf_set_id != guami_.s_tmsi.amf_set_id ||
      s_tmsi.amf_pointer != guami_.s_tmsi.amf_pointer) {
    return nullptr;
  }
  const auto it = owners_.find(s_tmsi.tmsi);
  return it != owners_.end() ? it->second : nullptr;
}

}  // namespace gstack::core::amf
