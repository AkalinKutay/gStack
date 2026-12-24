#pragma once

#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "core/nas/ie.h"
#include "core/smf/ip_pool/ipv4_pool.h"

namespace gstack::core::smf {

// One entry of dnns[] (core-network.md 7.5)
struct DnnConfig {
  std::string name;
  SNssai snssai;
  UpSecurity security;
  Ipv4Subnet pool;
  Ipv4 tun_address;
  std::optional<Ipv4> pcscf;  // set: this is the IMS DNN
  // Those of the subscribers when the core starts; nobody else gets them (core-network.md 6.5).
  std::vector<Ipv4> static_addresses{};
};

// The app has checked the values and their relations (core-network.md 7.5).
struct SmfConfig {
  std::vector<DnnConfig> dnns;  // the position is SessionRules::dnn_index
  std::vector<Ipv4> dns;
  uint16_t ue_mtu = 1500;
  bool ims_enabled = false;
  std::chrono::seconds t3591{16}, t3592{16};
  // sm.backoff_s; a cause without an entry is sent without the Back-off timer value.
  std::map<nas::SmCause, std::chrono::seconds> back_off{
      {nas::SmCause::insufficient_resources, std::chrono::seconds(60)},
      {nas::SmCause::missing_or_unknown_dnn, std::chrono::seconds(30)},
      {nas::SmCause::network_failure, std::chrono::seconds(30)},
      {nas::SmCause::missing_or_unknown_dnn_in_slice, std::chrono::seconds(30)},
      {nas::SmCause::up_integrity_rate_too_low, std::chrono::seconds(30)}};
};

}  // namespace gstack::core::smf
