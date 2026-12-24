#pragma once

#include <string>

#include "core/udm/api.h"
#include "core/udm/arpf/arpf.h"

namespace gstack::core::udm {

struct UdmConfig {
  std::string ims_dnn;  // the entry of dnns[] with a pcscf; empty: IMS is off
};

// The UDM for the AUSF, AMF and SMF, on the subscriber database. Runs on core-ctrl; no locks.
class UdmService final : public Udm {
 public:
  UdmService(UdmConfig config, SubscriberStore& store, RandSource rand_source = random_rand);

  Result<HomeAuthVector> get_auth_vector(const SuciOrSupi& id, std::string_view snn,
                                         const std::optional<ResyncInfo>& resync) override;
  Result<AmSubscription> am_data(const Supi& supi) override;
  Result<SmSubscription> sm_data(const Supi& supi, const SNssai& snssai,
                                 std::string_view dnn) override;

 private:
  const UdmConfig config_;
  SubscriberStore& store_;
  Arpf arpf_;
};

}  // namespace gstack::core::udm
