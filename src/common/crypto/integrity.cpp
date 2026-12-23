#include "common/crypto/integrity.h"

#include "common/crypto/kernels.h"
#include "common/crypto/modes.h"
#include "common/types.h"

namespace gstack::crypto {

uint32_t Nia0::mac(uint32_t /*count*/, uint8_t /*bearer*/, uint8_t /*dir*/,
                   std::span<const uint8_t> /*message*/) const noexcept {
  return 0;
}

void Nia0::mac4(const MacJob (&/*jobs*/)[4], uint32_t (&macs)[4]) const noexcept {
  for (uint32_t& mac : macs) {
    mac = 0;
  }
}

Nia1::Nia1(const Key128& key) noexcept : Nia1(key, detail::snow3g_kernels()) {}

Nia1::Nia1(const Key128& key, const detail::Snow3gKernels& kernels) noexcept
    : key_(key), kernels_(&kernels) {}

// TS 33.501 D.3.1.2: 128-EIA1 of TS 33.401 V17.7.0 B.2.2, which is UIA2 with
// FRESH = BEARER || 0^27.
uint32_t Nia1::mac(uint32_t count, uint8_t bearer, uint8_t dir,
                   std::span<const uint8_t> message) const noexcept {
  GSTACK_ASSERT(bearer < 32);
  return detail::uia2(*kernels_, key_, count, uint32_t{bearer} << 27, dir, message.data(),
                      uint64_t{message.size()} * 8);
}

void Nia1::mac4(const MacJob (&jobs)[4], uint32_t (&macs)[4]) const noexcept {
  for (size_t i = 0; i < 4; ++i) {
    macs[i] = mac(jobs[i].count, jobs[i].bearer, jobs[i].dir, jobs[i].message);
  }
}

Nia2::Nia2(const Key128& key) noexcept : Nia2(key, detail::aes_kernels()) {}

Nia2::Nia2(const Key128& key, const detail::AesKernels& kernels) noexcept
    : key_(detail::make_cmac_key(kernels, key)), kernels_(&kernels) {}

// TS 33.501 D.3.1.3: 128-EIA2 of TS 33.401 V17.7.0 B.2.3.
uint32_t Nia2::mac(uint32_t count, uint8_t bearer, uint8_t dir,
                   std::span<const uint8_t> message) const noexcept {
  const uint64_t prefix = detail::pack_count(count, bearer, dir);
  return kernels_->cbc_mac(
      key_.round_keys.data(),
      detail::make_cmac_job(key_, prefix, message.data(), uint64_t{message.size()} * 8));
}

void Nia2::mac4(const MacJob (&jobs)[4], uint32_t (&macs)[4]) const noexcept {
  const auto prepare = [&](const MacJob& job) noexcept {
    return detail::make_cmac_job(key_, detail::pack_count(job.count, job.bearer, job.dir),
                                 job.message.data(), uint64_t{job.message.size()} * 8);
  };
  const detail::CbcMacJob prepared[4] = {prepare(jobs[0]), prepare(jobs[1]), prepare(jobs[2]),
                                         prepare(jobs[3])};
  kernels_->cbc_mac4(key_.round_keys.data(), prepared, macs);
}

AnyIntegrity make_integrity(IntegrityAlgorithm algorithm, const Key128& key) noexcept {
  switch (algorithm) {
    case IntegrityAlgorithm::kNia0:
      return Nia0{};
    case IntegrityAlgorithm::kNia1:
      return Nia1{key};
    case IntegrityAlgorithm::kNia2:
      return Nia2{key};
  }
  fatal(__FILE__, __LINE__, "unknown integrity algorithm");
}

}  // namespace gstack::crypto
