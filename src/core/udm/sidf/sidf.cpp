#include "core/udm/sidf/sidf.h"

#include "common/log/log.h"
#include "core/udm/arpf/store_error.h"

namespace gstack::core::udm {
namespace {

Result<Supi> open(SubscriberStore& store, const Suci& suci) {
  constexpr uint8_t kNullScheme = 0;
  if (suci.scheme == kNullScheme) {
    return core::deconceal(suci, {});
  }
  const Result<HomeNetworkKey> key = store.home_key(suci.key_id);
  if (!key) {
    return store_error(key.error());
  }
  return core::deconceal(suci, {&key.value(), 1});
}

std::string hex(BytesView octets) {
  constexpr std::string_view kDigits = "0123456789abcdef";
  std::string text;
  for (const uint8_t octet : octets) {
    text += kDigits[octet >> 4];
    text += kDigits[octet & 0x0F];
  }
  return text;
}

// Two messages: the scheme output of an IMSI in profile B, 46 octets, fills one. What is longer
// holds no IMSI, and a UE must not be able to fill the log with it.
void log_refusal(const Suci& suci, const Error& error) {
  constexpr size_t kLoggedOctets = 46;
  const std::string output =
      hex(BytesView(suci.output).first(std::min(suci.output.size(), kLoggedOctets)));
  GSTACK_LOG(core, warn, "SUCI not opened: mcc={} mnc={} rid={} scheme={} key_id={} reason={}",
             std::string_view(suci.home.mcc), std::string_view(suci.home.mnc),
             std::string_view(suci.routing_indicator), suci.scheme, suci.key_id,
             std::string_view(error.message));
  GSTACK_LOG(core, warn, "SUCI not opened: octets={} output={}", suci.output.size(),
             std::string_view(output));
}

}  // namespace

Result<Supi> deconceal(SubscriberStore& store, const Suci& suci) {
  Result<Supi> supi = open(store, suci);
  if (!supi) {
    log_refusal(suci, supi.error());
  }
  return supi;
}

}  // namespace gstack::core::udm
