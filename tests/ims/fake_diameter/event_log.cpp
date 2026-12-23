#include "tests/ims/fake_diameter/event_log.h"

#include <array>
#include <cstdio>

namespace gstack::fake_diameter {
namespace {

// Not named quoted: for a std::string argument, lookup would also find std::quoted and prefer it.
std::string json_string(std::string_view text) {
  std::string out = "\"";
  for (const char c : text) {
    const auto byte = static_cast<uint8_t>(c);
    if (c == '"' || c == '\\') {
      out += '\\';
      out += c;
    } else if (byte < 0x20 || byte >= 0x7F) {
      out += "\\u00" + to_hex({&byte, 1});
    } else {
      out += c;
    }
  }
  return out + '"';
}

std::string avps_json(const AvpList& avps, unsigned depth);

// The bits in the order of the header: "RP", "VM".
std::string flags_text(uint8_t flags, std::string_view names) {
  std::string text;
  for (const char name : names) {
    if ((flags & 0x80U) != 0) text += name;
    flags = static_cast<uint8_t>(flags << 1U);
  }
  return text;
}

std::string value_json(const Avp& avp, AvpType type, unsigned depth) {
  switch (type) {
    case AvpType::unsigned32:
      if (avp.data.size() == 4) {
        uint32_t value = 0;
        for (const uint8_t byte : avp.data) value = (value << 8U) | byte;
        return std::to_string(value);
      }
      break;
    case AvpType::text:
      return json_string(avp.text());
    case AvpType::ipv4:
      if (const auto address = ipv4_from_octets(avp.data)) return json_string(*address);
      break;
    case AvpType::address:
      if (avp.data.size() == 6 && avp.data[0] == 0 && avp.data[1] == 1) {
        return json_string(*ipv4_from_octets(ByteView(avp.data).subspan(2)));
      }
      break;
    case AvpType::grouped:
      if (depth < kMaxGroupDepth) {
        if (const auto members = decode_avps(avp.data))
          return avps_json(members.value(), depth + 1);
      }
      break;
    case AvpType::octets:
      break;
  }
  return json_string(to_hex(avp.data));
}

std::string avps_json(const AvpList& avps, unsigned depth) {
  std::string out;
  for (const Avp& avp : avps) {
    const AvpDef* def = find_avp(avp);
    JsonObject object;
    if (def != nullptr) {
      object.add("name", def->name);
    } else {
      object.add("code", avp.code).add("vendor", avp.vendor);
    }
    object.add("flags", flags_text(avp.flags, "VMP"))
        .add_json("value", value_json(avp, def != nullptr ? def->type : AvpType::octets, depth));
    if (!out.empty()) out += ',';
    out += object.text();
  }
  return "[" + out + "]";
}

}  // namespace

JsonObject& JsonObject::add_json(std::string_view key, std::string_view json) {
  if (!members_.empty()) members_ += ',';
  members_ += json_string(key);
  members_ += ':';
  members_ += json;
  return *this;
}

JsonObject& JsonObject::add(std::string_view key, std::string_view text) {
  return add_json(key, json_string(text));
}

JsonObject& JsonObject::add(std::string_view key, uint64_t number) {
  return add_json(key, std::to_string(number));
}

std::string to_json(const AvpList& avps) { return avps_json(avps, 0); }

void EventLog::write(std::string_view event, const JsonObject& fields) const {
  const std::chrono::duration<double> time = std::chrono::steady_clock::now() - start_;
  std::array<char, 32> seconds{};
  std::snprintf(seconds.data(), seconds.size(), "%.3f", time.count());
  JsonObject line;
  line.add_json("time", seconds.data()).add("event", event);
  std::string text = line.text();
  const std::string rest = fields.text();
  if (rest.size() > 2) {
    text.back() = ',';
    text += rest.substr(1);
  }
  sink_(text);
}

void EventLog::message(std::string_view event, std::string_view peer,
                       const Message& message) const {
  const CommandDef* def = find_command(message.command);
  JsonObject fields;
  fields.add("peer", peer);
  if (def != nullptr) {
    fields.add("command", message.is_request() ? def->request : def->answer);
  } else {
    fields.add("command", message.command);
  }
  fields.add("flags", flags_text(message.flags, "RPET"))
      .add("application", message.application)
      .add("hop_by_hop", message.hop_by_hop)
      .add_json("avps", to_json(message.avps));
  write(event, fields);
}

}  // namespace gstack::fake_diameter
