#pragma once

#include <array>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "common/result.h"
#include "tests/ims/fake_diameter/bytes.h"
#include "tests/ims/fake_diameter/dictionary.h"

namespace gstack::fake_diameter {

// RFC 6733 3 and 4.1
inline constexpr uint8_t kFlagRequest = 0x80;
inline constexpr uint8_t kFlagProxiable = 0x40;
inline constexpr uint8_t kFlagError = 0x20;
inline constexpr uint8_t kAvpFlagVendor = 0x80;
inline constexpr uint8_t kAvpFlagMandatory = 0x40;

inline constexpr size_t kHeaderBytes = 20;
// The length field reaches 16 MiB; the messages of Cx and Rx have a few KiB. The limit also bounds
// a line of the event log.
inline constexpr size_t kMaxMessageBytes = 1U << 16U;
// A Codec-Data in a Media-Component-Description is at level 1. Without a limit, 64 KiB of nested
// headers would exhaust the stack.
inline constexpr unsigned kMaxGroupDepth = 8;

// Null for an AVP outside the dictionary.
struct Avp;
const AvpDef* find_avp(const Avp& avp);

struct Avp {
  uint32_t code = 0;
  uint8_t flags = 0;
  uint32_t vendor = 0;  // on the wire only if flags has kAvpFlagVendor
  Bytes data;           // without padding; the encoded members of a grouped AVP

  bool is(const AvpDef& def) const;
  std::string text() const { return {data.begin(), data.end()}; }
  friend bool operator==(const Avp&, const Avp&) = default;
};

// AVPs in message order.
class AvpList {
 public:
  AvpList& add(Avp avp);
  AvpList& add(const AvpDef& def, uint32_t value);
  AvpList& add(const AvpDef& def, std::string_view value);
  AvpList& add(const AvpDef& def, ByteView value);
  AvpList& add(const AvpDef& def, const AvpList& members);
  AvpList& append(const AvpList& other);

  // The first AVP with this code and vendor. Flags are not compared.
  const Avp* find(const AvpDef& def) const;
  std::vector<const Avp*> find_all(const AvpDef& def) const;
  // Empty if the AVP is missing or has another length or a broken group.
  std::optional<uint32_t> u32(const AvpDef& def) const;
  std::optional<std::string> text(const AvpDef& def) const;
  std::optional<AvpList> group(const AvpDef& def) const;

  size_t size() const { return avps_.size(); }
  auto begin() const { return avps_.begin(); }
  auto end() const { return avps_.end(); }
  friend bool operator==(const AvpList&, const AvpList&) = default;

 private:
  std::vector<Avp> avps_;
};

struct Message {
  uint8_t flags = 0;
  uint32_t command = 0;
  uint32_t application = 0;
  uint32_t hop_by_hop = 0;
  uint32_t end_to_end = 0;
  AvpList avps;

  bool is_request() const { return (flags & kFlagRequest) != 0; }
  bool is(Command code) const { return command == static_cast<uint32_t>(code); }
};

Bytes encode(const AvpList& avps);
Bytes encode(const Message& message);
Result<AvpList> decode_avps(ByteView bytes);
// bytes is one complete message.
Result<Message> decode(ByteView bytes);

// Cuts the byte stream of a connection into messages. After an error the connection is unusable.
class FrameReader {
 public:
  void append(ByteView bytes);
  // Empty: more bytes are needed.
  Result<std::optional<Bytes>> next();

 private:
  Bytes buffer_;
};

// RFC 6733 4.3.1, Address: family 1 and four octets. Empty if text is no IPv4 address.
std::optional<Bytes> address_from_ipv4(std::string_view text);
// Framed-IP-Address: four octets without a family.
std::optional<Bytes> octets_from_ipv4(std::string_view text);
std::optional<std::string> ipv4_from_octets(ByteView octets);

}  // namespace gstack::fake_diameter
