#include "tests/ims/fake_diameter/codec.h"

#include <arpa/inet.h>

#include <algorithm>
#include <utility>

namespace gstack::fake_diameter {
namespace {

void put(Bytes& out, uint32_t value, unsigned octets) {
  for (unsigned i = octets; i > 0; --i) {
    out.push_back(static_cast<uint8_t>((value >> ((i - 1) * 8)) & 0xFFU));
  }
}

uint32_t get(ByteView bytes, size_t offset, unsigned octets) {
  uint32_t value = 0;
  for (const uint8_t byte : bytes.subspan(offset, octets)) value = (value << 8U) | byte;
  return value;
}

size_t header_bytes(uint8_t flags) { return (flags & kAvpFlagVendor) != 0 ? 12 : 8; }

size_t padded(size_t length) { return (length + 3) & ~size_t{3}; }

Error parse_error(std::string text) { return {Errc::parse_error, std::move(text)}; }

}  // namespace

bool Avp::is(const AvpDef& def) const {
  const uint32_t own_vendor = (flags & kAvpFlagVendor) != 0 ? vendor : 0;
  return code == def.code && own_vendor == def.vendor;
}

const AvpDef* find_avp(const Avp& avp) {
  return find_avp(avp.code, (avp.flags & kAvpFlagVendor) != 0 ? avp.vendor : 0);
}

AvpList& AvpList::add(Avp avp) {
  avps_.push_back(std::move(avp));
  return *this;
}

AvpList& AvpList::add(const AvpDef& def, ByteView value) {
  const int flags =
      (def.vendor != 0 ? kAvpFlagVendor : 0) | (def.mandatory ? kAvpFlagMandatory : 0);
  return add(Avp{def.code, static_cast<uint8_t>(flags), def.vendor, {value.begin(), value.end()}});
}

AvpList& AvpList::add(const AvpDef& def, uint32_t value) {
  Bytes data;
  put(data, value, 4);
  return add(def, ByteView(data));
}

AvpList& AvpList::add(const AvpDef& def, std::string_view value) {
  const Bytes data(value.begin(), value.end());
  return add(def, ByteView(data));
}

AvpList& AvpList::add(const AvpDef& def, const AvpList& members) {
  return add(def, ByteView(encode(members)));
}

AvpList& AvpList::append(const AvpList& other) {
  avps_.insert(avps_.end(), other.avps_.begin(), other.avps_.end());
  return *this;
}

const Avp* AvpList::find(const AvpDef& def) const {
  const auto found = std::ranges::find_if(avps_, [&def](const Avp& avp) { return avp.is(def); });
  return found == avps_.end() ? nullptr : &*found;
}

std::vector<const Avp*> AvpList::find_all(const AvpDef& def) const {
  std::vector<const Avp*> found;
  for (const Avp& avp : avps_) {
    if (avp.is(def)) found.push_back(&avp);
  }
  return found;
}

std::optional<uint32_t> AvpList::u32(const AvpDef& def) const {
  const Avp* avp = find(def);
  if (avp == nullptr || avp->data.size() != 4) return std::nullopt;
  return get(avp->data, 0, 4);
}

std::optional<std::string> AvpList::text(const AvpDef& def) const {
  const Avp* avp = find(def);
  if (avp == nullptr) return std::nullopt;
  return avp->text();
}

std::optional<AvpList> AvpList::group(const AvpDef& def) const {
  const Avp* avp = find(def);
  if (avp == nullptr) return std::nullopt;
  Result<AvpList> members = decode_avps(avp->data);
  if (!members) return std::nullopt;
  return std::move(members).value();
}

Bytes encode(const AvpList& avps) {
  Bytes out;
  for (const Avp& avp : avps) {
    put(out, avp.code, 4);
    put(out, avp.flags, 1);
    put(out, static_cast<uint32_t>(header_bytes(avp.flags) + avp.data.size()), 3);
    if ((avp.flags & kAvpFlagVendor) != 0) put(out, avp.vendor, 4);
    out.insert(out.end(), avp.data.begin(), avp.data.end());
    out.resize(padded(out.size()));
  }
  return out;
}

Bytes encode(const Message& message) {
  const Bytes avps = encode(message.avps);
  Bytes out;
  put(out, 1, 1);
  put(out, static_cast<uint32_t>(kHeaderBytes + avps.size()), 3);
  put(out, message.flags, 1);
  put(out, message.command, 3);
  put(out, message.application, 4);
  put(out, message.hop_by_hop, 4);
  put(out, message.end_to_end, 4);
  out.insert(out.end(), avps.begin(), avps.end());
  return out;
}

Result<AvpList> decode_avps(ByteView bytes) {
  AvpList avps;
  while (!bytes.empty()) {
    if (bytes.size() < 8) return parse_error("AVP header is cut off");
    Avp avp;
    avp.code = get(bytes, 0, 4);
    avp.flags = bytes[4];
    const size_t length = get(bytes, 5, 3);
    const size_t header = header_bytes(avp.flags);
    if (length < header || padded(length) > bytes.size()) {
      return parse_error("AVP " + std::to_string(avp.code) + " has the invalid length " +
                         std::to_string(length));
    }
    if (header == 12) avp.vendor = get(bytes, 8, 4);
    const ByteView data = bytes.subspan(header, length - header);
    avp.data.assign(data.begin(), data.end());
    bytes = bytes.subspan(padded(length));
    avps.add(std::move(avp));
  }
  return avps;
}

Result<Message> decode(ByteView bytes) {
  if (bytes.size() < kHeaderBytes || bytes[0] != 1 || get(bytes, 1, 3) != bytes.size()) {
    return parse_error("invalid Diameter header");
  }
  Result<AvpList> avps = decode_avps(bytes.subspan(kHeaderBytes));
  if (!avps) return avps.error();
  Message message;
  message.flags = bytes[4];
  message.command = get(bytes, 5, 3);
  message.application = get(bytes, 8, 4);
  message.hop_by_hop = get(bytes, 12, 4);
  message.end_to_end = get(bytes, 16, 4);
  message.avps = std::move(avps).value();
  return message;
}

void FrameReader::append(ByteView bytes) {
  buffer_.insert(buffer_.end(), bytes.begin(), bytes.end());
}

Result<std::optional<Bytes>> FrameReader::next() {
  if (buffer_.size() < 4) return std::optional<Bytes>();
  const size_t length = get(buffer_, 1, 3);
  if (buffer_[0] != 1) return parse_error("unknown Diameter version");
  if (length < kHeaderBytes || length % 4 != 0 || length > kMaxMessageBytes) {
    return parse_error("invalid message length " + std::to_string(length));
  }
  if (buffer_.size() < length) return std::optional<Bytes>();
  const auto end = buffer_.begin() + static_cast<std::ptrdiff_t>(length);
  std::optional<Bytes> frame(std::in_place, buffer_.begin(), end);
  buffer_.erase(buffer_.begin(), end);
  return frame;
}

std::optional<Bytes> octets_from_ipv4(std::string_view text) {
  Bytes octets(4);
  if (inet_pton(AF_INET, std::string(text).c_str(), octets.data()) != 1) return std::nullopt;
  return octets;
}

std::optional<Bytes> address_from_ipv4(std::string_view text) {
  std::optional<Bytes> address = octets_from_ipv4(text);
  if (address) address->insert(address->begin(), {0, 1});
  return address;
}

std::optional<std::string> ipv4_from_octets(ByteView octets) {
  if (octets.size() != 4) return std::nullopt;
  std::string text;
  for (const uint8_t octet : octets) {
    if (!text.empty()) text += '.';
    text += std::to_string(octet);
  }
  return text;
}

}  // namespace gstack::fake_diameter
