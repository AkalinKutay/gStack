#include "core/udm/service/udm_service.h"

#include <algorithm>
#include <utility>

#include "common/log/log.h"
#include "core/udm/sidf/sidf.h"

namespace gstack::core::udm {
namespace {

// DNNs do not distinguish case (TS 23.003 V17.11.0 9.1).
bool same_dnn(std::string_view a, std::string_view b) {
  const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
  return std::equal(a.begin(), a.end(), b.begin(), b.end(),
                    [&](char x, char y) { return lower(x) == lower(y); });
}

}  // namespace

UdmService::UdmService(UdmConfig config, SubscriberStore& store, RandSource rand_source)
    : config_(std::move(config)), store_(store), arpf_(store, std::move(rand_source)) {}

// The 5G HE AV, TS 33.501 V17.16.0 6.1.3.2.0 steps 1 and 2.
Result<HomeAuthVector> UdmService::get_auth_vector(const SuciOrSupi& id, std::string_view snn,
                                                   const std::optional<ResyncInfo>& resync) {
  const auto* suci = std::get_if<Suci>(&id);
  Result<Supi> supi = suci != nullptr ? deconceal(store_, *suci) : Result<Supi>(std::get<Supi>(id));
  if (!supi) {
    return supi.error();
  }
  const Result<AuthenticationVector> made = arpf_.vector_5g(supi.value(), resync);
  if (!made) {
    const Error& error = made.error();
    const std::string_view imsi = supi.value().imsi;
    if (error.code == Errc::not_found) {
      GSTACK_LOG(core, warn, "unknown subscriber: supi={}", imsi);
    } else {
      GSTACK_LOG(core, error, "no authentication vector: supi={} reason={}", imsi,
                 std::string_view(error.message));
    }
    return error;
  }
  const AuthenticationVector& vector = made.value();
  HomeAuthVector home;
  home.supi = std::move(supi).value();
  home.rand = vector.rand;
  home.autn = vector.autn;
  home.xres_star = derive_res_star(vector.ck, vector.ik, snn, vector.rand, vector.res.bytes());
  home.kausf = derive_kausf(vector.ck, vector.ik, snn, std::span(vector.autn.v).first<6>());
  return home;
}

Result<AmSubscription> UdmService::am_data(const Supi& supi) {
  Result<SubscriberRecord> found = store_.subscriber(supi);
  if (!found) {
    return found.error();
  }
  SubscriberRecord& record = found.value();
  AmSubscription data;
  data.ue_ambr = record.ue_ambr;
  data.blocked = record.blocked;
  data.ims_enabled =
      record.has_ims && !config_.ims_dnn.empty() &&
      std::any_of(record.sessions.begin(), record.sessions.end(), [&](const SessionRecord& row) {
        return same_dnn(row.data.dnn, config_.ims_dnn);
      });
  data.nssai = std::move(record.nssai);
  return data;
}

Result<SmSubscription> UdmService::sm_data(const Supi& supi, const SNssai& snssai,
                                           std::string_view dnn) {
  Result<SubscriberRecord> found = store_.subscriber(supi);
  if (!found) {
    return found.error();
  }
  bool in_other_slice = false;
  for (SessionRecord& row : found.value().sessions) {
    const bool wanted = dnn.empty() ? row.is_default : same_dnn(row.data.dnn, dnn);
    if (wanted && row.snssai == snssai) {
      return std::move(row.data);
    }
    // A request without a DNN names none that another slice could have.
    in_other_slice = in_other_slice || (wanted && !dnn.empty());
  }
  return in_other_slice ? Error{Errc::unsupported, "the DNN is in another slice"}
                        : Error{Errc::not_found, "no such DNN"};
}

}  // namespace gstack::core::udm
