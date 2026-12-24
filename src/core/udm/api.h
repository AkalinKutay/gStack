#pragma once

#include "core/types.h"

namespace gstack::core {

struct HomeAuthVector {
  Supi supi;
  Rand rand;
  Autn autn;
  Key128 xres_star;
  Key256 kausf;
};
struct SubscribedNssai {
  SNssai snssai;
  bool is_default = false;
};
struct AmSubscription {
  BitRates ue_ambr;
  std::vector<SubscribedNssai> nssai;
  bool blocked = false;
  bool ims_enabled = false;  // IMS record and a session row of the IMS DNN (core-network.md 4.4)
};
struct SmSubscription {
  std::string dnn;  // the default DNN if the request had none
  PduSessionType type = PduSessionType::ipv4;
  BitRates session_ambr;
  uint8_t five_qi = 9;
  Arp arp;
  std::optional<UpSecurityPolicy> integrity, ciphering;  // empty: (DNN, S-NSSAI) configuration
  std::optional<Ipv4> static_ipv4;
};
// Nudm_UEAuthentication, Nudm_SDM
class Udm {
 public:
  virtual ~Udm() = default;
  // Does not return before the SQN is on disk. not_found: no such subscriber; also the errors of
  // deconceal(): #9. Any other error, io_error if the SQN cannot be written: #22 to an
  // authenticated UE, whose reject is protected; any other connection is released without a reject.
  virtual Result<HomeAuthVector> get_auth_vector(const SuciOrSupi&, std::string_view snn,
                                                 const std::optional<ResyncInfo>&) = 0;
  virtual Result<AmSubscription> am_data(const Supi&) = 0;
  // not_found: no such DNN (#27); unsupported: the DNN is in another slice (#70)
  virtual Result<SmSubscription> sm_data(const Supi&, const SNssai&, std::string_view dnn) = 0;
};

struct Impi {
  std::string value;
  friend bool operator==(const Impi&, const Impi&) = default;
};
struct Impu {
  std::string uri;  // "sip:..." or "tel:..."
  friend bool operator==(const Impu&, const Impu&) = default;
};
struct ScscfInfo {
  std::string name;  // ims.scscf_name; empty until MAR: no S-CSCF is assigned
  bool registered = false;
};
// Binary values
struct ImsAuthVector {
  Rand rand;
  Autn autn;
  SecretBuffer<16> xres;
  Key128 ck, ik;
};
struct ImsPublicIdentity {
  Impu impu;
  bool barred = false;  // BarringIndication = 1
};
// One implicit registration set
struct ImsProfile {
  Impi impi;
  // The order matters: the default IMPU comes first, barred ones last.
  std::vector<ImsPublicIdentity> identities;
};
// Server-Assignment-Type, TS 29.229 6.3.15
enum class ServerAssignment : uint8_t {
  no_assignment = 0,
  registration = 1,
  re_registration = 2,
  unregistered_user = 3,
  timeout_deregistration = 4,
  user_deregistration = 5,
  administrative_deregistration = 8,
  authentication_failure = 9,
  authentication_timeout = 10
};
// Nhss_Ims*: the HSS function; called by dia.
// not_found: 5001; invalid_argument, the IMPI and IMPU do not match: 5002; invalid_state: 5005;
// any other error, io_error among them: 5012.
class ImsSubscriberData {
 public:
  virtual ~ImsSubscriberData() = default;
  // UAR; name empty: 2001, set: 2002
  virtual Result<ScscfInfo> authorize(const Impi&, const Impu&,
                                      std::string_view visited_network) = 0;
  // MAR; assigns the S-CSCF name
  virtual Result<ImsAuthVector> auth_vector(const Impi&, const Impu&,
                                            const std::optional<ResyncInfo>&) = 0;
  // SAR; types 4, 5 and 8 delete the registration and the name, 9 and 10 the name if there is no
  // registration (TS 29.228 6.1.2.1). Another name is assigned: invalid_state, locate() has the
  // name for the answer; permission_denied for type 0 (TS 29.228 8.1.2).
  virtual Result<ImsProfile> assign_scscf(const Impi&, const Impu&, std::string_view scscf_name,
                                          ServerAssignment) = 0;
  // LIR; registered = false: 5003
  virtual Result<ScscfInfo> locate(const Impu&) = 0;
  // For RTR: the profile if registered; deletes the registration
  virtual std::optional<ImsProfile> withdraw(const Supi&) = 0;
};

}  // namespace gstack::core
