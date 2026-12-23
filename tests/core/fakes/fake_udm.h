#pragma once

#include <optional>
#include <string>
#include <vector>

#include "core/dia/api.h"
#include "core/security/api.h"
#include "core/udm/api.h"
#include "tests/core/fakes/fake_core.h"

namespace gstack::core::fakes {

struct FakeSessionRow {
  SNssai snssai;
  SmSubscription data;
  bool is_default = false;
};
struct FakeSubscriber {
  Supi supi;
  AkaKeys keys;
  AmfField amf_field = 0x8000;
  Sqn sqn = 0;  // highest one used
  AmSubscription am;
  std::vector<FakeSessionRow> sessions;
};
// The defaults of core-network.md 4.4: 1 Gbit/s, SST 1, "internet"; the keys follow from the IMSI.
FakeSubscriber make_subscriber(std::string imsi);
// Adds the "ims" session and sets ims_enabled.
FakeSubscriber make_ims_subscriber(std::string imsi);

// Real key derivation order and SQN rules on in-memory subscribers. The algorithms are those of
// the linked security library, so with the real one a test UE can use the keys of the subscriber.
class FakeUdm final : public Udm {
 public:
  struct AuthVectorCall {
    SuciOrSupi id;
    std::string snn;
    std::optional<ResyncInfo> resync;
  };
  struct SmDataCall {
    Supi supi;
    SNssai snssai;
    std::string dnn;
  };

  explicit FakeUdm(FakeCore& core) : core_(core) {}
  void add(FakeSubscriber subscriber);
  FakeSubscriber* find(const Supi& supi);

  Result<HomeAuthVector> get_auth_vector(const SuciOrSupi& id, std::string_view snn,
                                         const std::optional<ResyncInfo>& resync) override;
  Result<AmSubscription> am_data(const Supi& supi) override;
  Result<SmSubscription> sm_data(const Supi& supi, const SNssai& snssai,
                                 std::string_view dnn) override;

  std::vector<HomeNetworkKey> home_keys;
  std::vector<AuthVectorCall> auth_vector_calls;
  std::vector<Supi> am_data_calls;
  std::vector<SmDataCall> sm_data_calls;
  // io_error stands for a database that cannot write the SQN.
  Faults auth_vector_faults, am_data_faults, sm_data_faults;

 private:
  FakeCore& core_;
  std::vector<FakeSubscriber> subscribers_;
  uint64_t rand_count_ = 0;
};

struct FakeImsSubscriber {
  Supi supi;
  ImsProfile profile;
  AkaKeys keys;
  Sqn sqn = 0;
};
// The IMPI and the three IMPUs of core-network.md 4.4.
FakeImsSubscriber make_ims_record(std::string imsi, const std::string& msisdn,
                                  const std::string& home_domain);

// HSS function for tests of dia.
class FakeImsSubscriberData final : public ImsSubscriberData, public ImsStateSink {
 public:
  struct AuthorizeCall {
    Impi impi;
    Impu impu;
    std::string visited_network;
  };
  struct AuthVectorCall {
    Impi impi;
    Impu impu;
    std::optional<ResyncInfo> resync;
  };
  struct AssignCall {
    Impi impi;
    Impu impu;
    std::string scscf_name;
    ServerAssignment type = ServerAssignment::no_assignment;
  };

  FakeImsSubscriberData(FakeCore& core, std::string scscf_name)
      : core_(core), scscf_name_(std::move(scscf_name)) {}
  void add(FakeImsSubscriber subscriber);
  bool registered(const Supi& supi) const;

  Result<ScscfInfo> authorize(const Impi& impi, const Impu& impu,
                              std::string_view visited_network) override;
  Result<ImsAuthVector> auth_vector(const Impi& impi, const Impu& impu,
                                    const std::optional<ResyncInfo>& resync) override;
  Result<ImsProfile> assign_scscf(const Impi& impi, const Impu& impu, std::string_view scscf_name,
                                  ServerAssignment type) override;
  Result<ScscfInfo> locate(const Impu& impu) override;
  std::optional<ImsProfile> withdraw(const Supi& supi) override;
  // link_lost deletes every registration and S-CSCF name.
  void on_ims_state(ImsState state) override;

  std::vector<AuthorizeCall> authorize_calls;
  std::vector<AuthVectorCall> auth_vector_calls;
  std::vector<AssignCall> assign_calls;
  std::vector<Impu> locate_calls;
  std::vector<Supi> withdraw_calls;
  Faults authorize_faults, auth_vector_faults, assign_faults, locate_faults;

 private:
  struct Record {
    FakeImsSubscriber subscriber;
    std::string assigned_name;  // empty: no S-CSCF
    bool registered = false;
  };
  Result<Record*> find(const Impi& impi, const Impu& impu);
  Record* find(const Impu& impu);

  FakeCore& core_;
  std::string scscf_name_;
  std::vector<Record> records_;
  uint64_t rand_count_ = 0;
};

}  // namespace gstack::core::fakes
