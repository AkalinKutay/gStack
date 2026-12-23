#include "tests/core/fakes/fake_udm.h"

#include <algorithm>
#include <utility>

#include "tests/core/fakes/toy_hash.h"

namespace gstack::core::fakes {
namespace {

constexpr uint64_t kGbit = 1'000'000'000;
constexpr uint64_t kMbit = 1'000'000;

AkaKeys keys_from(std::string_view imsi) {
  const auto k = ToyHash("subscriber k").add(imsi).digest<16>();
  const auto opc = ToyHash("subscriber opc").add(imsi).digest<16>();
  AkaKeys keys;
  GSTACK_ASSERT(keys.k.assign(k) && keys.opc.assign(opc));
  return keys;
}

FakeSessionRow session_row(std::string dnn, uint64_t ambr, uint8_t five_qi, Arp arp,
                           bool is_default) {
  FakeSessionRow row;
  row.data.dnn = std::move(dnn);
  row.data.session_ambr = {ambr, ambr};
  row.data.five_qi = five_qi;
  row.data.arp = arp;
  row.is_default = is_default;
  return row;
}

// SQN = SEQ || IND, IND 5 bits; both advance with every vector (TS 33.102 C.1.1.1, C.3.2, C.3.4).
constexpr int kIndBits = 5;
constexpr Sqn kIndMask = 0x1F;
constexpr Sqn kDelta = Sqn{1} << 28;

Sqn next_sqn(Sqn sqn) { return ((sqn >> kIndBits) + 1) << kIndBits | ((sqn + 1) & kIndMask); }

// core-network.md 3.3: SQN_HE changes only if the USIM would refuse the next SQN and MAC-S is
// right.
void resynchronize(const AkaAlgorithm& aka, const ResyncInfo& info, Sqn& sqn) {
  const ResyncResult result = aka.resync(info.rand, info.auts);
  const Sqn seq_ms = result.sqn_ms >> kIndBits;
  const Sqn seq_next = next_sqn(sqn) >> kIndBits;
  const bool accepted = seq_ms < seq_next && seq_next <= seq_ms + kDelta;
  if (!accepted && result.mac_s_valid) {
    sqn = result.sqn_ms;
  }
}

struct Vector {
  AkaVector aka;
  Rand rand;
  Autn autn;
  std::array<uint8_t, 6> sqn_xor_ak;
};

Result<Vector> make_vector(const AkaKeys& keys, AmfField amf_field, uint64_t rand_number,
                           const std::optional<ResyncInfo>& resync, Sqn& sqn) {
  Result<std::unique_ptr<AkaAlgorithm>> aka = make_aka(keys);
  if (!aka) {
    return aka.error();
  }
  if (resync) {
    resynchronize(*aka.value(), *resync, sqn);
  }
  sqn = next_sqn(sqn);
  Vector vector{};
  vector.rand.v = ToyHash("rand").add(keys.k.bytes()).add_number(rand_number).digest<16>();
  vector.aka = aka.value()->generate(vector.rand, sqn, amf_field);
  auto out = vector.autn.v.begin();
  for (size_t i = 0; i < vector.sqn_xor_ak.size(); ++i) {
    vector.sqn_xor_ak[i] = static_cast<uint8_t>((sqn >> (40 - 8 * i)) ^ vector.aka.ak.data()[i]);
  }
  out = std::copy(vector.sqn_xor_ak.begin(), vector.sqn_xor_ak.end(), out);
  *out++ = static_cast<uint8_t>(amf_field >> 8);
  *out++ = static_cast<uint8_t>(amf_field);
  std::copy(vector.aka.mac_a.begin(), vector.aka.mac_a.end(), out);
  return vector;
}

// DNNs do not distinguish case (TS 23.003 9.1).
bool same_dnn(std::string_view a, std::string_view b) {
  const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
  return std::equal(a.begin(), a.end(), b.begin(), b.end(),
                    [&](char x, char y) { return lower(x) == lower(y); });
}

}  // namespace

FakeSubscriber make_subscriber(std::string imsi) {
  FakeSubscriber subscriber;
  subscriber.keys = keys_from(imsi);
  subscriber.supi.imsi = std::move(imsi);
  subscriber.am.ue_ambr = {kGbit, kGbit};
  subscriber.am.nssai = {{SNssai{}, true}};
  subscriber.sessions = {session_row("internet", kGbit, 9, {8, false, false}, true)};
  return subscriber;
}

FakeSubscriber make_ims_subscriber(std::string imsi) {
  FakeSubscriber subscriber = make_subscriber(std::move(imsi));
  subscriber.am.ims_enabled = true;
  subscriber.sessions.push_back(session_row("ims", 4 * kMbit, 5, {1, true, false}, false));
  return subscriber;
}

// ---- Udm ----

void FakeUdm::add(FakeSubscriber subscriber) {
  GSTACK_ASSERT(find(subscriber.supi) == nullptr && "the subscriber exists");
  subscribers_.push_back(std::move(subscriber));
}

FakeSubscriber* FakeUdm::find(const Supi& supi) {
  const auto it = std::find_if(subscribers_.begin(), subscribers_.end(),
                               [&](const FakeSubscriber& s) { return s.supi == supi; });
  return it == subscribers_.end() ? nullptr : &*it;
}

Result<HomeAuthVector> FakeUdm::get_auth_vector(const SuciOrSupi& id, std::string_view snn,
                                                const std::optional<ResyncInfo>& resync) {
  core_.record("Udm.get_auth_vector");
  auth_vector_calls.push_back({id, std::string(snn), resync});
  if (std::optional<Error> fault = auth_vector_faults.next()) {
    return *std::move(fault);
  }
  Supi supi;
  if (const auto* suci = std::get_if<Suci>(&id)) {
    Result<Supi> plain = deconceal(*suci, home_keys);
    if (!plain) {
      return plain.error();
    }
    supi = std::move(plain).value();
  } else {
    supi = std::get<Supi>(id);
  }
  FakeSubscriber* subscriber = find(supi);
  if (subscriber == nullptr) {
    return Error{Errc::not_found, "unknown subscriber"};
  }
  const Result<Vector> made =
      make_vector(subscriber->keys, subscriber->amf_field, rand_count_++, resync, subscriber->sqn);
  if (!made) {
    return made.error();
  }
  const Vector& v = made.value();
  HomeAuthVector vector;
  vector.supi = subscriber->supi;
  vector.rand = v.rand;
  vector.autn = v.autn;
  vector.xres_star = derive_res_star(v.aka.ck, v.aka.ik, snn, v.rand, v.aka.res.bytes());
  vector.kausf = derive_kausf(v.aka.ck, v.aka.ik, snn, v.sqn_xor_ak);
  return vector;
}

Result<AmSubscription> FakeUdm::am_data(const Supi& supi) {
  core_.record("Udm.am_data");
  am_data_calls.push_back(supi);
  if (std::optional<Error> fault = am_data_faults.next()) {
    return *std::move(fault);
  }
  const FakeSubscriber* subscriber = find(supi);
  if (subscriber == nullptr) {
    return Error{Errc::not_found, "unknown subscriber"};
  }
  return subscriber->am;
}

Result<SmSubscription> FakeUdm::sm_data(const Supi& supi, const SNssai& snssai,
                                        std::string_view dnn) {
  core_.record("Udm.sm_data");
  sm_data_calls.push_back({supi, snssai, std::string(dnn)});
  if (std::optional<Error> fault = sm_data_faults.next()) {
    return *std::move(fault);
  }
  const FakeSubscriber* subscriber = find(supi);
  if (subscriber == nullptr) {
    return Error{Errc::not_found, "unknown subscriber"};
  }
  bool other_slice = false;
  for (const FakeSessionRow& row : subscriber->sessions) {
    if (dnn.empty() ? !row.is_default : !same_dnn(row.data.dnn, dnn)) {
      continue;
    }
    if (row.snssai == snssai) {
      return row.data;
    }
    other_slice = true;
  }
  // Without a DNN in the request there is no DNN that could be in another slice.
  if (other_slice && !dnn.empty()) {
    return Error{Errc::unsupported, "the DNN is in another slice"};
  }
  return Error{Errc::not_found, "unknown DNN"};
}

// ---- ImsSubscriberData ----

FakeImsSubscriber make_ims_record(std::string imsi, const std::string& msisdn,
                                  const std::string& home_domain) {
  FakeImsSubscriber record;
  record.keys = keys_from(imsi);
  record.profile.impi.value = imsi + "@" + home_domain;
  record.profile.identities = {{{"sip:+" + msisdn + "@" + home_domain}, false},
                               {{"tel:+" + msisdn}, false},
                               {{"sip:" + imsi + "@" + home_domain}, true}};
  record.supi.imsi = std::move(imsi);
  return record;
}

void FakeImsSubscriberData::add(FakeImsSubscriber subscriber) {
  for (const ImsPublicIdentity& identity : subscriber.profile.identities) {
    GSTACK_ASSERT(find(identity.impu) == nullptr && "the IMPU has another subscriber");
  }
  records_.push_back({std::move(subscriber), "", false});
}

FakeImsSubscriberData::Record* FakeImsSubscriberData::find(const Impu& impu) {
  for (Record& record : records_) {
    for (const ImsPublicIdentity& identity : record.subscriber.profile.identities) {
      if (identity.impu == impu) {
        return &record;
      }
    }
  }
  return nullptr;
}

Result<FakeImsSubscriberData::Record*> FakeImsSubscriberData::find(const Impi& impi,
                                                                   const Impu& impu) {
  const bool impi_known = std::any_of(records_.begin(), records_.end(), [&](const Record& record) {
    return record.subscriber.profile.impi == impi;
  });
  Record* record = find(impu);
  if (!impi_known || record == nullptr) {
    return Error{Errc::not_found, "unknown IMPI or IMPU"};
  }
  if (record->subscriber.profile.impi != impi) {
    return Error{Errc::invalid_argument, "the IMPU belongs to another IMPI"};
  }
  return record;
}

bool FakeImsSubscriberData::registered(const Supi& supi) const {
  return std::any_of(records_.begin(), records_.end(), [&](const Record& record) {
    return record.subscriber.supi == supi && record.registered;
  });
}

Result<ScscfInfo> FakeImsSubscriberData::authorize(const Impi& impi, const Impu& impu,
                                                   std::string_view visited_network) {
  core_.record("ImsSubscriberData.authorize");
  authorize_calls.push_back({impi, impu, std::string(visited_network)});
  if (std::optional<Error> fault = authorize_faults.next()) {
    return *std::move(fault);
  }
  const Result<Record*> record = find(impi, impu);
  if (!record) {
    return record.error();
  }
  return ScscfInfo{record.value()->assigned_name, record.value()->registered};
}

Result<ImsAuthVector> FakeImsSubscriberData::auth_vector(const Impi& impi, const Impu& impu,
                                                         const std::optional<ResyncInfo>& resync) {
  core_.record("ImsSubscriberData.auth_vector");
  auth_vector_calls.push_back({impi, impu, resync});
  if (std::optional<Error> fault = auth_vector_faults.next()) {
    return *std::move(fault);
  }
  const Result<Record*> record = find(impi, impu);
  if (!record) {
    return record.error();
  }
  FakeImsSubscriber& subscriber = record.value()->subscriber;
  // The separation bit is 0 in IMS (core-network.md 3.3).
  const Result<Vector> made =
      make_vector(subscriber.keys, 0x0000, rand_count_++, resync, subscriber.sqn);
  if (!made) {
    return made.error();
  }
  record.value()->assigned_name = scscf_name_;
  const Vector& v = made.value();
  return ImsAuthVector{v.rand, v.autn, v.aka.res, v.aka.ck, v.aka.ik};
}

Result<ImsProfile> FakeImsSubscriberData::assign_scscf(const Impi& impi, const Impu& impu,
                                                       std::string_view scscf_name,
                                                       ServerAssignment type) {
  core_.record("ImsSubscriberData.assign_scscf");
  assign_calls.push_back({impi, impu, std::string(scscf_name), type});
  if (std::optional<Error> fault = assign_faults.next()) {
    return *std::move(fault);
  }
  const Result<Record*> found = find(impi, impu);
  if (!found) {
    return found.error();
  }
  Record& record = *found.value();
  if (type == ServerAssignment::no_assignment && record.assigned_name != scscf_name) {
    return Error{Errc::permission_denied, "the S-CSCF is not assigned"};
  }
  if (!record.assigned_name.empty() && record.assigned_name != scscf_name) {
    return Error{Errc::invalid_state, "another S-CSCF is assigned"};
  }
  // TS 29.228 6.1.2.1
  switch (type) {
    case ServerAssignment::registration:
    case ServerAssignment::re_registration:
      record.assigned_name = scscf_name;
      record.registered = true;
      break;
    case ServerAssignment::unregistered_user:
      record.assigned_name = scscf_name;
      break;
    case ServerAssignment::timeout_deregistration:
    case ServerAssignment::user_deregistration:
    case ServerAssignment::administrative_deregistration:
      record.assigned_name.clear();
      record.registered = false;
      break;
    case ServerAssignment::authentication_failure:
    case ServerAssignment::authentication_timeout:
      if (!record.registered) {
        record.assigned_name.clear();
      }
      break;
    case ServerAssignment::no_assignment:
      break;
  }
  return record.subscriber.profile;
}

Result<ScscfInfo> FakeImsSubscriberData::locate(const Impu& impu) {
  core_.record("ImsSubscriberData.locate");
  locate_calls.push_back(impu);
  if (std::optional<Error> fault = locate_faults.next()) {
    return *std::move(fault);
  }
  const Record* record = find(impu);
  if (record == nullptr) {
    return Error{Errc::not_found, "unknown IMPU"};
  }
  return ScscfInfo{record->assigned_name, record->registered};
}

std::optional<ImsProfile> FakeImsSubscriberData::withdraw(const Supi& supi) {
  core_.record("ImsSubscriberData.withdraw");
  withdraw_calls.push_back(supi);
  for (Record& record : records_) {
    if (record.subscriber.supi == supi && record.registered) {
      record.registered = false;
      record.assigned_name.clear();
      return record.subscriber.profile;
    }
  }
  return std::nullopt;
}

void FakeImsSubscriberData::on_ims_state(ImsState state) {
  core_.record_event("ImsStateSink.on_ims_state");
  if (state == ImsState::link_lost) {
    for (Record& record : records_) {
      record.registered = false;
      record.assigned_name.clear();
    }
  }
}

}  // namespace gstack::core::fakes
