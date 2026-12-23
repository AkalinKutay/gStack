#include "tests/ims/fake_diameter/grammar.h"

#include <array>
#include <span>

namespace gstack::fake_diameter {
namespace {

struct Rule {
  const AvpDef* avp;
  size_t min;
  size_t max;
};
using Rules = std::span<const Rule>;

constexpr size_t kMany = SIZE_MAX;

// RFC 6733 5.3.1
constexpr std::array kCapabilitiesExchange{
    Rule{&avp::kOriginHost, 1, 1},        Rule{&avp::kOriginRealm, 1, 1},
    Rule{&avp::kHostIpAddress, 1, kMany}, Rule{&avp::kVendorId, 1, 1},
    Rule{&avp::kProductName, 1, 1},       Rule{&avp::kOriginStateId, 0, 1},
};
// RFC 6733 5.5.1
constexpr std::array kDeviceWatchdog{
    Rule{&avp::kOriginHost, 1, 1},
    Rule{&avp::kOriginRealm, 1, 1},
    Rule{&avp::kOriginStateId, 0, 1},
};
// RFC 6733 5.4.1
constexpr std::array kDisconnectPeer{
    Rule{&avp::kOriginHost, 1, 1},
    Rule{&avp::kOriginRealm, 1, 1},
    Rule{&avp::kDisconnectCause, 1, 1},
};

// TS 29.229 V17.3.0 6.1.1, 6.1.3, 6.1.5 and 6.1.7
constexpr std::array kCxCommon{
    Rule{&avp::kSessionId, 1, 1},        Rule{&avp::kVendorSpecificApplicationId, 1, 1},
    Rule{&avp::kAuthSessionState, 1, 1}, Rule{&avp::kOriginHost, 1, 1},
    Rule{&avp::kOriginRealm, 1, 1},      Rule{&avp::kDestinationRealm, 1, 1},
    Rule{&avp::kDestinationHost, 0, 1},
};
constexpr std::array kUserAuthorization{
    Rule{&avp::kUserName, 1, 1},
    Rule{&avp::kPublicIdentity, 1, 1},
    Rule{&avp::kVisitedNetworkIdentifier, 1, 1},
    Rule{&avp::kUserAuthorizationType, 0, 1},
};
// How many identities depends on Server-Assignment-Type; the HSS checks it.
constexpr std::array kServerAssignment{
    Rule{&avp::kUserName, 0, 1},
    Rule{&avp::kServerName, 1, 1},
    Rule{&avp::kServerAssignmentType, 1, 1},
    Rule{&avp::kUserDataAlreadyAvailable, 1, 1},
};
constexpr std::array kLocationInfo{
    Rule{&avp::kPublicIdentity, 1, 1},
    Rule{&avp::kUserAuthorizationType, 0, 1},
};
constexpr std::array kMultimediaAuth{
    Rule{&avp::kUserName, 1, 1},        Rule{&avp::kPublicIdentity, 1, 1},
    Rule{&avp::kSipAuthDataItem, 1, 1}, Rule{&avp::kSipNumberAuthItems, 1, 1},
    Rule{&avp::kServerName, 1, 1},
};

// TS 29.214 V17.6.0 5.6.1 and 5.6.5
constexpr std::array kRxCommon{
    Rule{&avp::kSessionId, 1, 1},        Rule{&avp::kAuthApplicationId, 1, 1},
    Rule{&avp::kOriginHost, 1, 1},       Rule{&avp::kOriginRealm, 1, 1},
    Rule{&avp::kDestinationRealm, 1, 1}, Rule{&avp::kDestinationHost, 0, 1},
};
constexpr std::array kAa{
    Rule{&avp::kAuthSessionState, 0, 1},  Rule{&avp::kAfApplicationIdentifier, 0, 1},
    Rule{&avp::kServiceInfoStatus, 0, 1}, Rule{&avp::kReservationPriority, 0, 1},
    Rule{&avp::kFramedIpAddress, 0, 1},
};
constexpr std::array kSessionTermination{
    Rule{&avp::kTerminationCause, 1, 1},
};

// RFC 6733 6.11
constexpr std::array kVendorSpecificApplicationIdGroup{
    Rule{&avp::kVendorId, 1, 1},
    Rule{&avp::kAuthApplicationId, 0, 1},
    Rule{&avp::kAcctApplicationId, 0, 1},
};
// RFC 8506 8.46
constexpr std::array kSubscriptionIdGroup{
    Rule{&avp::kSubscriptionIdType, 1, 1},
    Rule{&avp::kSubscriptionIdData, 1, 1},
};
// TS 29.228 V17.1.0 Table 6.3.2
constexpr std::array kSipAuthDataItemGroup{
    Rule{&avp::kSipAuthenticationScheme, 1, 1},
    Rule{&avp::kSipAuthorization, 0, 1},
};
// TS 29.214 V17.6.0 5.3.16
constexpr std::array kMediaComponentDescriptionGroup{
    Rule{&avp::kMediaComponentNumber, 1, 1},
    Rule{&avp::kAfApplicationIdentifier, 0, 1},
    Rule{&avp::kMediaType, 0, 1},
    Rule{&avp::kMaxRequestedBandwidthUl, 0, 1},
    Rule{&avp::kMaxRequestedBandwidthDl, 0, 1},
    Rule{&avp::kMinRequestedBandwidthUl, 0, 1},
    Rule{&avp::kMinRequestedBandwidthDl, 0, 1},
    Rule{&avp::kFlowStatus, 0, 1},
    Rule{&avp::kRsBandwidth, 0, 1},
    Rule{&avp::kRrBandwidth, 0, 1},
    Rule{&avp::kReservationPriority, 0, 1},
    Rule{&avp::kCodecData, 0, 2},
};
// TS 29.214 V17.6.0 5.3.18; Kamailio puts the four flows of RTP and RTCP into one.
constexpr std::array kMediaSubComponentGroup{
    Rule{&avp::kFlowNumber, 1, 1},
    Rule{&avp::kFlowStatus, 0, 1},
    Rule{&avp::kFlowUsage, 0, 1},
    Rule{&avp::kMaxRequestedBandwidthUl, 0, 1},
    Rule{&avp::kMaxRequestedBandwidthDl, 0, 1},
};

std::array<Rules, 2> rules_of(Command command) {
  switch (command) {
    case Command::capabilities_exchange:
      return {kCapabilitiesExchange};
    case Command::device_watchdog:
      return {kDeviceWatchdog};
    case Command::disconnect_peer:
      return {kDisconnectPeer};
    case Command::user_authorization:
      return {kCxCommon, kUserAuthorization};
    case Command::server_assignment:
      return {kCxCommon, kServerAssignment};
    case Command::location_info:
      return {kCxCommon, kLocationInfo};
    case Command::multimedia_auth:
      return {kCxCommon, kMultimediaAuth};
    case Command::aa:
      return {kRxCommon, kAa};
    case Command::session_termination:
      return {kRxCommon, kSessionTermination};
    case Command::abort_session:
    case Command::registration_termination:
      break;  // only sent
  }
  return {};
}

Rules rules_of(const AvpDef& group) {
  if (&group == &avp::kVendorSpecificApplicationId) return kVendorSpecificApplicationIdGroup;
  if (&group == &avp::kSubscriptionId) return kSubscriptionIdGroup;
  if (&group == &avp::kSipAuthDataItem) return kSipAuthDataItemGroup;
  if (&group == &avp::kMediaComponentDescription) return kMediaComponentDescriptionGroup;
  if (&group == &avp::kMediaSubComponent) return kMediaSubComponentGroup;
  return {};
}

struct Violation {
  uint32_t code;
  Avp avp;
};

std::optional<Violation> check_avps(const AvpList& avps, std::span<const Rules> rules,
                                    unsigned depth);

bool lacks_mandatory_bit(const Avp& avp, const AvpDef& def) {
  // TS 29.229 V17.3.0 Table 6.3.0.1, NOTE 1a: an M bit that differs from the table is ignored.
  const bool cx = def.vendor == kVendor3gpp && def.code >= 600 && def.code < 700;
  return def.mandatory && !cx && (avp.flags & kAvpFlagMandatory) == 0;
}

std::optional<Violation> check_group(const Avp& avp, const AvpDef& def, unsigned depth) {
  if (depth == kMaxGroupDepth) return Violation{result::kInvalidAvpValue, example_avp(def)};
  const Result<AvpList> members = decode_avps(avp.data);
  // RFC 6733 7.1.5: the header of a broken group is enough.
  if (!members) return Violation{result::kInvalidAvpLength, example_avp(def)};
  const std::array rules{rules_of(def)};
  std::optional<Violation> violation = check_avps(members.value(), rules, depth + 1);
  if (violation) {
    // RFC 6733 7.5: the groups around the AVP show where it was.
    violation->avp.data = encode(AvpList().add(violation->avp));
    violation->avp.code = avp.code;
    violation->avp.flags = avp.flags;
    violation->avp.vendor = avp.vendor;
  }
  return violation;
}

std::optional<Violation> check_avp(const Avp& avp, unsigned depth) {
  const AvpDef* def = find_avp(avp);
  if (def == nullptr) {
    if ((avp.flags & kAvpFlagMandatory) == 0) return std::nullopt;
    return Violation{result::kAvpUnsupported, avp};
  }
  if (lacks_mandatory_bit(avp, *def)) return Violation{result::kInvalidAvpBits, avp};
  const size_t length = avp.data.size();
  switch (def->type) {
    case AvpType::unsigned32: {
      if (length != 4) return Violation{result::kInvalidAvpLength, avp};
      const uint32_t value = AvpList().add(avp).u32(*def).value_or(0);
      if (value < def->min_value || value > def->max_value) {
        return Violation{result::kInvalidAvpValue, avp};
      }
      break;
    }
    case AvpType::ipv4:
      if (length != 4) return Violation{result::kInvalidAvpLength, avp};
      break;
    case AvpType::address:  // family and an IPv4 or IPv6 address
      if (length != 6 && length != 18) return Violation{result::kInvalidAvpLength, avp};
      break;
    case AvpType::grouped:
      // Failed-AVP shows AVPs that were wrong in another message.
      if (def == &avp::kFailedAvp) break;
      return check_group(avp, *def, depth);
    case AvpType::octets:
    case AvpType::text:
      break;
  }
  return std::nullopt;
}

std::optional<Violation> check_avps(const AvpList& avps, std::span<const Rules> rules,
                                    unsigned depth) {
  for (const Avp& avp : avps) {
    if (std::optional<Violation> violation = check_avp(avp, depth)) return violation;
  }
  for (const Rules set : rules) {
    for (const Rule& rule : set) {
      const std::vector<const Avp*> found = avps.find_all(*rule.avp);
      if (found.size() < rule.min) return Violation{result::kMissingAvp, example_avp(*rule.avp)};
      if (found.size() > rule.max) {
        return Violation{result::kAvpOccursTooManyTimes, *found[rule.max]};
      }
    }
  }
  return std::nullopt;
}

}  // namespace

std::optional<Answer> check_request(const Message& request) {
  const std::array rules = rules_of(static_cast<Command>(request.command));
  const std::optional<Violation> violation = check_avps(request.avps, rules, 0);
  if (!violation) return std::nullopt;
  return Answer::failed(violation->code, violation->avp);
}

}  // namespace gstack::fake_diameter
