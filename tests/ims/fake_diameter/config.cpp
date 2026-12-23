#include "tests/ims/fake_diameter/config.h"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <fstream>
#include <initializer_list>
#include <sstream>
#include <string_view>

namespace gstack::fake_diameter {
namespace {

void check_keys(const YAML::Node& map, std::initializer_list<std::string_view> known) {
  if (!map.IsMap()) throw YAML::RepresentationException(map.Mark(), "expected a map");
  for (const auto& entry : map) {
    const auto key = entry.first.as<std::string>();
    if (std::ranges::find(known, key) == known.end()) {
      throw YAML::RepresentationException(entry.first.Mark(), "unknown key '" + key + "'");
    }
  }
}

YAML::Node required(const YAML::Node& map, const char* key) {
  const YAML::Node value = map[key];
  if (!value) {
    throw YAML::RepresentationException(map.Mark(), std::string("missing key '") + key + "'");
  }
  return value;
}

template <size_t N>
std::array<uint8_t, N> octets(const YAML::Node& node) {
  const std::optional<Bytes> bytes = from_hex(node.as<std::string>());
  if (!bytes || bytes->size() != N) {
    throw YAML::RepresentationException(node.Mark(),
                                        "expected " + std::to_string(N) + " octets in hex");
  }
  std::array<uint8_t, N> out{};
  std::ranges::copy(*bytes, out.begin());
  return out;
}

Subscriber subscriber(const YAML::Node& node) {
  check_keys(node, {"private_identity", "k", "opc", "op", "amf", "sqn", "public_identities"});
  Subscriber out;
  out.private_identity = required(node, "private_identity").as<std::string>();
  out.keys.k = octets<16>(required(node, "k"));
  if (node["op"] && node["opc"]) {
    throw YAML::RepresentationException(node.Mark(), "give either op or opc");
  }
  out.keys.opc = node["op"] ? derive_opc(out.keys.k, octets<16>(node["op"]))
                            : octets<16>(required(node, "opc"));
  if (node["amf"]) out.amf = octets<2>(node["amf"]);
  if (node["sqn"]) {
    for (const uint8_t octet : octets<6>(node["sqn"])) out.sqn = (out.sqn << 8U) | octet;
  }
  for (const YAML::Node& identity : required(node, "public_identities")) {
    check_keys(identity, {"uri", "barred"});
    PublicIdentity value;
    value.uri = required(identity, "uri").as<std::string>();
    if (identity["barred"]) value.barred = identity["barred"].as<bool>();
    out.identities.push_back(value);
  }
  return out;
}

}  // namespace

Result<ProgramConfig> parse_config(const std::string& yaml) {
  try {
    const YAML::Node root = YAML::Load(yaml);
    check_keys(root, {"realm", "listen", "port", "control", "idle_timeout_ms", "subscribers"});
    ProgramConfig config;
    Server::Config& server = config.server;
    server.node.realm = required(root, "realm").as<std::string>();
    server.node.origin_host = "core." + server.node.realm;
    if (root["listen"]) server.listen = root["listen"].as<std::string>();
    if (root["port"]) server.port = root["port"].as<uint16_t>();
    if (root["control"]) server.control = root["control"].as<std::string>();
    if (root["idle_timeout_ms"]) {
      server.node.idle_timeout = std::chrono::milliseconds(root["idle_timeout_ms"].as<uint32_t>());
    }
    for (const YAML::Node& node : required(root, "subscribers")) {
      config.subscribers.push_back(subscriber(node));
    }
    return config;
  } catch (const YAML::Exception& error) {
    return Error{Errc::parse_error, error.what()};
  }
}

Result<ProgramConfig> load_config(const std::string& path) {
  const std::ifstream file(path);
  if (!file) return Error{Errc::io_error, "cannot open " + path};
  std::ostringstream text;
  text << file.rdbuf();
  Result<ProgramConfig> config = parse_config(text.str());
  if (!config) return Error{config.error().code, path + ": " + config.error().message};
  return config;
}

}  // namespace gstack::fake_diameter
