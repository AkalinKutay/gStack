#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "common/result.h"
#include "tests/ims/client/text.h"

namespace gstack::ims_client {

// "sip:user@host:port;params" or "tel:number;params" (RFC 3261, 19.1; RFC 3966).
struct Uri {
  std::string scheme;
  std::string user;  // for tel the number
  std::string host;
  uint16_t port = 0;  // 0: not given
  std::vector<Param> params;
};
Result<Uri> parse_uri(std::string_view text);

// Value of From, To, Contact and Route headers.
struct NameAddr {
  std::string uri;
  std::vector<Param> params;
};
Result<NameAddr> parse_name_addr(std::string_view text);
std::string tag_of(std::string_view from_or_to);  // empty if there is none

struct Via {
  std::string protocol;  // UDP or TCP
  std::string host;
  uint16_t port = 0;
  std::vector<Param> params;
};
Result<Via> parse_via(std::string_view text);

struct CSeq {
  uint32_t number = 0;
  std::string method;
};

class SipMessage {
 public:
  static SipMessage request(std::string_view method, std::string_view uri);
  // A response that copies the headers every response must repeat (RFC 3261, 8.2.6.2).
  static SipMessage response_to(const SipMessage& request, int status, std::string_view reason);
  static Result<SipMessage> parse(std::string_view text);  // one complete message

  bool is_request() const noexcept { return status_ == 0; }
  const std::string& method() const noexcept { return method_; }  // of a request
  const std::string& uri() const noexcept { return uri_; }
  int status() const noexcept { return status_; }
  const std::string& reason() const noexcept { return reason_; }
  std::string first_line() const;

  // Headers keep their order. Names are compared without case; compact forms are expanded. Each
  // Via value has its own line, however it came.
  const std::string* header(std::string_view name) const noexcept;  // the first one
  std::string header_or(std::string_view name, std::string_view fallback) const;
  std::vector<std::string> headers(std::string_view name) const;  // one per header line
  std::vector<std::string> list(std::string_view name) const;     // comma lists taken apart
  bool lists_token(std::string_view name, std::string_view token) const;
  void add(std::string_view name, std::string_view value);
  void add_first(std::string_view name, std::string_view value);
  void set(std::string_view name, std::string_view value);  // replaces the first or adds

  std::optional<CSeq> cseq() const;
  const std::string& body() const noexcept { return body_; }
  void set_body(std::string_view content_type, std::string body);

  std::string to_string() const;  // Content-Length is written here

 private:
  struct Header {
    std::string name;
    std::string value;
  };

  void separate(std::string_view name);  // a list in one line becomes one line per value (7.3.1)

  std::string method_;
  std::string uri_;
  int status_ = 0;
  std::string reason_;
  std::vector<Header> headers_;
  std::string body_;
};

// Cuts a TCP stream into messages (RFC 3261, 18.3).
class StreamParser {
 public:
  void append(std::string_view bytes) { buffer_.append(bytes); }
  // The next complete message, nothing if more bytes are needed. After an error the stream cannot
  // be followed any more.
  std::optional<Result<SipMessage>> next();

 private:
  std::string buffer_;
};

}  // namespace gstack::ims_client
