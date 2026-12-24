#include "core/smf/session/establishment.h"

#include <algorithm>
#include <string_view>

namespace gstack::core::smf {
namespace {

using nas::SmCause;

// TS 23.003 V17.11.0 9.1: the case of a DNN is not significant.
bool same_dnn(std::string_view a, std::string_view b) {
  const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
  return std::equal(a.begin(), a.end(), b.begin(), b.end(),
                    [&](char x, char y) { return lower(x) == lower(y); });
}

std::variant<size_t, SmCause> find_dnn(const SmfConfig& config, std::string_view name,
                                       const SNssai& snssai) {
  SmCause cause = SmCause::missing_or_unknown_dnn;
  for (size_t i = 0; i < config.dnns.size(); ++i) {
    const DnnConfig& dnn = config.dnns[i];
    if (!same_dnn(dnn.name, name) || (dnn.pcscf && !config.ims_enabled)) {
      continue;
    }
    if (dnn.snssai == snssai) {
      return i;
    }
    cause = SmCause::missing_or_unknown_dnn_in_slice;
  }
  return cause;
}

SmCause cause_of(const Error& error) {
  switch (error.code) {
    case Errc::not_found:
      return SmCause::missing_or_unknown_dnn;
    case Errc::unsupported:
      return SmCause::missing_or_unknown_dnn_in_slice;
    default:
      return SmCause::network_failure;
  }
}

// TS 38.413 V17.15.0 9.3.1.103 has no value for a UE without user plane integrity protection.
MaxIntegrityRate rate_of(nas::UpIntegrityRate rate) {
  return rate == nas::UpIntegrityRate::full ? MaxIntegrityRate::max_ue_rate
                                            : MaxIntegrityRate::kbps_64;
}

}  // namespace

std::variant<Admission, SmCause> admit(const SmfConfig& config, Udm& udm,
                                       const CreateSmContext& request,
                                       const nas::EstablishmentRequest& message) {
  // TS 24.501 V17.18.1 6.4.1.7 d: there is no other access and no EPS to bring a session from.
  if (request.request_type == RequestType::existing) {
    return SmCause::pdu_session_does_not_exist;
  }
  Result<SmSubscription> subscription = udm.sm_data(request.key.supi, request.snssai, request.dnn);
  if (!subscription) {
    return cause_of(subscription.error());
  }
  Admission out;
  out.subscription = std::move(subscription).value();
  const std::variant<size_t, SmCause> dnn = find_dnn(config, out.subscription.dnn, request.snssai);
  if (const auto* cause = std::get_if<SmCause>(&dnn)) {
    return *cause;
  }
  out.dnn_index = std::get<size_t>(dnn);

  // TS 24.501 V17.18.1 6.4.1.4.1
  switch (message.session_type.value_or(PduSessionType::ipv4)) {
    case PduSessionType::ipv4:
      break;
    case PduSessionType::ipv4v6:
      out.only_ipv4 = true;
      break;
    case PduSessionType::ipv6:
      return SmCause::ipv4_only_allowed;
    case PduSessionType::unstructured:
    case PduSessionType::ethernet:
      return SmCause::unknown_pdu_session_type;
  }
  if (message.ssc_mode.value_or(nas::SscMode::mode1) != nas::SscMode::mode1) {
    return SmCause::ssc_mode_not_supported;
  }
  const UpSecurity& configured = config.dnns[out.dnn_index].security;
  out.security = {out.subscription.integrity.value_or(configured.integrity),
                  out.subscription.ciphering.value_or(configured.ciphering)};
  const nas::UpIntegrityRates& rates = message.integrity_rates;
  if (out.security.integrity == UpSecurityPolicy::required &&
      (rates.ul == nas::UpIntegrityRate::none || rates.dl == nas::UpIntegrityRate::none)) {
    return SmCause::up_integrity_rate_too_low;
  }
  out.max_integrity = {rate_of(rates.ul), rate_of(rates.dl)};
  if (message.max_packet_filters) {
    out.max_packet_filters = message.max_packet_filters->count;
  }
  if (message.pco) {
    out.pco = read_pco(*message.pco);
  }
  out.always_on_requested = message.always_on == nas::AlwaysOnRequest::requested;
  return out;
}

}  // namespace gstack::core::smf
