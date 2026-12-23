#include "tests/ims/fake_diameter/cscf.h"

#include <poll.h>
#include <sys/socket.h>

#include <algorithm>
#include <array>
#include <utility>

namespace gstack::fake_diameter {
namespace {

constexpr uint32_t kNoStateMaintained = 1;
constexpr std::string_view kAkaScheme = "Digest-AKAv1-MD5";

}  // namespace

CscfRequests::CscfRequests(std::string host, std::string realm, uint32_t application,
                           uint32_t first_identifier)
    : host_(std::move(host)),
      realm_(std::move(realm)),
      application_(application),
      first_identifier_(first_identifier),
      next_identifier_(first_identifier) {}

AvpList CscfRequests::application_id() const {
  AvpList members;
  members.add(avp::kVendorId, kVendor3gpp).add(avp::kAuthApplicationId, application_);
  return members;
}

Message CscfRequests::base_request(Command command) {
  Message message;
  message.flags = kFlagRequest;
  message.command = static_cast<uint32_t>(command);
  message.hop_by_hop = next_identifier_;
  message.end_to_end = next_identifier_;
  ++next_identifier_;
  return message;
}

Message CscfRequests::application_request(Command command, std::string_view session) {
  Message message = base_request(command);
  message.flags = kFlagRequest | kFlagProxiable;
  message.application = application_;
  message.avps.add(avp::kSessionId, session)
      .add(avp::kOriginHost, host_)
      .add(avp::kOriginRealm, realm_);
  if (application_ == kRxApplication) {
    message.avps.add(avp::kAuthApplicationId, application_)
        .add(avp::kVendorSpecificApplicationId, application_id())
        .add(avp::kDestinationRealm, realm_);
  } else {
    message.avps.add(avp::kDestinationRealm, realm_)
        .add(avp::kVendorSpecificApplicationId, application_id())
        .add(avp::kAuthSessionState, kNoStateMaintained);
  }
  return message;
}

std::string CscfRequests::new_session() {
  return host_ + ";" + std::to_string(first_identifier_) + ";" + std::to_string(next_session_++);
}

Message CscfRequests::capabilities_exchange() {
  Message message = base_request(Command::capabilities_exchange);
  message.avps.add(avp::kOriginHost, host_)
      .add(avp::kOriginRealm, realm_)
      .add(avp::kHostIpAddress, Bytes{0, 1, 127, 0, 0, 1})
      .add(avp::kVendorId, kVendor3gpp)
      .add(avp::kProductName, "gstack-ims")
      .add(avp::kVendorSpecificApplicationId, application_id())
      .add(avp::kSupportedVendorId, kVendor3gpp);
  return message;
}

Message CscfRequests::device_watchdog() {
  Message message = base_request(Command::device_watchdog);
  message.avps.add(avp::kOriginHost, host_).add(avp::kOriginRealm, realm_);
  return message;
}

Message CscfRequests::disconnect_peer(uint32_t cause) {
  Message message = base_request(Command::disconnect_peer);
  message.avps.add(avp::kOriginHost, host_)
      .add(avp::kOriginRealm, realm_)
      .add(avp::kDisconnectCause, cause);
  return message;
}

Message CscfRequests::user_authorization(std::string_view private_identity,
                                         std::string_view public_identity, uint32_t type) {
  Message message = application_request(Command::user_authorization, new_session());
  message.avps.add(avp::kUserName, private_identity)
      .add(avp::kPublicIdentity, public_identity)
      .add(avp::kVisitedNetworkIdentifier, realm_);
  if (type != 0) message.avps.add(avp::kUserAuthorizationType, type);
  return message;
}

Message CscfRequests::multimedia_auth(std::string_view private_identity,
                                      std::string_view public_identity,
                                      std::string_view server_name, ByteView resync) {
  Message message = application_request(Command::multimedia_auth, new_session());
  AvpList item;
  item.add(avp::kSipAuthenticationScheme, kAkaScheme);
  if (!resync.empty()) item.add(avp::kSipAuthorization, resync);
  message.avps.add(avp::kPublicIdentity, public_identity)
      .add(avp::kUserName, private_identity)
      .add(avp::kSipNumberAuthItems, 1)
      .add(avp::kSipAuthDataItem, item)
      .add(avp::kServerName, server_name);
  return message;
}

Message CscfRequests::server_assignment(std::string_view private_identity,
                                        std::string_view public_identity,
                                        std::string_view server_name, uint32_t type,
                                        bool user_data_available) {
  Message message = application_request(Command::server_assignment, new_session());
  message.avps.add(avp::kPublicIdentity, public_identity)
      .add(avp::kServerName, server_name)
      .add(avp::kUserName, private_identity)
      .add(avp::kServerAssignmentType, type)
      .add(avp::kUserDataAlreadyAvailable, user_data_available ? 1 : 0);
  return message;
}

Message CscfRequests::location_info(std::string_view public_identity) {
  Message message = application_request(Command::location_info, new_session());
  message.avps.add(avp::kPublicIdentity, public_identity);
  return message;
}

Message CscfRequests::aa(std::string_view session, std::string_view subscription,
                         std::string_view framed_ip, const MediaComponent& media) {
  constexpr uint32_t kLifetime_s = 86400;
  AvpList subscription_id;
  subscription_id
      .add(avp::kSubscriptionIdType, 2)  // END_USER_SIP_URI
      .add(avp::kSubscriptionIdData, subscription);
  AvpList flows;  // RTP and RTCP together
  flows.add(avp::kFlowNumber, 1);
  for (const std::string& flow : media.flow_descriptions) flows.add(avp::kFlowDescription, flow);
  flows.add(avp::kFlowUsage, 0);

  AvpList component;
  component.add(avp::kMediaComponentNumber, 1)
      .add(avp::kMediaSubComponent, flows)
      .add(avp::kMediaType, media.media_type)
      .add(avp::kMaxRequestedBandwidthUl, media.max_bandwidth_ul)
      .add(avp::kMinRequestedBandwidthUl, media.max_bandwidth_ul)
      .add(avp::kMaxRequestedBandwidthDl, media.max_bandwidth_dl)
      .add(avp::kMinRequestedBandwidthDl, media.max_bandwidth_dl);
  if (media.rs_bandwidth != 0) component.add(avp::kRsBandwidth, media.rs_bandwidth);
  if (media.rr_bandwidth != 0) component.add(avp::kRrBandwidth, media.rr_bandwidth);
  for (const std::string& codec : media.codec_data) {
    component.add(avp::kCodecData, std::string_view(codec.c_str(), codec.size() + 1));
  }
  component.add(avp::kFlowStatus, 2);  // ENABLED

  Message message = application_request(Command::aa, session);
  message.avps.add(avp::kAfApplicationIdentifier, "IMS Services")
      .add(avp::kAuthorizationLifetime, kLifetime_s)
      .add(avp::kSubscriptionId, subscription_id)
      .add(avp::kReservationPriority, 0)
      .add(avp::kMediaComponentDescription, component)
      .add(avp::kFramedIpAddress, octets_from_ipv4(framed_ip).value_or(Bytes{}));
  for (const uint32_t action : {1U, 2U, 3U, 4U, 5U, 6U, 12U}) {
    message.avps.add(avp::kSpecificAction, action);
  }
  message.avps.add(avp::kAuthGracePeriod, 0).add(avp::kSessionTimeout, kLifetime_s);
  return message;
}

Message CscfRequests::session_termination(std::string_view session, uint32_t cause) {
  Message message = application_request(Command::session_termination, session);
  message.avps.add(avp::kAfApplicationIdentifier, "IMS Services")
      .add(avp::kTerminationCause, cause);
  return message;
}

Message CscfRequests::answer(const Message& request, uint32_t result_code) const {
  Message message = request;
  message.flags = request.flags & kFlagProxiable;
  message.avps = {};
  if (const Avp* session = request.avps.find(avp::kSessionId)) message.avps.add(*session);
  message.avps.add(avp::kOriginHost, host_).add(avp::kOriginRealm, realm_);
  if (request.application == kCxApplication) {
    message.avps.add(avp::kVendorSpecificApplicationId, application_id())
        .add(avp::kAuthSessionState, kNoStateMaintained);
  }
  message.avps.add(avp::kResultCode, result_code);
  return message;
}

Result<void> CscfConnection::connect(const std::string& address, uint16_t port) {
  Result<Fd> socket = connect_tcp(address, port);
  if (!socket) return socket.error();
  socket_ = std::move(socket).value();
  reader_ = {};
  return {};
}

Result<void> CscfConnection::send(const Message& message) { return send(encode(message)); }

Result<void> CscfConnection::send(ByteView bytes) {
  while (!bytes.empty()) {
    const ssize_t size = ::send(socket_.get(), bytes.data(), bytes.size(), MSG_NOSIGNAL);
    if (size < 0) return errno_error("send");
    bytes = bytes.subspan(static_cast<size_t>(size));
  }
  return {};
}

Result<Message> CscfConnection::receive(std::chrono::milliseconds timeout) {
  const auto end = std::chrono::steady_clock::now() + timeout;
  while (true) {
    Result<std::optional<Bytes>> frame = reader_.next();
    if (!frame) return frame.error();
    if (frame.value()) return decode(*frame.value());

    const auto left =
        std::chrono::ceil<std::chrono::milliseconds>(end - std::chrono::steady_clock::now());
    pollfd polled{socket_.get(), POLLIN, 0};
    const int ready = ::poll(&polled, 1, static_cast<int>(std::max<int64_t>(left.count(), 0)));
    if (ready < 0) return errno_error("poll");
    if (ready == 0) return Error{Errc::timeout, "no message"};
    std::array<uint8_t, 16384> buffer{};
    const ssize_t size = ::recv(socket_.get(), buffer.data(), buffer.size(), 0);
    if (size < 0) return errno_error("recv");
    if (size == 0) return Error{Errc::io_error, "closed by the server"};
    reader_.append(ByteView(buffer).first(static_cast<size_t>(size)));
  }
}

void CscfConnection::close() { socket_ = Fd(); }

}  // namespace gstack::fake_diameter
