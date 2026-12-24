#include "core/amf/gmm/config.h"

#include <algorithm>
#include <optional>

namespace gstack::core::amf {
namespace {

// Clauses are those of TS 24.501 V17.18.1.

constexpr size_t kMaxTrackingAreas = 16;  // 9.11.3.9
constexpr size_t kMaxSlices = 8;          // 9.11.3.37, allowed NSSAI
constexpr uint32_t kMaxTac = 0xFFFFFF;

// 9.11.3.54: the most significant bit is algorithm 0.
bool supports(uint8_t algorithms, uint8_t algorithm) {
  return (unsigned{algorithms} >> (7U - algorithm) & 1U) != 0;
}

bool contains(const std::vector<SNssai>& slices, const SNssai& slice) {
  return std::find(slices.begin(), slices.end(), slice) != slices.end();
}

template <size_t N>
bool contains(const nas::Nssai<N>& slices, const SNssai& slice) {
  return std::any_of(slices.begin(), slices.end(),
                     [&](const nas::SliceId& id) { return id.snssai == slice; });
}

}  // namespace

Result<void> validate(const GmmConfig& config) {
  const auto error = [](const char* what) { return Error{Errc::invalid_argument, what}; };
  if (!nas::Plmn::from(config.plmn)) {
    return error("plmn: the MCC has 3 digits, the MNC 2 or 3");
  }
  if (config.set_id > 1023 || config.pointer > 63) {
    return error("amf: the set ID has 10 bits, the pointer 6");
  }
  const auto& areas = config.tracking_areas;
  if (areas.empty() || areas.size() > kMaxTrackingAreas ||
      std::any_of(areas.begin(), areas.end(), [](uint32_t tac) { return tac > kMaxTac; })) {
    return error("tracking_areas: 1 to 16 values of 24 bits");
  }
  if (config.slices.empty() || config.slices.size() > kMaxSlices) {
    return error("slices: 1 to 8");
  }
  if (config.integrity_order.empty() || config.ciphering_order.empty()) {
    return error("security: an algorithm list is empty");
  }
  const GmmTimers& timers = config.timers;
  using std::chrono::seconds;
  if (std::min({timers.t3550, timers.t3560, timers.t3570}) <= seconds{0}) {
    return error("timers: not positive");
  }
  // Below the smallest unit of TS 24.008 tables 10.5.172 and 10.5.163a they are coded as 0, which
  // turns them off.
  if (std::min(timers.t3512, timers.t3346) < seconds{2}) {
    return error("timers: T3512 and T3346 have at least 2 s");
  }
  if (timers.t3346 > seconds{40}) {
    return error("timers: T3346 has at most 40 s");
  }
  if (config.max_ues == 0 || config.max_ues > GmmConfig::kMaxUes) {
    return error("max_ues: 1 to 32767");
  }
  return {};
}

std::string serving_network_name(const PlmnId& plmn) {
  const std::string mnc = plmn.mnc.size() == 2 ? "0" + plmn.mnc : plmn.mnc;
  return "5G:mnc" + mnc + ".mcc" + plmn.mcc + ".3gppnetwork.org";
}

std::optional<SelectedAlgorithms> select_algorithms(const GmmConfig& config,
                                                    const nas::UeSecurityCapability& capability) {
  const auto integrity = std::find_if(
      config.integrity_order.begin(), config.integrity_order.end(), [&](IntegrityAlg algorithm) {
        return supports(capability.nr_integrity(), static_cast<uint8_t>(algorithm));
      });
  const auto ciphering = std::find_if(
      config.ciphering_order.begin(), config.ciphering_order.end(), [&](CipherAlg algorithm) {
        return supports(capability.nr_ciphering(), static_cast<uint8_t>(algorithm));
      });
  if (integrity == config.integrity_order.end() || ciphering == config.ciphering_order.end()) {
    return std::nullopt;
  }
  return SelectedAlgorithms{*integrity, *ciphering};
}

SliceSelection select_slices(const std::vector<SNssai>& configured,
                             const std::vector<SubscribedNssai>& subscribed,
                             const std::optional<nas::Nssai<8>>& requested) {
  SliceSelection selection;
  const auto allow = [&](const SNssai& slice) {
    if (!contains(selection.allowed, slice)) {
      [[maybe_unused]] const bool fits = selection.allowed.try_push_back({slice, {}});
    }
  };
  if (requested) {
    for (const nas::SliceId& id : *requested) {
      const bool known = std::any_of(subscribed.begin(), subscribed.end(),
                                     [&](const auto& s) { return s.snssai == id.snssai; });
      if (known && contains(configured, id.snssai)) {
        allow(id.snssai);
      } else {
        [[maybe_unused]] const bool fits = selection.rejected.try_push_back(
            {id.snssai, nas::SliceRejectCause::not_available_in_plmn});
      }
    }
  }
  if (selection.allowed.empty()) {
    for (const SubscribedNssai& slice : subscribed) {
      if (slice.is_default && contains(configured, slice.snssai)) {
        allow(slice.snssai);
      }
    }
  }
  return selection;
}

Bytes extended_rejected_nssai(const nas::RejectedNssai& rejected) {
  GSTACK_ASSERT(!rejected.empty());
  Bytes out{static_cast<uint8_t>(rejected.size() - 1)};  // type of list 000
  for (const nas::RejectedSlice& slice : rejected) {
    const bool has_sd = slice.snssai.sd != SNssai::kNoSd;
    const unsigned length = has_sd ? 4 : 1;
    out.push_back(static_cast<uint8_t>(length << 4 | static_cast<unsigned>(slice.cause)));
    out.push_back(slice.snssai.sst);
    if (has_sd) {
      for (const int shift : {16, 8, 0}) {
        out.push_back(static_cast<uint8_t>(slice.snssai.sd >> shift));
      }
    }
  }
  return out;
}

}  // namespace gstack::core::amf
