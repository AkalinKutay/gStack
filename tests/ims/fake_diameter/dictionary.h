#pragma once

#include <cstdint>
#include <span>
#include <string_view>

namespace gstack::fake_diameter {

inline constexpr uint32_t kVendor3gpp = 10415;
inline constexpr uint32_t kVendorEtsi = 13019;

// RFC 6733 2.4; TS 29.229 V17.3.0 6.1; TS 29.214 V17.6.0 5.1
inline constexpr uint32_t kBaseApplication = 0;
inline constexpr uint32_t kCxApplication = 16777216;
inline constexpr uint32_t kRxApplication = 16777236;

// How the value is written into the event log; it does not change the bytes on the wire.
enum class AvpType : uint8_t { octets, text, unsigned32, address, ipv4, grouped };

struct AvpDef {
  std::string_view name;
  uint32_t code;
  uint32_t vendor;  // 0: no Vendor-ID field, V bit clear
  bool mandatory;   // M bit
  AvpType type;
  // Of an enumeration: the values defined for Cx and Rx.
  uint32_t min_value = 0;
  uint32_t max_value = UINT32_MAX;
};

namespace avp {

// RFC 6733 4.5
inline constexpr AvpDef kUserName{"User-Name", 1, 0, true, AvpType::text};
inline constexpr AvpDef kSessionTimeout{"Session-Timeout", 27, 0, true, AvpType::unsigned32};
inline constexpr AvpDef kAcctMultiSessionId{"Acct-Multi-Session-Id", 50, 0, true, AvpType::text};
inline constexpr AvpDef kHostIpAddress{"Host-IP-Address", 257, 0, true, AvpType::address};
inline constexpr AvpDef kAuthApplicationId{"Auth-Application-Id", 258, 0, true,
                                           AvpType::unsigned32};
inline constexpr AvpDef kAcctApplicationId{"Acct-Application-Id", 259, 0, true,
                                           AvpType::unsigned32};
inline constexpr AvpDef kVendorSpecificApplicationId{"Vendor-Specific-Application-Id", 260, 0, true,
                                                     AvpType::grouped};
inline constexpr AvpDef kSessionId{"Session-Id", 263, 0, true, AvpType::text};
inline constexpr AvpDef kOriginHost{"Origin-Host", 264, 0, true, AvpType::text};
inline constexpr AvpDef kSupportedVendorId{"Supported-Vendor-Id", 265, 0, true,
                                           AvpType::unsigned32};
inline constexpr AvpDef kVendorId{"Vendor-Id", 266, 0, true, AvpType::unsigned32};
inline constexpr AvpDef kResultCode{"Result-Code", 268, 0, true, AvpType::unsigned32};
inline constexpr AvpDef kProductName{"Product-Name", 269, 0, false, AvpType::text};
inline constexpr AvpDef kDisconnectCause{"Disconnect-Cause",  273, 0, true,
                                         AvpType::unsigned32, 0,   2};
inline constexpr AvpDef kAuthGracePeriod{"Auth-Grace-Period", 276, 0, true, AvpType::unsigned32};
inline constexpr AvpDef kAuthSessionState{"Auth-Session-State", 277, 0, true,
                                          AvpType::unsigned32,  0,   1};
inline constexpr AvpDef kOriginStateId{"Origin-State-Id", 278, 0, true, AvpType::unsigned32};
inline constexpr AvpDef kFailedAvp{"Failed-AVP", 279, 0, true, AvpType::grouped};
inline constexpr AvpDef kErrorMessage{"Error-Message", 281, 0, false, AvpType::text};
inline constexpr AvpDef kRouteRecord{"Route-Record", 282, 0, true, AvpType::text};
inline constexpr AvpDef kDestinationRealm{"Destination-Realm", 283, 0, true, AvpType::text};
inline constexpr AvpDef kAuthorizationLifetime{"Authorization-Lifetime", 291, 0, true,
                                               AvpType::unsigned32};
inline constexpr AvpDef kDestinationHost{"Destination-Host", 293, 0, true, AvpType::text};
inline constexpr AvpDef kTerminationCause{"Termination-Cause", 295, 0, true,
                                          AvpType::unsigned32, 1,   8};
inline constexpr AvpDef kOriginRealm{"Origin-Realm", 296, 0, true, AvpType::text};
inline constexpr AvpDef kExperimentalResult{"Experimental-Result", 297, 0, true, AvpType::grouped};
inline constexpr AvpDef kExperimentalResultCode{"Experimental-Result-Code", 298, 0, true,
                                                AvpType::unsigned32};

// Reused on Rx: TS 29.214 V17.6.0 Table 5.4.0.1
inline constexpr AvpDef kFramedIpAddress{"Framed-IP-Address", 8, 0, true, AvpType::ipv4};
inline constexpr AvpDef kSubscriptionId{"Subscription-Id", 443, 0, true, AvpType::grouped};
inline constexpr AvpDef kSubscriptionIdData{"Subscription-Id-Data", 444, 0, true, AvpType::text};
inline constexpr AvpDef kSubscriptionIdType{"Subscription-Id-Type", 450, 0, true,
                                            AvpType::unsigned32};

inline constexpr AvpDef kReservationPriority{"Reservation-Priority", 458, kVendorEtsi, false,
                                             AvpType::unsigned32};

// TS 29.214 V17.6.0 Table 5.3.0.1
inline constexpr AvpDef kAbortCause{"Abort-Cause", 500, kVendor3gpp, true, AvpType::unsigned32};
inline constexpr AvpDef kAfApplicationIdentifier{"AF-Application-Identifier", 504, kVendor3gpp,
                                                 true, AvpType::text};
inline constexpr AvpDef kFlowDescription{"Flow-Description", 507, kVendor3gpp, true, AvpType::text};
inline constexpr AvpDef kFlowNumber{"Flow-Number", 509, kVendor3gpp, true, AvpType::unsigned32};
inline constexpr AvpDef kFlowStatus{
    "Flow-Status", 511, kVendor3gpp, true, AvpType::unsigned32, 0, 4};
inline constexpr AvpDef kFlowUsage{"Flow-Usage", 512, kVendor3gpp, true, AvpType::unsigned32, 0, 2};
inline constexpr AvpDef kSpecificAction{"Specific-Action", 513, kVendor3gpp, true,
                                        AvpType::unsigned32};
inline constexpr AvpDef kMaxRequestedBandwidthDl{"Max-Requested-Bandwidth-DL", 515, kVendor3gpp,
                                                 true, AvpType::unsigned32};
inline constexpr AvpDef kMaxRequestedBandwidthUl{"Max-Requested-Bandwidth-UL", 516, kVendor3gpp,
                                                 true, AvpType::unsigned32};
inline constexpr AvpDef kMediaComponentDescription{"Media-Component-Description", 517, kVendor3gpp,
                                                   true, AvpType::grouped};
inline constexpr AvpDef kMediaComponentNumber{"Media-Component-Number", 518, kVendor3gpp, true,
                                              AvpType::unsigned32};
inline constexpr AvpDef kMediaSubComponent{"Media-Sub-Component", 519, kVendor3gpp, true,
                                           AvpType::grouped};
inline constexpr AvpDef kMediaType{"Media-Type", 520, kVendor3gpp, true, AvpType::unsigned32};
inline constexpr AvpDef kRrBandwidth{"RR-Bandwidth", 521, kVendor3gpp, true, AvpType::unsigned32};
inline constexpr AvpDef kRsBandwidth{"RS-Bandwidth", 522, kVendor3gpp, true, AvpType::unsigned32};
inline constexpr AvpDef kCodecData{"Codec-Data", 524, kVendor3gpp, true, AvpType::text};
inline constexpr AvpDef kServiceInfoStatus{
    "Service-Info-Status", 527, kVendor3gpp, true, AvpType::unsigned32, 0, 1};
inline constexpr AvpDef kMinRequestedBandwidthDl{"Min-Requested-Bandwidth-DL", 534, kVendor3gpp,
                                                 false, AvpType::unsigned32};
inline constexpr AvpDef kMinRequestedBandwidthUl{"Min-Requested-Bandwidth-UL", 535, kVendor3gpp,
                                                 false, AvpType::unsigned32};

// TS 29.229 V17.3.0 Table 6.3.0.1
inline constexpr AvpDef kVisitedNetworkIdentifier{"Visited-Network-Identifier", 600, kVendor3gpp,
                                                  true, AvpType::text};
inline constexpr AvpDef kPublicIdentity{"Public-Identity", 601, kVendor3gpp, true, AvpType::text};
inline constexpr AvpDef kServerName{"Server-Name", 602, kVendor3gpp, true, AvpType::text};
inline constexpr AvpDef kUserData{"User-Data", 606, kVendor3gpp, true, AvpType::text};
inline constexpr AvpDef kSipNumberAuthItems{"SIP-Number-Auth-Items", 607, kVendor3gpp, true,
                                            AvpType::unsigned32};
inline constexpr AvpDef kSipAuthenticationScheme{"SIP-Authentication-Scheme", 608, kVendor3gpp,
                                                 true, AvpType::text};
inline constexpr AvpDef kSipAuthenticate{"SIP-Authenticate", 609, kVendor3gpp, true,
                                         AvpType::octets};
inline constexpr AvpDef kSipAuthorization{"SIP-Authorization", 610, kVendor3gpp, true,
                                          AvpType::octets};
inline constexpr AvpDef kSipAuthDataItem{"SIP-Auth-Data-Item", 612, kVendor3gpp, true,
                                         AvpType::grouped};
inline constexpr AvpDef kSipItemNumber{"SIP-Item-Number", 613, kVendor3gpp, true,
                                       AvpType::unsigned32};
inline constexpr AvpDef kServerAssignmentType{"Server-Assignment-Type", 614, kVendor3gpp, true,
                                              AvpType::unsigned32,      0,   11};
inline constexpr AvpDef kDeregistrationReason{"Deregistration-Reason", 615, kVendor3gpp, true,
                                              AvpType::grouped};
inline constexpr AvpDef kReasonCode{"Reason-Code", 616, kVendor3gpp, true, AvpType::unsigned32};
inline constexpr AvpDef kReasonInfo{"Reason-Info", 617, kVendor3gpp, true, AvpType::text};
inline constexpr AvpDef kUserAuthorizationType{
    "User-Authorization-Type", 623, kVendor3gpp, true, AvpType::unsigned32, 0, 2};
inline constexpr AvpDef kUserDataAlreadyAvailable{
    "User-Data-Already-Available", 624, kVendor3gpp, true, AvpType::unsigned32, 0, 1};
inline constexpr AvpDef kConfidentialityKey{"Confidentiality-Key", 625, kVendor3gpp, true,
                                            AvpType::octets};
inline constexpr AvpDef kIntegrityKey{"Integrity-Key", 626, kVendor3gpp, true, AvpType::octets};

}  // namespace avp

// Knows RFC 6733 4.5, TS 29.229 V17.3.0 Table 6.3.0.1, TS 29.214 V17.6.0 Table 5.3.0.1 and the
// reused AVPs above.
const AvpDef* find_avp(uint32_t code, uint32_t vendor);

// RFC 6733 3.1; TS 29.229 V17.3.0 Table 6.1.1; TS 29.214 V17.6.0 5.6
enum class Command : uint32_t {
  capabilities_exchange = 257,
  aa = 265,
  abort_session = 274,
  session_termination = 275,
  device_watchdog = 280,
  disconnect_peer = 282,
  user_authorization = 300,
  server_assignment = 301,
  location_info = 302,
  multimedia_auth = 303,
  registration_termination = 304
};

struct CommandDef {
  Command command;
  uint32_t application;
  std::string_view request;  // abbreviation: "MAR"
  std::string_view answer;   // "MAA"
};

const CommandDef* find_command(uint32_t code);
const CommandDef* find_command(std::string_view request);

// RFC 6733 7.1. Protocol errors, 3xxx, only go into answers with the E bit.
namespace result {
constexpr bool is_protocol_error(uint32_t code) { return code / 1000 == 3; }
inline constexpr uint32_t kSuccess = 2001;
inline constexpr uint32_t kCommandUnsupported = 3001;
inline constexpr uint32_t kApplicationUnsupported = 3007;
inline constexpr uint32_t kInvalidHeaderBits = 3008;
inline constexpr uint32_t kInvalidAvpBits = 3009;
inline constexpr uint32_t kUnknownPeer = 3010;
inline constexpr uint32_t kAvpUnsupported = 5001;
inline constexpr uint32_t kUnknownSessionId = 5002;
inline constexpr uint32_t kInvalidAvpValue = 5004;
inline constexpr uint32_t kMissingAvp = 5005;
inline constexpr uint32_t kAvpOccursTooManyTimes = 5009;
inline constexpr uint32_t kNoCommonApplication = 5010;
inline constexpr uint32_t kUnableToComply = 5012;
inline constexpr uint32_t kInvalidAvpLength = 5014;
}  // namespace result

// Experimental-Result-Code of Cx: TS 29.229 V17.3.0 6.2
namespace cx {
inline constexpr uint32_t kFirstRegistration = 2001;
inline constexpr uint32_t kSubsequentRegistration = 2002;
inline constexpr uint32_t kServerNameNotStored = 2004;
inline constexpr uint32_t kUserUnknown = 5001;
inline constexpr uint32_t kIdentitiesDontMatch = 5002;
inline constexpr uint32_t kIdentityNotRegistered = 5003;
inline constexpr uint32_t kIdentityAlreadyRegistered = 5005;
inline constexpr uint32_t kAuthSchemeNotSupported = 5006;
}  // namespace cx

}  // namespace gstack::fake_diameter
