#include "tests/ims/client/sip_message.h"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <utility>

namespace gstack::ims_client {
namespace {

constexpr std::string_view kVersion = "SIP/2.0";
constexpr size_t kMaxStreamMessage = 65536;

constexpr std::array<std::pair<char, std::string_view>, 9> kCompactForms{{{'v', "Via"},
                                                                          {'f', "From"},
                                                                          {'t', "To"},
                                                                          {'m', "Contact"},
                                                                          {'i', "Call-ID"},
                                                                          {'l', "Content-Length"},
                                                                          {'c', "Content-Type"},
                                                                          {'k', "Supported"},
                                                                          {'o', "Event"}}};

std::string_view full_name(std::string_view name) noexcept {
  if (name.size() != 1) return name;
  for (const auto& [letter, full] : kCompactForms) {
    if (iequals(name, std::string_view(&letter, 1))) return full;
  }
  return name;
}

struct HostPort {
  std::string host;
  uint16_t port = 0;
};

Result<HostPort> parse_host_port(std::string_view text) {
  HostPort out;
  const size_t bracket = text.rfind(']');  // IPv6 reference
  const size_t colon = text.find(':', bracket == std::string_view::npos ? 0 : bracket);
  out.host = trim(text.substr(0, colon));
  if (out.host.empty()) return Error{Errc::parse_error, "empty host"};
  if (colon != std::string_view::npos) {
    const std::optional<uint16_t> port = parse_number<uint16_t>(trim(text.substr(colon + 1)));
    if (!port) return Error{Errc::parse_error, "bad port"};
    out.port = *port;
  }
  return out;
}

// Position after the empty line that ends the headers, npos if it has not arrived.
size_t header_end(std::string_view text) noexcept {
  const size_t end = text.find("\r\n\r\n");
  return end == std::string_view::npos ? end : end + 4;
}

}  // namespace

Result<Uri> parse_uri(std::string_view text) {
  text = trim(text);
  const size_t colon = text.find(':');
  if (colon == std::string_view::npos || colon == 0) return Error{Errc::parse_error, "no scheme"};
  Uri uri;
  uri.scheme = text.substr(0, colon);
  text.remove_prefix(colon + 1);
  if (iequals(uri.scheme, "tel")) {
    uri.user = take_until(text, ';');
    uri.params = parse_params(text, ';');
    if (uri.user.empty()) return Error{Errc::parse_error, "no number in tel URI"};
    return uri;
  }
  text = text.substr(0, text.find('?'));  // URI headers are not used in IMS signalling
  // The user part may itself contain ';', e.g. a phone-context (RFC 3261, 19.1.6).
  if (const size_t at = text.find('@'); at != std::string_view::npos) {
    uri.user = text.substr(0, at);
    text.remove_prefix(at + 1);
  }
  Result<HostPort> host = parse_host_port(take_until(text, ';'));
  if (!host) return host.error();
  uri.host = std::move(host.value().host);
  uri.port = host.value().port;
  uri.params = parse_params(text, ';');
  return uri;
}

Result<NameAddr> parse_name_addr(std::string_view text) {
  text = trim(text);
  NameAddr address;
  // A quoted display name may contain '<'.
  size_t open = 0;
  bool quoted = false;
  for (; open < text.size() && (quoted || text[open] != '<'); ++open) {
    if (text[open] == '\\' && quoted) {
      ++open;
    } else if (text[open] == '"') {
      quoted = !quoted;
    }
  }
  if (open >= text.size()) {  // without brackets all parameters belong to the header (20.10)
    address.uri = trim(take_until(text, ';'));
    address.params = parse_params(text, ';');
  } else {
    const size_t close = text.find('>', open);
    if (close == std::string_view::npos) return Error{Errc::parse_error, "missing '>'"};
    address.uri = trim(text.substr(open + 1, close - open - 1));
    address.params = parse_params(text.substr(close + 1), ';');
  }
  if (address.uri.empty()) return Error{Errc::parse_error, "empty address"};
  return address;
}

std::string tag_of(std::string_view from_or_to) {
  const Result<NameAddr> address = parse_name_addr(from_or_to);
  const std::string* tag = address ? find_param(address.value().params, "tag") : nullptr;
  return tag != nullptr ? *tag : std::string{};
}

Result<Via> parse_via(std::string_view text) {
  text = trim(text);
  const size_t space = text.find_first_of(" \t");
  const std::string_view protocol = text.substr(0, space);
  if (space == std::string_view::npos || protocol.size() <= kVersion.size() + 1 ||
      !iequals(protocol.substr(0, kVersion.size()), kVersion)) {
    return Error{Errc::parse_error, "bad Via"};
  }
  Via via;
  via.protocol = protocol.substr(kVersion.size() + 1);
  text.remove_prefix(space);
  Result<HostPort> sent_by = parse_host_port(take_until(text, ';'));
  if (!sent_by) return sent_by.error();
  via.host = std::move(sent_by.value().host);
  via.port = sent_by.value().port;
  via.params = parse_params(text, ';');
  return via;
}

SipMessage SipMessage::request(std::string_view method, std::string_view uri) {
  SipMessage message;
  message.method_ = method;
  message.uri_ = uri;
  return message;
}

SipMessage SipMessage::response_to(const SipMessage& request, int status, std::string_view reason) {
  SipMessage message;
  message.status_ = status;
  message.reason_ = reason;
  for (const std::string_view name : {"Via", "From", "To", "Call-ID", "CSeq"}) {
    for (const std::string& value : request.headers(name)) message.add(name, value);
  }
  return message;
}

Result<SipMessage> SipMessage::parse(std::string_view text) {
  while (text.starts_with("\r\n")) text.remove_prefix(2);  // RFC 3261, 7.5
  const size_t body_begin = header_end(text);
  if (body_begin == std::string_view::npos) {
    return Error{Errc::parse_error, "no end of headers"};
  }
  std::string_view head = text.substr(0, body_begin - 2);
  const std::string_view body = text.substr(body_begin);

  SipMessage message;
  std::string_view line = head.substr(0, head.find("\r\n"));
  head.remove_prefix(line.size() + 2);
  if (line.starts_with(kVersion) && line.size() > kVersion.size()) {
    line = trim(line.substr(kVersion.size()));
    const std::optional<int> status = parse_number<int>(take_until(line, ' '));
    if (!status || *status < 100 || *status > 699) {
      return Error{Errc::parse_error, "bad status line"};
    }
    message.status_ = *status;
    message.reason_ = line;
  } else {
    message.method_ = take_until(line, ' ');
    message.uri_ = take_until(line, ' ');
    if (message.method_.empty() || message.uri_.empty() || line != kVersion) {
      return Error{Errc::parse_error, "bad request line"};
    }
  }

  while (!head.empty()) {
    line = head.substr(0, head.find("\r\n"));
    head.remove_prefix(line.size() + 2);
    if (line.starts_with(' ') || line.starts_with('\t')) {  // folded (7.3.1)
      if (message.headers_.empty()) return Error{Errc::parse_error, "bad first header"};
      std::string& value = message.headers_.back().value;
      const std::string_view more = trim(line);
      if (!value.empty() && !more.empty()) value += ' ';
      value += more;
      continue;
    }
    const size_t colon = line.find(':');
    if (colon == std::string_view::npos || trim(line.substr(0, colon)).empty()) {
      return Error{Errc::parse_error, "bad header line"};
    }
    message.add(full_name(trim(line.substr(0, colon))), trim(line.substr(colon + 1)));
  }

  message.separate("Via");
  message.body_ = body;
  if (const std::string* length = message.header("Content-Length")) {
    const std::optional<size_t> size = parse_number<size_t>(*length);
    if (!size || *size > body.size()) return Error{Errc::parse_error, "bad Content-Length"};
    message.body_.resize(*size);
  }
  std::erase_if(message.headers_,
                [](const Header& h) { return iequals(h.name, "Content-Length"); });
  return message;
}

std::string SipMessage::first_line() const {
  return is_request() ? fmt::format("{} {} {}", method_, uri_, kVersion)
                      : fmt::format("{} {} {}", kVersion, status_, reason_);
}

const std::string* SipMessage::header(std::string_view name) const noexcept {
  const auto it =
      std::ranges::find_if(headers_, [&](const Header& h) { return iequals(h.name, name); });
  return it == headers_.end() ? nullptr : &it->value;
}

std::string SipMessage::header_or(std::string_view name, std::string_view fallback) const {
  const std::string* value = header(name);
  return value != nullptr ? *value : std::string(fallback);
}

std::vector<std::string> SipMessage::headers(std::string_view name) const {
  std::vector<std::string> values;
  for (const Header& h : headers_) {
    if (iequals(h.name, name)) values.push_back(h.value);
  }
  return values;
}

std::vector<std::string> SipMessage::list(std::string_view name) const {
  std::vector<std::string> values;
  for (const Header& h : headers_) {
    if (!iequals(h.name, name)) continue;
    for (const std::string_view value : split(h.value, ',')) values.emplace_back(value);
  }
  return values;
}

bool SipMessage::lists_token(std::string_view name, std::string_view token) const {
  const std::vector<std::string> values = list(name);
  return std::ranges::any_of(values, [&](const std::string& v) { return iequals(v, token); });
}

void SipMessage::separate(std::string_view name) {
  std::vector<Header> headers;
  for (Header& h : headers_) {
    if (!iequals(h.name, name)) {
      headers.push_back(std::move(h));
      continue;
    }
    for (const std::string_view value : split(h.value, ',')) {
      headers.push_back({h.name, std::string(value)});
    }
  }
  headers_ = std::move(headers);
}

void SipMessage::add(std::string_view name, std::string_view value) {
  headers_.push_back({std::string(name), std::string(value)});
}

void SipMessage::add_first(std::string_view name, std::string_view value) {
  headers_.insert(headers_.begin(), Header{std::string(name), std::string(value)});
}

void SipMessage::set(std::string_view name, std::string_view value) {
  const auto it =
      std::ranges::find_if(headers_, [&](const Header& h) { return iequals(h.name, name); });
  if (it == headers_.end()) {
    add(name, value);
  } else {
    it->value = value;
  }
}

std::optional<CSeq> SipMessage::cseq() const {
  const std::string* value = header("CSeq");
  if (value == nullptr) return std::nullopt;
  std::string_view text = trim(*value);
  const std::optional<uint32_t> number = parse_number<uint32_t>(take_until(text, ' '));
  if (!number || trim(text).empty()) return std::nullopt;
  return CSeq{.number = *number, .method = std::string(trim(text))};
}

void SipMessage::set_body(std::string_view content_type, std::string body) {
  set("Content-Type", content_type);
  body_ = std::move(body);
}

std::string SipMessage::to_string() const {
  std::string text = first_line() + "\r\n";
  for (const Header& h : headers_) {
    text.append(h.name).append(": ").append(h.value).append("\r\n");
  }
  text += fmt::format("Content-Length: {}\r\n\r\n", body_.size());
  return text += body_;
}

std::optional<Result<SipMessage>> StreamParser::next() {
  while (buffer_.starts_with("\r\n")) buffer_.erase(0, 2);  // keep-alive (RFC 5626, 3.5.1)
  const size_t body_begin = header_end(buffer_);
  if (body_begin == std::string::npos) {
    if (buffer_.size() <= kMaxStreamMessage) return std::nullopt;
    return Error{Errc::parse_error, "headers too long"};
  }
  std::string_view head = std::string_view(buffer_).substr(0, body_begin);
  size_t body_size = 0;
  while (!head.empty()) {
    std::string_view line = head.substr(0, head.find("\r\n"));
    head.remove_prefix(line.size() + 2);
    const std::string_view name = trim(take_until(line, ':'));
    if (!iequals(full_name(name), "Content-Length")) continue;
    const std::optional<size_t> size = parse_number<size_t>(trim(line));
    if (!size || *size > kMaxStreamMessage) {
      return Error{Errc::parse_error, "bad Content-Length"};
    }
    body_size = *size;
  }
  if (buffer_.size() < body_begin + body_size) return std::nullopt;
  Result<SipMessage> message =
      SipMessage::parse(std::string_view(buffer_).substr(0, body_begin + body_size));
  buffer_.erase(0, body_begin + body_size);
  return message;
}

}  // namespace gstack::ims_client
