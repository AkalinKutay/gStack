#include "tests/ims/client/user_agent.h"

#include <fmt/format.h>

#include <algorithm>
#include <optional>
#include <utility>

#include "common/result.h"
#include "tests/ims/client/text.h"

namespace gstack::ims_client {
namespace {

std::string address_of(std::string_view from_or_to) {
  const Result<NameAddr> address = parse_name_addr(from_or_to);
  return address ? address.value().uri : std::string{};
}

}  // namespace

Dialog Dialog::outgoing(std::string_view local_uri, std::string_view remote_uri,
                        std::vector<std::string> route, std::string_view call_id_host) {
  Dialog dialog;
  dialog.call_id = fmt::format("{}@{}", random_token(), call_id_host);
  dialog.local_uri = local_uri;
  dialog.local_tag = random_token();
  dialog.remote_uri = remote_uri;
  dialog.target = remote_uri;
  dialog.route = std::move(route);
  return dialog;
}

Dialog Dialog::incoming(const SipMessage& request) {
  Dialog dialog;
  dialog.call_id = request.header_or("Call-ID", "");
  dialog.local_uri = address_of(request.header_or("To", ""));
  dialog.local_tag = random_token();
  dialog.remote_uri = address_of(request.header_or("From", ""));
  dialog.remote_tag = tag_of(request.header_or("From", ""));
  dialog.route = request.list("Record-Route");
  dialog.remote_cseq = request.cseq().value_or(CSeq{}).number;
  dialog.refresh_target(request);
  return dialog;
}

void Dialog::establish(const SipMessage& response) {
  remote_tag = tag_of(response.header_or("To", ""));
  route = response.list("Record-Route");
  std::ranges::reverse(route);
  refresh_target(response);
}

void Dialog::refresh_target(const SipMessage& message) {
  if (const std::vector<std::string> contacts = message.list("Contact"); !contacts.empty()) {
    if (std::string uri = address_of(contacts.front()); !uri.empty()) target = std::move(uri);
  }
}

bool Dialog::matches(const SipMessage& request) const {
  return request.header_or("Call-ID", "") == call_id &&
         tag_of(request.header_or("To", "")) == local_tag &&
         (remote_tag.empty() || tag_of(request.header_or("From", "")) == remote_tag);
}

void UserAgent::add_common(SipMessage& message, const Dialog& dialog, uint32_t cseq) const {
  const Outbound out = registration_.outbound();
  message.add("Max-Forwards", "70");
  for (const std::string& route : dialog.route) message.add("Route", route);
  message.add("From", fmt::format("<{}>;tag={}", dialog.local_uri, dialog.local_tag));
  message.add("To", dialog.remote_tag.empty()
                        ? fmt::format("<{}>", dialog.remote_uri)
                        : fmt::format("<{}>;tag={}", dialog.remote_uri, dialog.remote_tag));
  message.add("Call-ID", dialog.call_id);
  message.add("CSeq", fmt::format("{} {}", cseq, message.method()));
  if (!out.security_verify.empty()) {  // RFC 3329, 2.3.1
    message.add("Require", "sec-agree");
    message.add("Proxy-Require", "sec-agree");
    message.add("Security-Verify", out.security_verify);
    if (!config_.access_network.empty()) {
      message.add("P-Access-Network-Info", config_.access_network);
    }
  }
}

SipMessage UserAgent::request(std::string_view method, Dialog& dialog) const {
  SipMessage message = SipMessage::request(method, dialog.target);
  add_common(message, dialog, ++dialog.local_cseq);
  return message;
}

SipMessage UserAgent::ack(const Dialog& dialog, uint32_t invite_cseq) const {
  SipMessage message = SipMessage::request("ACK", dialog.target);
  add_common(message, dialog, invite_cseq);
  return message;
}

std::string UserAgent::send(SipMessage request, Transactions::OnResponse on_response) const {
  const std::optional<Flow> flow = registration_.request_flow(request);
  if (!flow) return transactions_.refuse(std::move(on_response));
  return transactions_.send(std::move(request), *flow, registration_.outbound().sent_by,
                            std::move(on_response));
}

void UserAgent::send_ack(SipMessage ack) const {
  if (const std::optional<Flow> flow = registration_.request_flow(ack)) {
    transactions_.send_ack(std::move(ack), *flow, registration_.outbound().sent_by);
  }
}

SipMessage UserAgent::response(const SipMessage& request, int status,
                               std::string_view reason) const {
  SipMessage message = SipMessage::response_to(request, status, reason);
  if (tag_of(message.header_or("To", "")).empty()) {
    message.set("To", fmt::format("{};tag={}", message.header_or("To", ""), random_token()));
  }
  return message;
}

void UserAgent::respond(const SipMessage& request, int status, std::string_view reason) const {
  transactions_.respond(request, response(request, status, reason));
}

}  // namespace gstack::ims_client
